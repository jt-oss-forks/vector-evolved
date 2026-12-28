// The executable owns frame planning and smoothing. Keep the SDK and its
// C++ objects on the other side of the Windows x64 call boundary.
#include "frame_cycle.h"

extern "C" __attribute__((import_module("vector_host.dll"))) int StartVectorHost();
extern "C" __attribute__((import_module("vector_host.dll"))) int VectorPhase(void*, int32_t);

extern "C" __attribute__((export_name("FrameNew"))) void* FrameNew() {
  return new gw2::FrameCycle();
}
extern "C" __attribute__((export_name("FrameFree"))) void FrameFree(void* state) {
  delete static_cast<gw2::FrameCycle*>(state);
}
extern "C" __attribute__((export_name("FramePicture"))) void FramePicture(
    void* state, void* invocation, uint8_t* base, const gw2::FrameTime* time, gw2::FrameResult* result) {
  *result = static_cast<gw2::FrameCycle*>(state)->RunPicture(base, *time, [&](gw2::Phase phase) {
    return VectorPhase(invocation, static_cast<int32_t>(phase)) != 0;
  });
}

int main() { return StartVectorHost(); }
