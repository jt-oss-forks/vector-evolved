#include "d3d12_renderer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "shaders_d3d12.h"

namespace gw2 {
namespace {
// Enough for the busiest rounds, so that none has to be made in the middle of one.
constexpr uint64_t kVertexBytes = 16u << 20;

constexpr uint32_t kSlots = 3;            // frames in flight
constexpr uint32_t kQuads = 65536;        // that the shared index buffer covers
constexpr uint32_t kMaxTextures = 6;      // of one draw
constexpr size_t kMaxWaiting = 3;         // recorded frames; with more of them the oldest is not shown
constexpr uint32_t kViews = 16384;        // descriptors of one frame
constexpr uint32_t kSamplerSets = 128;    // the game uses a handful of the possible combinations
constexpr uint32_t kTargets = 64;
constexpr auto kTarget = D3D12_RESOURCE_STATE_RENDER_TARGET;
constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto kCopy = D3D12_RESOURCE_STATE_COPY_DEST;

// What the shaders get with every draw: shaders/block.glsl.
struct Block {
  std::array<float, 16> constants;
  float scale[6] = {1, 1, 1, 1, 1, 1};
  float step[2] = {};
};
static_assert(sizeof(Block) == 96);

struct ResolveBlock {  // shaders/resolve.hlsl
  uint32_t width, height;
  float factor;
  uint32_t swap;
};

enum DrawParameter : uint32_t { kBlock, kTextures, kSamplers, kDrawParameters };
enum ResolveParameter : uint32_t { kSize, kSource, kDest, kResolveParameters };

#define GW2_CODE(name) {shaders_d3d12::name, sizeof shaders_d3d12::name}
constexpr D3D12_SHADER_BYTECODE kVertexCode[size_t(VertexShader::kCount)] = {
    GW2_CODE(vertex_pass), GW2_CODE(vertex_sprite), GW2_CODE(vertex_bent_sprite), GW2_CODE(vertex_line), GW2_CODE(vertex_bent_line),
    GW2_CODE(vertex_grid), GW2_CODE(vertex_glow),   GW2_CODE(vertex_backdrop),    GW2_CODE(vertex_point)};
constexpr D3D12_SHADER_BYTECODE kPixelCode[size_t(PixelShader::kCount)] = {
    GW2_CODE(pixel_darken), GW2_CODE(pixel_copy),     GW2_CODE(pixel_tint),   GW2_CODE(pixel_tint_squared), GW2_CODE(pixel_line),   GW2_CODE(pixel_line_fading),
    GW2_CODE(pixel_line_bright), GW2_CODE(pixel_point), GW2_CODE(pixel_glow), GW2_CODE(pixel_backdrop),     GW2_CODE(pixel_shrink), GW2_CODE(pixel_blur_x),
    GW2_CODE(pixel_blur_y), GW2_CODE(pixel_mix_2),    GW2_CODE(pixel_mix_5),  GW2_CODE(pixel_mix_6),        GW2_CODE(composite)};
constexpr D3D12_SHADER_BYTECODE kCompositeHdr = GW2_CODE(composite_hdr);
constexpr D3D12_SHADER_BYTECODE kResolveCode = GW2_CODE(resolve);
#undef GW2_CODE

[[noreturn]] void Fail(const std::string& what) { throw std::runtime_error(what); }

void Check(HRESULT result, const char* what) {
  if (SUCCEEDED(result)) return;
  char code[16];
  std::snprintf(code, sizeof code, "%08lX", static_cast<unsigned long>(result));
  Fail(std::string(what) + " = " + code);
}

struct HostFormat {
  DXGI_FORMAT format;
  uint32_t bytes;
};
HostFormat FormatOf(TextureFormat format) {
  switch (format) {
    case TextureFormat::k8: return {DXGI_FORMAT_R8_UNORM, 1};
    case TextureFormat::k8888: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4};
    case TextureFormat::k2101010: return {DXGI_FORMAT_R10G10B10A2_UNORM, 4};
    case TextureFormat::k16161616: return {DXGI_FORMAT_R16G16B16A16_UNORM, 8};
  }
  Fail("texture format");
}

D3D12_RESOURCE_DESC BufferDesc(uint64_t size) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Width = size;
  d.Height = d.DepthOrArraySize = d.MipLevels = 1;
  d.SampleDesc.Count = 1;
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  return d;
}

}  // namespace

