#pragma once
#include <exception>
#include "frame_cycle.h"

namespace gw2 {
struct FrameApi {
  void* (*create)();
  void (*release)(void*);
  void (*picture)(void*, void*, uint8_t*, const FrameTime*, FrameResult*);
};
extern FrameApi frame_api;

// Only the host ever sees a C++ callable, the PPC context or an SDK exception.
struct Invocation {
  void* target;
  bool (*call)(void*, Phase);
  std::exception_ptr error;
};

class FrameCycle {
 public:
  FrameCycle() : state_(frame_api.create()) {}
  FrameCycle(const FrameCycle&) = delete;
  FrameCycle& operator=(const FrameCycle&) = delete;
  ~FrameCycle() { frame_api.release(state_); }

  template<class Run>
  FrameResult RunPicture(uint8_t* base, const FrameTime& time, Run&& run) {
    Invocation invocation{&run, [](void* target, Phase phase) {
      return (*static_cast<decltype(&run)>(target))(phase);
    }, {}};
    FrameResult result{};
    frame_api.picture(state_, &invocation, base, &time, &result);
    if (invocation.error) std::rethrow_exception(invocation.error);
    return result;
  }

 private:
  void* state_;
};
}  // namespace gw2
