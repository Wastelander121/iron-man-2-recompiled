#include "frame_rate.h"

#include <atomic>
#include <thread>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

REXCVAR_DEFINE_INT32(iron_man_2_frame_rate, iron_man_2::kFrameRateOriginal, "Iron Man 2",
                     "Experimental frame-rate target: 30 (original), 60, 90, 120, 144, 165 or 240");

namespace iron_man_2 {
namespace {

using namespace std::chrono_literals;

constexpr auto kSpinWindow = 500us;

FrameLimiter g_limiter;
std::atomic<int> g_logged_rate{0};

bool FlipCallbackMatches(const uint8_t* base) {
  static const bool matches = [base] {
    const bool ok = MatchesFingerprint(kFlipCallbackFingerprint, [base](uint32_t address) {
      return rex::memory::load_and_swap<uint32_t>(base + address);
    });
    if (!ok) {
      REXLOG_WARN("Frame rate: the flip callback does not match this build; keeping the original 30 FPS pacing");
    }
    return ok;
  }();
  return matches;
}

void LogRate(int fps) {
  if (g_logged_rate.exchange(fps) != fps) {
    REXLOG_INFO("Frame rate: {} ({})", FrameRateLabel(fps),
                fps == kFrameRateOriginal ? "guest present interval"
                : PacedByHost(fps)        ? "experimental, immediate flip with host limiter"
                                          : "experimental, every guest vblank");
  }
}

}  // namespace

#if defined(_WIN32)

void WaitUntil(LimiterClock::time_point deadline) {
  static const HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  const auto coarse = deadline - LimiterClock::now() - kSpinWindow;
  if (coarse > LimiterClock::duration::zero()) {
    if (timer) {
      LARGE_INTEGER due;
      due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(coarse).count() / 100;
      if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
      }
    } else {
      std::this_thread::sleep_for(coarse);
    }
  }
  while (LimiterClock::now() < deadline) {
    std::this_thread::yield();
  }
}

#else

void WaitUntil(LimiterClock::time_point deadline) {
  std::this_thread::sleep_until(deadline - kSpinWindow);
  while (LimiterClock::now() < deadline) {
    std::this_thread::yield();
  }
}

#endif

int ConfiguredFrameRate() {
  return FrameRateOrOriginal(REXCVAR_GET(iron_man_2_frame_rate));
}

void PaceGuestFrame() {
  const int fps = ConfiguredFrameRate();
  if (const auto deadline = g_limiter.Next(PacedByHost(fps) ? fps : 0, LimiterClock::now())) {
    WaitUntil(*deadline);
  }
}

}  // namespace iron_man_2

REX_EXTERN(__imp__sub_8241E0A0);

// Runs on the guest's graphics interrupt; only r3's interval bits change, so the callee's ABI state is untouched.
REX_HOOK_RAW(sub_8241E0A0) {
  const int fps = iron_man_2::ConfiguredFrameRate();
  if (fps != iron_man_2::kFrameRateOriginal && iron_man_2::FlipCallbackMatches(base)) {
    iron_man_2::LogRate(fps);
    ctx.r3.u32 = iron_man_2::FlipArgumentFor(fps, ctx.r3.u32);
  }
  __imp__sub_8241E0A0(ctx, base);
}