// ---- setup ----

D3D12Renderer::D3D12Renderer(D3D12RendererDevice device) : device_(std::move(device)) {
  MakeLayouts();
  MakeHeaps();
  for (const ShaderPair& pair : kShaderPairs) GetPipeline(pair, TargetFormat(pair.pixel != PixelShader::kComposite));

  // Two triangles per quad along the diagonal from corner 1 to corner 3, like the console.
  quads_ = MakeBuffer(kQuads * 6 * 4);
  uint32_t* q = reinterpret_cast<uint32_t*>(quads_.map);
  for (uint32_t i = 0; i < kQuads; ++i) {
    for (uint32_t k : {0u, 1u, 3u, 3u, 1u, 2u}) *q++ = i * 4 + k;
  }
  MakeSlots();

  // The recording thread makes vertex buffers. This one removes them, when the graphics chip is done with their frame.
  recorder_ = std::make_unique<FrameRecorder>(
      [this](uint64_t bytes) {
        Buffer b = MakeBuffer(std::max(kVertexBytes, bytes));
        ID3D12Resource* const buffer = b.buffer.Detach();
        return VertexMemory{b.map, b.size, 0, reinterpret_cast<uint64_t>(buffer), buffer->GetGPUVirtualAddress()};
      },
      [this](const std::string& text) { device_.log(false, text); });
}

D3D12Renderer::Ptr<ID3D12RootSignature> D3D12Renderer::MakeRootSignature(const D3D12_ROOT_SIGNATURE_DESC& desc) {
  Ptr<ID3DBlob> blob, error;
  // From the library itself: the program does not link to d3d12.dll.
  static const auto serialize = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature")));
  if (!serialize) Fail("missing D3D12SerializeRootSignature");
  Check(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error), "D3D12SerializeRootSignature");
  Ptr<ID3D12RootSignature> result;
  Check(device_.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&result)), "CreateRootSignature");
  return result;
}

void D3D12Renderer::MakeLayouts() {
  const auto constants = [](uint32_t bytes) {
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p.Constants.Num32BitValues = bytes / 4;
    return p;
  };
  const auto table = [](const D3D12_DESCRIPTOR_RANGE& range, D3D12_SHADER_VISIBILITY visibility) {
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p.DescriptorTable = {1, &range};
    p.ShaderVisibility = visibility;
    return p;
  };
  const D3D12_DESCRIPTOR_RANGE textures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxTextures, 0, 0, 0};
  const D3D12_DESCRIPTOR_RANGE samplers{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kMaxTextures, 0, 0, 0};
  D3D12_ROOT_PARAMETER draw[kDrawParameters];
  draw[kBlock] = constants(sizeof(Block));
  draw[kTextures] = table(textures, D3D12_SHADER_VISIBILITY_PIXEL);
  draw[kSamplers] = table(samplers, D3D12_SHADER_VISIBILITY_PIXEL);
  draw_layout_ = MakeRootSignature({kDrawParameters, draw, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT});

  const D3D12_DESCRIPTOR_RANGE source{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
  const D3D12_DESCRIPTOR_RANGE dest{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};
  D3D12_ROOT_PARAMETER resolve[kResolveParameters];
  resolve[kSize] = constants(sizeof(ResolveBlock));
  resolve[kSource] = table(source, D3D12_SHADER_VISIBILITY_ALL);
  resolve[kDest] = table(dest, D3D12_SHADER_VISIBILITY_ALL);
  resolve_layout_ = MakeRootSignature({kResolveParameters, resolve, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE});
  D3D12_COMPUTE_PIPELINE_STATE_DESC info{};
  info.pRootSignature = resolve_layout_.Get();
  info.CS = kResolveCode;
  Check(device_.device->CreateComputePipelineState(&info, IID_PPV_ARGS(&resolve_pipeline_)), "CreateComputePipelineState");
}

