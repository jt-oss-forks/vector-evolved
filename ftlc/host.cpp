#include <windows.h>
#include <cstdlib>
#include <type_traits>
#include "dispatch.h"
#include "guest_memory.h"

namespace gw2 {
FrameApi frame_api;

// Exercise the actual exported functions against sparse, synthetic guest memory.
// The camera and a moving object must be restored exactly.
static int CheckMotion() {
  constexpr uint32_t start = 0x82180000, view = 0x821A1D80, list = 0x82181390;
  constexpr uint32_t link = start + 0x2000, object = start + 0x3000;
  auto* base = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x82200000ull, MEM_RESERVE, PAGE_NOACCESS));
  if (!base) return 41;
  if (!VirtualAlloc(base + start, 0x80000, MEM_COMMIT, PAGE_READWRITE)) {
    VirtualFree(base, 0, MEM_RELEASE);
    return 42;
  }
  PutU32(base, list + 4, link);
  PutU32(base, link, object);
  PutU32(base, object, 1);
  PutFloat(base, object + 4, 4.f);
  PutFloat(base, view, 10.f);
  FrameCycle cycle;
  bool blended = false;
  int calls = 0;
  const auto result = cycle.RunPicture(base, {1, 4, 0, 0}, [&](Phase phase) {
    if (phase == Phase::Step && calls == 0) {
      PutFloat(base, object + 4, 12.f);
      PutFloat(base, view, 14.f);
    }
    if (phase == Phase::Draw && calls == 2)
      blended = GetFloat(base, object + 4) == 6.f && GetFloat(base, view) == 11.f;
    ++calls;
    return true;
  });
  const bool restored = GetFloat(base, object + 4) == 12.f && GetFloat(base, view) == 14.f;
  // Test regular scheduling, catching up two steps and dropping a long stall.
  auto tick = [&](int64_t now) {
    return cycle.RunPicture(base, {now, 0, 0, 0}, [](Phase) { return true; }).steps;
  };
  const bool timing = tick(1) == 1 && tick(4000000) == 0 && tick(34000000) == 2 && tick(999000000) == 1;
  // A stop raised while drawing must return to the host as an exception only
  // after the executable has restored the guest memory.
  struct Stop {};
  bool stopped = false;
  try {
    cycle.RunPicture(base, {1100000000, 0, 0, 0}, [&](Phase phase) {
      if (phase == Phase::Step) PutFloat(base, object + 4, 20.f);
      if (phase == Phase::Draw) throw Stop{};
      return true;
    });
  } catch (const Stop&) {
    stopped = GetFloat(base, object + 4) == 20.f;
  }
  VirtualFree(base, 0, MEM_RELEASE);
  if (!blended || result.steps != 1 || result.moved != 2) return 43;
  if (!restored) return 44;
  if (!timing) return 45;
  return stopped ? 0 : 46;
}
}  // namespace gw2

extern "C" __declspec(dllexport) int VectorPhase(void* invocation, int32_t phase) noexcept {
  auto& call = *static_cast<gw2::Invocation*>(invocation);
  try {
    return call.call(call.target, static_cast<gw2::Phase>(phase));
  } catch (...) {
    call.error = std::current_exception();
    return 0;
  }
}

extern "C" __declspec(dllexport) int StartVectorHost() {
  const HMODULE exe = GetModuleHandleW(nullptr);
  auto bind = [exe](auto& field, const char* name) {
    field = reinterpret_cast<std::remove_reference_t<decltype(field)>>(GetProcAddress(exe, name));
    return field != nullptr;
  };
  auto& api = gw2::frame_api;
  if (!bind(api.create, "FrameNew") || !bind(api.release, "FrameFree") ||
      !bind(api.picture, "FramePicture")) return 40;
  if (std::getenv("VE_TEST_FTLC_MOTION")) return gw2::CheckMotion();
  return wWinMain(exe, nullptr, nullptr, SW_SHOWDEFAULT);
}
