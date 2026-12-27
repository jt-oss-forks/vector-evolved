// d3d12_renderer.h: draws the frames of the recorder (frame_recorder.h) with Direct3D 12 and our own shaders (shaders/).
// The same steps as in vulkan_renderer.cpp, which explains what the game needs.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "frame_recorder.h"
#include "gpu/xenos/host/d3d12/d3d12_api.h"

namespace gw2 {

// What the host program hands over.
struct D3D12RendererDevice {
  ID3D12Device* device = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  uint32_t scale_quarters = 4;  // size of the targets in quarters of the size the game asks for: 8 is twice 720p
  bool hdr = false;             // the picture goes past 1.0 where the game adds light
  bool stats = false;           // logs times every 600 frames
  std::function<void(bool error, const std::string&)> log;
};

class D3D12Renderer {
 public:
  explicit D3D12Renderer(D3D12RendererDevice device);
  ~D3D12Renderer();

  // Game thread: one call of the game to its D3D library. False once the renderer has given up.
  bool Record(Call call, const uint8_t* memory, const uint32_t* r);

  struct Output {
    ID3D12Resource* resource = nullptr;  // in the states kRead, 2_10_10_10, with hdr RGBA16F
    DXGI_FORMAT format{};
    uint32_t width = 0, height = 0;
    uint32_t guest_width = 0, guest_height = 0;  // before scaling
  };
  static constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  // Presenting thread: draws the next recorded frame and submits it. Without a new frame it returns the last picture.
  Output Render();

 private:
  template <typename T>
  using Ptr = Microsoft::WRL::ComPtr<T>;

  struct Buffer {
    Ptr<ID3D12Resource> buffer;
    uint64_t size = 0, used = 0;
    uint8_t* map = nullptr;
  };
  struct Image {
    Ptr<ID3D12Resource> image;
    DXGI_FORMAT format{};
    uint32_t width = 0, height = 0;
    uint32_t scale = 4;  // size in quarters of the size the game asks for
    D3D12_RESOURCE_STATES state{};
    // Targets:
    D3D12_CPU_DESCRIPTOR_HANDLE view{};
    // Textures:
    uint64_t hash = 0;     // of the guest memory it was loaded from
    uint32_t checked = 0;  // the frame that compared the hash last
  };
  struct Slot {  // what one frame needs until the graphics chip is done with it
    Ptr<ID3D12CommandAllocator> allocator;
    uint64_t fence = 0;  // value after its commands, 0: not in use
    uint32_t views = 0;  // the first of its descriptors
    Buffer upload;
    std::vector<Buffer> retired;
    std::unique_ptr<Frame> frame;
  };

  void BeginFrame(std::unique_ptr<Frame> frame);
  void DrawFrame(const Frame& frame);
  void EndFrame();
  void DrawOp(const Frame& frame, const Op& op);
  void Resolve(const Op& op);
  void Clear(Image& target, const std::array<float, 4>& color);
  void AddIndices(const IndexList& list);
  void ReportTimes();
  void WaitFor(uint64_t fence);

  uint32_t ScaleOf(uint32_t width, uint32_t height) const;
  Image& Target(const Surface& surface);
  Image& ReadableTexture(const Texture& texture);
  Image& ResolvedTexture(const Texture& texture);
  void SetTextures(const Texture* textures, uint32_t count);
  D3D12_GPU_DESCRIPTOR_HANDLE Samplers(const Texture* textures, uint32_t count);
  ID3D12PipelineState* GetPipeline(const ShaderPair& pair, DXGI_FORMAT format);
  DXGI_FORMAT TargetFormat(bool is_float) const;

  Buffer MakeBuffer(uint64_t size, D3D12_HEAP_TYPE heap = D3D12_HEAP_TYPE_UPLOAD);
  Image MakeImage(uint32_t width, uint32_t height, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags);
  uint32_t AllocateViews(uint32_t count);
  D3D12_CPU_DESCRIPTOR_HANDLE ViewCpu(uint32_t index) const;
  D3D12_GPU_DESCRIPTOR_HANDLE ViewGpu(uint32_t index) const;
  void Upload(Image& image, const std::vector<uint8_t>& texels);
  void Use(Image& image, D3D12_RESOURCE_STATES state);
  Ptr<ID3D12RootSignature> MakeRootSignature(const D3D12_ROOT_SIGNATURE_DESC& desc);
  void MakeLayouts();
  void MakeHeaps();
  void MakeSlots();

  D3D12RendererDevice device_;
  std::unique_ptr<FrameRecorder> recorder_;
  std::atomic<bool> failed_{false};

  // Everything below belongs to the presenting thread.
  std::vector<Slot> slots_;
  uint32_t frame_number_ = 0;
  Slot* slot_ = nullptr;
  Ptr<ID3D12GraphicsCommandList> list_;
  Ptr<ID3D12Fence> fence_;
  uint64_t fence_value_ = 0;
  HANDLE fence_event_ = nullptr;
  Output output_;

  Ptr<ID3D12RootSignature> draw_layout_, resolve_layout_;
  Ptr<ID3D12PipelineState> resolve_pipeline_;
  std::map<uint32_t, Ptr<ID3D12PipelineState>> pipelines_;
  Ptr<ID3D12DescriptorHeap> views_, samplers_, target_views_;
  uint32_t view_size_ = 0, sampler_size_ = 0, target_view_size_ = 0;
  uint32_t views_used_ = 0;                          // of this frame
  std::map<uint32_t, uint32_t> sampler_sets_;        // by the kinds of six samplers: place in the heap
  std::vector<std::pair<Image*, uint32_t>> bound_;   // the textures and swizzles that are set
  // What the command list has set last. Setting it again would cost time for nothing.
  struct {
    Image* target = nullptr;
    uint32_t width = 0, height = 0;
    ID3D12PipelineState* pipeline = nullptr;
    uint64_t indices = 0, samplers = 0;
    D3D_PRIMITIVE_TOPOLOGY topology{};
  } set_;

  std::map<std::tuple<uint32_t, uint32_t, bool>, Image> targets_;
  using TextureKey = std::tuple<uint32_t, uint32_t, uint32_t, TextureFormat>;  // address, size, format
  static TextureKey Key(const Texture& t) { return {t.address, t.width, t.height, t.format}; }
  std::map<TextureKey, Image> loaded_;    // from the game's memory
  std::map<TextureKey, Image> resolved_;  // copied from targets
  std::vector<uint8_t> texels_;
  Buffer quads_;  // indices for quads without own ones
  struct Indices {
    Buffer buffer;
    uint32_t count = 0;
  };
  std::map<uint64_t, Indices> indices_;

  Ptr<ID3D12QueryHeap> queries_;  // two times per slot
  Buffer times_;
  double tick_ms_ = 0;
  struct {
    uint32_t frames = 0, repeats = 0, draws = 0;
    double gpu_ms = 0, record_ms = 0;
    uint64_t vertex_bytes = 0;
  } stats_;
};

}  // namespace gw2