void D3D12Renderer::MakeHeaps() {
  const auto heap = [this](D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count, bool visible, uint32_t& size) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc{type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    Ptr<ID3D12DescriptorHeap> h;
    Check(device_.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&h)), "CreateDescriptorHeap");
    size = device_.device->GetDescriptorHandleIncrementSize(type);
    return h;
  };
  views_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViews * kSlots, true, view_size_);
  samplers_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerSets * kMaxTextures, true, sampler_size_);
  target_views_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kTargets, false, target_view_size_);
}

void D3D12Renderer::MakeSlots() {
  slots_.resize(kSlots);
  for (Slot& slot : slots_) {
    Check(device_.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)), "CreateCommandAllocator");
    slot.views = uint32_t(&slot - slots_.data()) * kViews;
    slot.upload = MakeBuffer(1 << 20);
  }
  Check(device_.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slots_[0].allocator.Get(), nullptr, IID_PPV_ARGS(&list_)), "CreateCommandList");
  Check(list_->Close(), "Close");
  Check(device_.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
  fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!fence_event_) Fail("CreateEvent");

  UINT64 frequency = 0;
  const D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kSlots, 0};
  if (device_.stats && SUCCEEDED(device_.queue->GetTimestampFrequency(&frequency)) && frequency && SUCCEEDED(device_.device->CreateQueryHeap(&queries, IID_PPV_ARGS(&queries_)))) {
    tick_ms_ = 1000.0 / double(frequency);
    times_ = MakeBuffer(2 * kSlots * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK);
  }
}

D3D12Renderer::~D3D12Renderer() {
  const auto free = [](VertexMemory& v) {
    if (v.handle) reinterpret_cast<ID3D12Resource*>(v.handle)->Release();
    v = {};
  };
  try {
    WaitFor(fence_value_);
  } catch (const std::exception&) {  // the device is gone, and nothing is in use any more
  }
  recorder_->Release(free);
  for (Slot& slot : slots_) {
    if (!slot.frame) continue;
    free(slot.frame->vertices);
    for (VertexMemory& v : slot.frame->full) free(v);
  }
  CloseHandle(fence_event_);
}

// ---- Direct3D helpers ----

void D3D12Renderer::WaitFor(uint64_t fence) {
  if (fence_->GetCompletedValue() >= fence) return;
  Check(fence_->SetEventOnCompletion(fence, fence_event_), "SetEventOnCompletion");
  if (WaitForSingleObject(fence_event_, 5000) != WAIT_OBJECT_0) Fail("the GPU does not answer");
}

D3D12Renderer::Buffer D3D12Renderer::MakeBuffer(uint64_t size, D3D12_HEAP_TYPE heap) {
  Buffer b;
  b.size = size;
  D3D12_HEAP_PROPERTIES where{};
  where.Type = heap;
  const D3D12_RESOURCE_DESC desc = BufferDesc(size);
  Check(device_.device->CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &desc, heap == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&b.buffer)),
        "CreateCommittedResource (buffer)");
  Check(b.buffer->Map(0, nullptr, reinterpret_cast<void**>(&b.map)), "Map");
  return b;
}

// New images are filled with zeros.
D3D12Renderer::Image D3D12Renderer::MakeImage(uint32_t width, uint32_t height, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
  Image i;
  i.width = width;
  i.height = height;
  i.format = format;
  D3D12_HEAP_PROPERTIES where{};
  where.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Flags = flags;
  D3D12_CLEAR_VALUE black{};  // what the game clears with, nearly always
  black.Format = format;
  const bool target = flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  i.state = kRead;
  Check(device_.device->CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &desc, i.state, target ? &black : nullptr, IID_PPV_ARGS(&i.image)), "CreateCommittedResource (image)");
  return i;
}

