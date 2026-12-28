// The game's main loop, rewritten so that pictures do not have to follow the simulation. The original runs its input,
// flow, simulation and sound functions and then draws, once per 60 Hz picture. Here the first group runs 60 times per
// second and drawing runs as often as the display takes pictures, with the moving things placed between two steps.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

#include <rex/apu/audio_system.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "game_functions.h"
#include "frame_limiter.h"
#include "guest_memory.h"
#include "frame_cycle.h"
#ifdef VE_FTLC_HOST
#include "ftlc/dispatch.h"
#endif
#include "overlays.h"
#include "picture.h"

namespace gw2 {
namespace {
using Clock = std::chrono::steady_clock;
constexpr int kMostBoardRequests = 8;    // that one page of a leaderboard makes, one after the other

std::atomic<double> g_picture_rate{60.0};
std::atomic<bool> g_own_pace{false};
std::atomic<bool> g_round{false};
std::atomic<uint64_t> g_ticks{0};

int Number(const char* name) {
  const char* text = std::getenv(name);
  return text ? std::clamp(std::atoi(text), 0, 16) : 0;
}

// Waits until the next picture is due. The wait comes before the pads are read, so a picture shows the newest input.
class Pacer {
 public:
  void Wait() {
    static const bool testing = Number("GW2_TEST_PICTURES_PER_STEP") > 1 || Number("GW2_TEST_STEPS_PER_PICTURE") > 1 || std::getenv("GW2_REPLAY_VERIFY");
    const double rate = g_picture_rate;
    if (testing || !g_own_pace || rate >= 1000.0) return;
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / rate));
    auto now = Clock::now();
    due_ += period;
    if (now - due_ > period) due_ = now;  // late: starts again from here
    while ((now = Clock::now()) < due_) {
      constexpr auto kSpin = std::chrono::microseconds(300);  // a sleep ends too late by about as much
      if (due_ - now > kSpin) Sleep(due_ - now - kSpin); else std::this_thread::yield();
    }
  }

 private:
  void Sleep(Clock::duration time) {
#if defined(_WIN32)
    LARGE_INTEGER from_now;
    from_now.QuadPart = -std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(time).count() / 100);
    if (timer_ && SetWaitableTimer(timer_, &from_now, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer_, 1000);
      return;
    }
#endif
    std::this_thread::sleep_for(time);
  }
#if defined(_WIN32)
  HANDLE timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
  Clock::time_point due_ = Clock::now();
};

// Logs what really happened, once every ten seconds.
class RateLog {
 public:
  void Count(int steps, size_t moved) {
    const auto now = Clock::now();
    longest_ = std::max(longest_, now - last_), last_ = now;
    steps_ += steps, ++pictures_, moved_ += moved;
    const double seconds = std::chrono::duration<double>(now - start_).count();
    if (seconds < 10.0) return;
    REXLOG_INFO("Main loop: {:.1f} steps and {:.1f} pictures per second, the longest took {:.1f} ms, {:.0f} values moved per picture",
                steps_ / seconds, pictures_ / seconds, std::chrono::duration<double, std::milli>(longest_).count(), double(moved_) / pictures_);
    if (auto* audio = REX_AUDIO()) {
      const auto stats = audio->GetStats();
      REXLOG_INFO("Sound: {:.1f} ms late, {} frames waiting, {} gaps, {} channels", stats.latency_us / 1000.0,
                  stats.queued_frames, stats.underruns - gaps_, audio->GetOutputChannels());
      gaps_ = stats.underruns;
    }
    steps_ = pictures_ = 0, moved_ = 0, longest_ = {}, start_ = now;
  }

 private:
  Clock::time_point start_ = Clock::now(), last_ = start_;
  Clock::duration longest_{};
  int steps_ = 0, pictures_ = 0;
  size_t moved_ = 0;
  uint64_t gaps_ = 0;
};
}  // namespace

void SetPictureRate(double rate) { g_picture_rate = rate; }
void SetOwnPace(bool on) { g_own_pace = on; }
void SetReplayRoundActive(bool active) { g_round = active; }
bool ReplayRoundActive() { return g_round; }
uint64_t SimulationTicks() { return g_ticks; }
void CountSimulationTick() { ++g_ticks; }
}  // namespace gw2

namespace {
constexpr uint32_t kBoardLoading = 0x821EB5B3, kBoardAskAgain = 0x821EB5B1;  // the leaderboard screen's own flags

// Fills a leaderboard page before it is drawn. Our answers are ready at once, and the game's loading screen, made for a
// slow service, would only flash up for a step.
void FinishBoardRequests(PPCContext& ctx, uint8_t* base) {
  for (int i = 0; i < gw2::kMostBoardRequests && (base[kBoardLoading] || base[kBoardAskAgain]); ++i) {
    sub_82089DF8(ctx, base);
    sub_820812E8(ctx, base);
  }
}
}  // namespace

// The main loop. It never returns, but ends with an exception when the program closes.
REX_HOOK_RAW(sub_82037E00) {
  ctx.r1.u32 -= 96;
  sub_82037C20(ctx, base);  // start-up
  gw2::FrameCycle cycle;
  const int pictures = gw2::Number("GW2_TEST_PICTURES_PER_STEP"), steps = gw2::Number("GW2_TEST_STEPS_PER_PICTURE");
  const char* verify = std::getenv("GW2_REPLAY_VERIFY");
  const bool verifying = verify && *verify;
  gw2::Pacer pacer;
  gw2::RateLog log;
  for (;;) {
    pacer.Wait();
    if (ctx.stop_requested && ctx.stop_requested->load(std::memory_order_acquire)) throw rex::ThreadStop{};  // the program closes
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(gw2::Clock::now().time_since_epoch());
    const gw2::FrameTime time{now.count(), pictures, steps, verifying || std::abs(gw2::g_picture_rate - 60.0) < 1.0};
    const auto result = cycle.RunPicture(base, time, [&](gw2::Phase phase) {
      if (phase == gw2::Phase::Board) {
        FinishBoardRequests(ctx, base);
      } else if (phase == gw2::Phase::Draw) {
        sub_8205E670(ctx, base);
        gw2::picture::Draw(ctx, base);
        gw2::CountPicture();
        static const bool crash = std::getenv("GW2_TEST_CRASH");
        if (crash) *reinterpret_cast<volatile int*>(8) = 1;
      } else {
        sub_8212DFE8(ctx, base);  // finished file requests
        if (ctx.r3.u32 & 0xFF) sub_82031E80(ctx, base);
        ctx.r3.u64 = 0x8219D3D4;  // the pads
        sub_82038300(ctx, base);
        sub_82068CF8(ctx, base);
        sub_8207E3D0(ctx, base);  // system notifications
        sub_820812E8(ctx, base);
        sub_82089DF8(ctx, base);
        sub_82033E18(ctx, base);  // the flow of menus and rounds
        sub_820366A0(ctx, base);  // the simulation
        sub_8207A0A8(ctx, base);  // the sound
      }
      return true;
    });
    sub_8205E8A8(ctx, base);  // presents
    log.Count(result.steps, result.moved);
  }
}
