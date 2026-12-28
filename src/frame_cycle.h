#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gw2 {
// All quantities crossing the Windows compiler boundary have fixed widths.
enum class Phase : int32_t { Step, Board, Draw };
struct FrameTime {
  int64_t now_ns;
  int32_t pictures;
  int32_t steps;
  int32_t present_paced;
};
struct FrameResult {
  int32_t steps;
  uint32_t moved;
};
static_assert(sizeof(FrameTime) == 24 && sizeof(FrameResult) == 8);
}  // namespace gw2

#ifndef VE_FTLC_HOST
#include "motion_smoothing.h"
namespace gw2 {
class FrameCycle {
 public:
  template<class Run>
  FrameResult RunPicture(uint8_t* base, const FrameTime& time, Run&& run) {
    const auto plan = Next(time);
    for (int i = 0; i < plan.steps; ++i) {
      smoothing_.BeforeStep(base);
      if (!run(Phase::Step)) return {};
    }
    if (!run(Phase::Board)) return {};
    smoothing_.Place(base, plan.blend);
    const bool drawn = run(Phase::Draw);
    const auto moved = static_cast<uint32_t>(smoothing_.Changed());
    smoothing_.Restore(base);
    return drawn ? FrameResult{plan.steps, moved} : FrameResult{};
  }

 private:
  MotionSmoothing smoothing_;
  static constexpr int64_t kStep = 1000000000LL / 60;
  static constexpr int kMostStepsPerPicture = 4;
  int64_t due_ = 0;
  int picture_ = -1;

  struct Plan {
    int steps = 1;
    float blend = 1.0f;  // 0: the step before the last one, 1: the last one
  };
  Plan Next(const FrameTime& time) {
    // Tests: a fixed number of pictures per step or steps per picture shows that drawing leaves the game state alone.
    const int pictures = time.pictures, steps = time.steps;
    if (steps > 1) return {steps, 1.0f};
    if (pictures > 1) {
      picture_ = (picture_ + 1) % pictures;
      return {picture_ == 0 ? 1 : 0, float(picture_ + 1) / float(pictures)};
    }
    // A replay check runs as fast as it can. At 60 pictures per second the present paces the steps.
    if (time.present_paced) return due_ = 0, Plan{};

    const auto now = time.now_ns;
    if (due_ == 0 || now - due_ > kStep * kMostStepsPerPicture) due_ = now;
    Plan plan{0, 1.0f};
    while (now >= due_) due_ += kStep, ++plan.steps;
    const float left = float(due_ - now) / float(kStep);
    plan.blend = std::clamp(1.0f - left, 0.0f, 1.0f);
    return plan;
  }

};
}  // namespace gw2
#endif