uint32_t D3D12Renderer::AllocateViews(uint32_t count) {
  if (views_used_ + count > kViews) Fail("number of descriptors");
  views_used_ += count;
  return slot_->views + views_used_ - count;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Renderer::ViewCpu(uint32_t index) const { return {views_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(index) * view_size_}; }
D3D12_GPU_DESCRIPTOR_HANDLE D3D12Renderer::ViewGpu(uint32_t index) const { return {views_->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(index) * view_size_}; }

// Waits for what the image was used for before and prepares it for the next use.
void D3D12Renderer::Use(Image& image, D3D12_RESOURCE_STATES state) {
  D3D12_RESOURCE_BARRIER b{};
  if (image.state == state) {
    if (state != kWrite) return;
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = image.image.Get();
  } else {
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {image.image.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, image.state, state};
  }
  list_->ResourceBarrier(1, &b);
  image.state = state;
}

void D3D12Renderer::Upload(Image& image, const std::vector<uint8_t>& texels) {
  const D3D12_RESOURCE_DESC desc = image.image->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT place;
  UINT64 row_bytes = 0, bytes = 0;
  UINT rows = 0;
  device_.device->GetCopyableFootprints(&desc, 0, 1, 0, &place, &rows, &row_bytes, &bytes);
  if (texels.size() < row_bytes * rows) Fail("size of a texture");
  Buffer& b = slot_->upload;
  constexpr uint64_t kAlign = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1;
  uint64_t at = (b.used + kAlign) & ~kAlign;
  if (at + bytes > b.size) {  // full: a larger one, and the old one goes when the frame is drawn
    Buffer larger = MakeBuffer(std::max(b.size * 2, bytes * 2));
    slot_->retired.push_back(std::move(b));
    b = std::move(larger);
    at = 0;
  }
  b.used = at + bytes;
  for (UINT y = 0; y < rows; ++y) std::memcpy(b.map + at + size_t(y) * place.Footprint.RowPitch, texels.data() + y * row_bytes, row_bytes);
  Use(image, kCopy);
  D3D12_TEXTURE_COPY_LOCATION from{}, to{};
  from.pResource = b.buffer.Get();
  from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  from.PlacedFootprint = place;
  from.PlacedFootprint.Offset = at;
  to.pResource = image.image.Get();
  to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
}

// ---- textures, targets, pipelines ----

DXGI_FORMAT D3D12Renderer::TargetFormat(bool is_float) const { return is_float || device_.hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM; }

// The scale for something of this size: the next whole one if the size would come out uneven. Targets and the textures they
// are copied to have the same one, so that the copy is exact.
uint32_t D3D12Renderer::ScaleOf(uint32_t width, uint32_t height) const {
  const uint32_t scale = device_.scale_quarters;
  return (width * scale | height * scale) & 3 ? (scale + 3) & ~3u : scale;
}

// One image per size and format. The game reuses its targets the same way.
D3D12Renderer::Image& D3D12Renderer::Target(const Surface& s) {
  Image& image = targets_[{s.visible_width, s.height, s.is_float}];
  if (!image.image) {
    if (targets_.size() > kTargets) Fail("number of targets");
    const uint32_t scale = ScaleOf(s.visible_width, s.height);
    image = MakeImage(s.width * scale / 4, ((s.height + 7) & ~7u) * scale / 4, TargetFormat(s.is_float), D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    image.scale = scale;
    image.view = {target_views_->GetCPUDescriptorHandleForHeapStart().ptr + (targets_.size() - 1) * target_view_size_};
    device_.device->CreateRenderTargetView(image.image.Get(), nullptr, image.view);
  }
  return image;
}

// The texture a target is copied to.
D3D12Renderer::Image& D3D12Renderer::ResolvedTexture(const Texture& t) {
  Image& image = resolved_[Key(t)];
  if (!image.image) {
    const uint32_t scale = ScaleOf(t.width, t.height);
    image = MakeImage(t.width * scale / 4, t.height * scale / 4, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    image.scale = scale;
  }
  return image;
}

// A texture to draw with. Its content is a copied target, or comes from the game's memory as long as there was none.
D3D12Renderer::Image& D3D12Renderer::ReadableTexture(const Texture& t) {
  const auto resolved = resolved_.find(Key(t));
  Image& image = resolved != resolved_.end() ? resolved->second : loaded_[Key(t)];
  if (resolved == resolved_.end()) {
    if (!image.image) image = MakeImage(t.width, t.height, FormatOf(t.format).format, D3D12_RESOURCE_FLAG_NONE);
    if (image.checked != frame_number_) {
      image.checked = frame_number_;
      if (ReadTexture(recorder_->memory(), t, image.hash, texels_)) Upload(image, texels_);
    }
  }
  Use(image, kRead);
  return image;
}

// Many draws in a row use the same textures and share their descriptors.
void D3D12Renderer::SetTextures(const Texture* textures, uint32_t count) {
  std::pair<Image*, uint32_t> now[kMaxTextures];
  for (uint32_t i = 0; i < count; ++i) now[i] = {&ReadableTexture(textures[i]), textures[i].swizzle};
  if (bound_.size() == count && std::equal(now, now + count, bound_.begin())) return;
  bound_.assign(now, now + count);
  const uint32_t at = AllocateViews(kMaxTextures);
  for (uint32_t i = 0; i < kMaxTextures; ++i) {  // older graphics chips need all six, so the rest are empty
    static constexpr UINT kMap[8] = {0, 1, 2, 3, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0};
    const uint32_t s = i < count ? now[i].second : 0;
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = i < count ? now[i].first->format : DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(kMap[s & 7], kMap[s >> 3 & 7], kMap[s >> 6 & 7], kMap[s >> 9 & 7]);
    view.Texture2D.MipLevels = 1;
    device_.device->CreateShaderResourceView(i < count ? now[i].first->image.Get() : nullptr, &view, ViewCpu(at + i));
  }
  list_->SetGraphicsRootDescriptorTable(kTextures, ViewGpu(at));
}

D3D12_GPU_DESCRIPTOR_HANDLE D3D12Renderer::Samplers(const Texture* textures, uint32_t count) {
  uint32_t key = 0;
  for (uint32_t i = 0; i < count; ++i) key |= (uint32_t(textures[i].wrap) | uint32_t(textures[i].linear) << 2) << i * 3;
  const auto [found, added] = sampler_sets_.try_emplace(key, uint32_t(sampler_sets_.size()) * kMaxTextures);
  if (added) {
    if (sampler_sets_.size() > kSamplerSets) Fail("number of samplers");
    for (uint32_t i = 0; i < kMaxTextures; ++i) {
      static constexpr D3D12_TEXTURE_ADDRESS_MODE kModes[4] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_CLAMP};
      const uint32_t kind = key >> i * 3 & 7;
      D3D12_SAMPLER_DESC s{};  // outside of the border: zeros
      s.Filter = kind & 4 ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
      s.AddressU = s.AddressV = s.AddressW = kModes[kind & 3];
      s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
      device_.device->CreateSampler(&s, {samplers_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(found->second + i) * sampler_size_});
    }
  }
  return {samplers_->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(found->second) * sampler_size_};
}

ID3D12PipelineState* D3D12Renderer::GetPipeline(const ShaderPair& pair, DXGI_FORMAT format) {
  Ptr<ID3D12PipelineState>& pipeline = pipelines_[uint32_t(pair.vertex) | uint32_t(pair.pixel) << 8 | uint32_t(pair.blend) << 16 | uint32_t(format == DXGI_FORMAT_R16G16B16A16_FLOAT) << 24];
  if (pipeline) return pipeline.Get();
  const bool points = pair.vertex == VertexShader::kPoint;
  const VertexLayout& layout = kVertexLayouts[size_t(pair.vertex)];
  static constexpr DXGI_FORMAT kFloats[5] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT};
  D3D12_INPUT_ELEMENT_DESC elements[3];
  for (uint32_t i = 0; i < layout.attributes; ++i) {
    elements[i] = {"A", i, kFloats[layout.attribute[i].floats], 0, layout.attribute[i].offset, points ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, points ? 1u : 0u};
  }
  D3D12_GRAPHICS_PIPELINE_STATE_DESC info{};
  info.pRootSignature = draw_layout_.Get();
  info.VS = kVertexCode[size_t(pair.vertex)];
  info.PS = pair.pixel == PixelShader::kComposite && device_.hdr ? kCompositeHdr : kPixelCode[size_t(pair.pixel)];
  D3D12_RENDER_TARGET_BLEND_DESC& blend = info.BlendState.RenderTarget[0];
  blend.BlendEnable = pair.blend != Blend::kReplace;
  blend.SrcBlend = blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ONE;
  blend.SrcBlendAlpha = pair.blend == Blend::kDarken ? D3D12_BLEND_ZERO : D3D12_BLEND_ONE;
  blend.BlendOp = pair.blend == Blend::kDarken ? D3D12_BLEND_OP_MIN : D3D12_BLEND_OP_ADD;
  blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  blend.LogicOp = D3D12_LOGIC_OP_NOOP;
  blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  info.SampleMask = ~0u;
  info.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  info.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  info.RasterizerState.DepthClipEnable = TRUE;
  info.InputLayout = {elements, layout.attributes};
  info.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  info.NumRenderTargets = 1;
  info.RTVFormats[0] = format;
  info.SampleDesc.Count = 1;
  Check(device_.device->CreateGraphicsPipelineState(&info, IID_PPV_ARGS(&pipeline)), "CreateGraphicsPipelineState");
  return pipeline.Get();
}

void D3D12Renderer::AddIndices(const IndexList& list) {
  Indices& i = indices_[list.key];
  i.count = uint32_t(list.corners.size() / 4 * 6);
  i.buffer = MakeBuffer(std::max(i.count, 1u) * 2);
  uint16_t* out = reinterpret_cast<uint16_t*>(i.buffer.map);
  for (size_t q = 0; q + 3 < list.corners.size(); q += 4) {
    for (uint32_t k : {0u, 1u, 3u, 3u, 1u, 2u}) *out++ = list.corners[q + k];
  }
}

// ---- drawing ----

void D3D12Renderer::Clear(Image& target, const std::array<float, 4>& color) {
  Use(target, kTarget);
  list_->ClearRenderTargetView(target.view, color.data(), 0, nullptr);
}

void D3D12Renderer::DrawOp(const Frame& frame, const Op& op) {
  const Draw& draw = op.draw;
  const bool points = draw.vertex == VertexShader::kPoint;
  const float width = float(op.surface.visible_width), height = float(op.surface.height);
  Block block;
  block.constants = draw.constants;
  if (points) {
    block.step[0] = draw.point_size / width;
    block.step[1] = draw.point_size / height;
  }
  const Texture* const textures = frame.textures.data() + draw.first_texture;
  if (draw.textures > kMaxTextures) Fail("number of textures");
  if (draw.textures) {
    SetTextures(textures, draw.textures);
    if (const D3D12_GPU_DESCRIPTOR_HANDLE samplers = Samplers(textures, draw.textures); samplers.ptr != set_.samplers) {
      set_.samplers = samplers.ptr;
      list_->SetGraphicsRootDescriptorTable(kSamplers, samplers);
    }
  }
  for (uint32_t i = 0; i < draw.textures; ++i) block.scale[i] = textures[i].scale;
  if (draw.vertex == VertexShader::kPass) {
    // The glow is made of single texels of the scaled picture.
    const uint32_t whole = ReadableTexture(textures[0]).scale > 4 ? (device_.scale_quarters + 3) / 4 : 1;
    block.step[0] = 1.0f / float(textures[0].width * whole);
    block.step[1] = 1.0f / float(textures[0].height * whole);
  }

  Image& target = Target(op.surface);
  Use(target, kTarget);
  if (set_.target != &target) {
    set_.target = &target;
    list_->OMSetRenderTargets(1, &target.view, FALSE, nullptr);
    set_.width = 0;
  }
  const uint32_t w = op.surface.visible_width * target.scale / 4, h = op.surface.height * target.scale / 4;
  if (set_.width != w || set_.height != h) {
    set_.width = w, set_.height = h;
    const D3D12_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(w), LONG(h)};
    list_->RSSetViewports(1, &viewport);
    list_->RSSetScissorRects(1, &scissor);
  }
  if (ID3D12PipelineState* const pipeline = GetPipeline({draw.vertex, draw.pixel, draw.blend}, target.format); pipeline != set_.pipeline) {
    set_.pipeline = pipeline;
    list_->SetPipelineState(pipeline);
  }
  if (const D3D_PRIMITIVE_TOPOLOGY topology = points ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; topology != set_.topology) {
    set_.topology = topology;
    list_->IASetPrimitiveTopology(topology);
  }
  list_->SetGraphicsRoot32BitConstants(kBlock, sizeof block / 4, &block, 0);
  const VertexMemory& memory = draw.memory < frame.full.size() ? frame.full[draw.memory] : frame.vertices;
  const D3D12_VERTEX_BUFFER_VIEW vertices{memory.owner + draw.vertices, UINT(memory.size - draw.vertices), kVertexLayouts[size_t(draw.vertex)].stride};
  list_->IASetVertexBuffers(0, 1, &vertices);

  constexpr uint64_t kSharedQuads = ~uint64_t(0);
  const auto set_indices = [this](uint64_t key, const Buffer& b, DXGI_FORMAT format) {
    if (set_.indices == key) return;
    set_.indices = key;
    const D3D12_INDEX_BUFFER_VIEW view{b.buffer->GetGPUVirtualAddress(), UINT(b.size), format};
    list_->IASetIndexBuffer(&view);
  };
  if (points) {
    list_->DrawInstanced(4, draw.count, 0, 0);
  } else if (draw.indices) {
    const Indices& i = indices_.at(draw.indices);
    set_indices(draw.indices, i.buffer, DXGI_FORMAT_R16_UINT);
    list_->DrawIndexedInstanced(i.count, 1, 0, INT(draw.base), 0);
  } else {
    if (draw.count > kQuads) Fail("number of quads");
    set_indices(kSharedQuads, quads_, DXGI_FORMAT_R32_UINT);
    list_->DrawIndexedInstanced(draw.count * 6, 1, 0, 0, 0);
  }
  ++stats_.draws;
}

