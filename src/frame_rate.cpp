#include "frame_rate.h"
#include "app_settings.h"

#include <atomic>
#include <thread>

#include <rex/ppc/hook.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/platform/thread.h>
#include <rex/ppc/context.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace iron_man_2 {
namespace {

using namespace std::chrono_literals;

constexpr auto kSpinWindow = 500us;

FrameLimiter g_limiter;
std::atomic<int> g_logged_rate{-1};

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
    REXLOG_INFO("Frame rate: {} ({})", FrameRateLabel(fps), FramePacingMode(fps));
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
  return NormalizeFrameRate(Settings().frame_rate.Get());
}

void PaceGuestFrame() {
  const int fps = ConfiguredFrameRate();
  if (const auto deadline = g_limiter.Next(PacedByHost(fps) ? fps : 0, LimiterClock::now())) {
    WaitUntil(*deadline);
  }
}

}  // namespace iron_man_2

REX_EXTERN(__imp__sub_8241E0A0);
REX_EXTERN(__imp__sub_82416DD8);

// Runs on the guest's graphics interrupt; only r3's interval bits change, so the callee's ABI state is untouched.
REX_HOOK_RAW(sub_8241E0A0) {
  const int fps = iron_man_2::ConfiguredFrameRate();
  if (fps != iron_man_2::kFrameRateOriginal && iron_man_2::FlipCallbackMatches(base)) {
    iron_man_2::LogRate(fps);
    ctx.r3.u32 = iron_man_2::FlipArgumentFor(fps, ctx.r3.u32);
  }
  __imp__sub_8241E0A0(ctx, base);
}

// The D3D wait on the GPU's read pointer polls in guest code without a kernel call, so a stop request never reaches
// it; the recompiled caller loops on this function while it returns nonzero.
REX_HOOK_RAW(sub_82416DD8) {
  if (ctx.stop_requested && ctx.stop_requested->load(std::memory_order_acquire)) {
    throw rex::ThreadStop{};
  }
  __imp__sub_82416DD8(ctx, base);
}
