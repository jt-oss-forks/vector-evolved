// Isolate the portable frame code from the renderer and SDK.
// The benchmark builds a synthetic list in a sparse mapping, just like the ABI test.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include "frame_cycle.h"
#include "guest_memory.h"

#ifdef VE_TEST_FTLC
extern "C" __attribute__((import_module("kernel32.dll")))
void* VirtualAlloc(void*, uint64_t, uint32_t, uint32_t);
extern "C" __attribute__((import_module("kernel32.dll")))
int VirtualFree(void*, uint64_t, uint32_t);
#else
#include <windows.h>
#endif

int main() {
  using namespace gw2;
  constexpr uint32_t start = 0x82180000, list = 0x82181390;
  constexpr uint32_t first_node = start + 0x4000, first_object = start + 0x30000;
  constexpr int count = 1024, steps = 600;
  auto* base = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x82200000ull, 0x2000, 1));
  if (!base || !VirtualAlloc(base + start, 0x80000, 0x1000, 4)) return 1;
  PutU32(base, list + 4, first_node);
  for (int i = 0; i < count; ++i) {
    const auto node = first_node + 8 * i, obj = first_object + 32 * i;
    PutU32(base, node, obj);
    PutU32(base, node + 4, i == count - 1 ? 0 : node + 8);
    PutU32(base, obj, i + 1);
    PutFloat(base, obj + 4, float(i));
    PutFloat(base, obj + 8, -float(i));
  }
  uint64_t checksum = 0, changes = 0;
  FrameCycle cycle;
  int simulated = 0;
  using Clock = std::chrono::steady_clock;
  const auto begin = Clock::now();
  for (int n = 0; n < steps * 4; ++n) {
    const auto result = cycle.RunPicture(base, {n + 1, 4, 0, 0}, [&](Phase phase) {
      if (phase == Phase::Step) {
        ++simulated;
        for (int i = 0; i < count; ++i) {
          const auto obj = first_object + 32 * i;
          PutFloat(base, obj + 4, GetFloat(base, obj + 4) + 1.0f);
          PutFloat(base, obj + 8, GetFloat(base, obj + 8) - 0.5f);
          PutFloat(base, obj + 20, GetFloat(base, obj + 20) + 0.125f);
        }
      } else if (phase == Phase::Draw) {
        const auto obj = first_object + 32 * (n % count);
        checksum += GetU32(base, obj + 4) + uint64_t(GetU32(base, obj + 8)) + GetU32(base, obj + 20);
      }
      return true;
    });
    changes += result.moved;
  }
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count();
  if (simulated != steps || changes != uint64_t(steps) * 3 * 3 * count) return 2;
  for (int i = 0; i < count; ++i) {
    const auto obj = first_object + 32 * i;
    if (GetFloat(base, obj + 4) != i + steps || GetFloat(base, obj + 8) != -i - steps * .5f ||
        GetFloat(base, obj + 20) != steps * .125f) return 3;
  }
  VirtualFree(base, 0, 0x8000);
  std::printf("%lld %llu\n", static_cast<long long>(us), static_cast<unsigned long long>(checksum));
  return 0;
}