void D3D12Renderer::Resolve(const Op& op) {
  const Texture& t = op.texture;
  Image& source = Target(op.surface);
  Image& texture = ResolvedTexture(t);
  if (texture.scale != source.scale) Fail("copy of a target into a texture of another size");
  ResolveBlock block;
  block.width = std::min<uint32_t>(t.width, op.surface.width) * texture.scale / 4;
  block.height = std::min<uint32_t>(t.height, (op.surface.height + 7) & ~7u) * texture.scale / 4;
  block.factor = t.scale;
  block.swap = t.format == TextureFormat::k2101010;
  Use(source, kRead);
  Use(texture, kWrite);
  const uint32_t views = AllocateViews(2);
  device_.device->CreateShaderResourceView(source.image.Get(), nullptr, ViewCpu(views));
  device_.device->CreateUnorderedAccessView(texture.image.Get(), nullptr, nullptr, ViewCpu(views + 1));
  list_->SetPipelineState(resolve_pipeline_.Get());
  set_.pipeline = nullptr;
  list_->SetComputeRoot32BitConstants(kSize, sizeof block / 4, &block, 0);
  list_->SetComputeRootDescriptorTable(kSource, ViewGpu(views));
  list_->SetComputeRootDescriptorTable(kDest, ViewGpu(views + 1));
  list_->Dispatch((block.width + 7) / 8, (block.height + 7) / 8, 1);
}

void D3D12Renderer::DrawFrame(const Frame& frame) {
  for (const IndexList& list : frame.indices) AddIndices(list);
  for (const Op& op : frame.ops) {
    switch (op.type) {
      case Op::Type::kDraw: DrawOp(frame, op); break;
      case Op::Type::kResolve: Resolve(op); break;
      case Op::Type::kClear: Clear(Target(op.surface), op.clear_color); break;
      case Op::Type::kPresent: {
        Image& target = Target(op.surface);
        Use(target, kRead);
        output_ = {target.image.Get(), target.format, target.width, op.surface.height * target.scale / 4, op.surface.width, op.surface.height};
        break;
      }
    }
  }
}

void D3D12Renderer::BeginFrame(std::unique_ptr<Frame> frame) {
  const uint32_t index = frame_number_++ % kSlots;
  slot_ = &slots_[index];
  if (slot_->fence) {
    WaitFor(slot_->fence);
    slot_->fence = 0;
    if (queries_) {
      const uint64_t* const t = reinterpret_cast<const uint64_t*>(times_.map) + 2 * index;
      if (t[1] > t[0]) stats_.gpu_ms += double(t[1] - t[0]) * tick_ms_;
    }
  }
  slot_->retired.clear();
  slot_->upload.used = 0;
  if (slot_->frame) {  // it keeps the largest vertex buffer
    for (VertexMemory& v : slot_->frame->full) reinterpret_cast<ID3D12Resource*>(v.handle)->Release();
    slot_->frame->full.clear();
    recorder_->Recycle(std::move(slot_->frame));
  }
  slot_->frame = std::move(frame);
  views_used_ = 0;
  bound_.clear();
  set_ = {};
  Check(slot_->allocator->Reset(), "Reset (allocator)");
  Check(list_->Reset(slot_->allocator.Get(), nullptr), "Reset (list)");
  ID3D12DescriptorHeap* const heaps[] = {views_.Get(), samplers_.Get()};
  list_->SetDescriptorHeaps(2, heaps);
  list_->SetGraphicsRootSignature(draw_layout_.Get());
  list_->SetComputeRootSignature(resolve_layout_.Get());
  if (queries_) list_->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index);
}

void D3D12Renderer::EndFrame() {
  if (queries_) {
    const uint32_t first = 2 * uint32_t(slot_ - slots_.data());
    list_->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first + 1);
    list_->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first, 2, times_.buffer.Get(), first * sizeof(uint64_t));
  }
  Check(list_->Close(), "Close");
  ID3D12CommandList* const lists[] = {list_.Get()};
  device_.queue->ExecuteCommandLists(1, lists);
  Check(device_.queue->Signal(fence_.Get(), fence_value_ + 1), "Signal");
  slot_->fence = ++fence_value_;
}

void D3D12Renderer::ReportTimes() {
  if (++stats_.frames < 600) return;
  if (device_.stats) {
    device_.log(false, "renderer, 600 frames: GPU " + std::to_string(stats_.gpu_ms / 600) + " ms, processor " + std::to_string(stats_.record_ms / 600) + " ms, " + std::to_string(stats_.vertex_bytes / 600 >> 10) + " KB of vertices, " +
                           std::to_string(stats_.draws / 600) + " draws, repeated pictures " + std::to_string(stats_.repeats) + ", pipelines " + std::to_string(pipelines_.size()) + ", textures " +
                           std::to_string(loaded_.size() + resolved_.size()) + ", descriptors " + std::to_string(views_used_));
  }
  stats_ = {};
}

bool D3D12Renderer::Record(Call call, const uint8_t* memory, const uint32_t* r) {
  if (failed_.load(std::memory_order_relaxed)) return false;
  try {
    recorder_->Record(call, memory, r);
    return true;
  } catch (const std::exception& e) {
    failed_ = true;
    device_.log(true, std::string("renderer off, recording: ") + e.what());
    return false;
  }
}

D3D12Renderer::Output D3D12Renderer::Render() {
  if (failed_.load(std::memory_order_relaxed)) return {};
  do {
    std::unique_ptr<Frame> frame = recorder_->Next();
    if (!frame) {
      ++stats_.repeats;
      return output_;
    }
    const auto start = std::chrono::steady_clock::now();
    try {
      stats_.vertex_bytes += frame->vertices.used;
      for (const VertexMemory& v : frame->full) stats_.vertex_bytes += v.used;
      BeginFrame(std::move(frame));
      DrawFrame(*slot_->frame);
      EndFrame();
    } catch (const std::exception& e) {
      failed_ = true;
      device_.log(true, std::string("renderer off, drawing: ") + e.what());
      return {};
    }
    stats_.record_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ReportTimes();
  } while (recorder_->waiting() > kMaxWaiting);
  return output_;
}

}  // namespace gw2
