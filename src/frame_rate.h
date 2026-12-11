#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace iron_man_2 {

inline constexpr std::string_view kFrameRateSetting = "iron_man_2_frame_rate";
inline constexpr int kFrameRateOriginal = 30;
inline constexpr int kFrameRateVblank = 60;
inline constexpr int kFrameRateDefault = 60;
inline constexpr int kFrameRates[] = {30, 60, 90, 120, 144, 165, 240};

inline bool IsFrameRateChoice(int fps) {
  return std::find(std::begin(kFrameRates), std::end(kFrameRates), fps) != std::end(kFrameRates);
}

// The launcher's choices; any other value (an old or hand-edited one) is the default.
inline int NormalizeFrameRate(int fps) {
  return IsFrameRateChoice(fps) ? fps : kFrameRateDefault;
}

// English labels; the launcher translates them through its UI text table.
inline std::string FrameRateLabel(int fps) {
  std::string label = std::to_string(fps) + " FPS";
  if (fps == kFrameRateOriginal) {
    label += " (Original)";
  } else if (fps == kFrameRateDefault) {
    label += " (Recommended)";
  }
  return label;
}

inline std::vector<std::pair<std::string, std::string>> FrameRateChoices() {
  std::vector<std::pair<std::string, std::string>> choices;
  for (const int fps : kFrameRates) {
    choices.emplace_back(std::to_string(fps), FrameRateLabel(fps));
  }
  return choices;
}

// The guest D3D's flip callback (sub_8241E0A0) takes the frontbuffer address, the present interval in bits 8-11
// (vblanks per flip, 0 for at once) and a tearing threshold in the low byte; sub_8241E250 builds it from the device's
// PresentationInterval, which the game sets to TWO for its 30.0 frame-rate target.
inline constexpr uint32_t kFlipCallback = 0x8241E0A0;
inline constexpr uint32_t kFlipIntervalShift = 8;
inline constexpr uint32_t kFlipIntervalMask = 0xFu << kFlipIntervalShift;

inline uint32_t FlipInterval(uint32_t argument) {
  return (argument & kFlipIntervalMask) >> kFlipIntervalShift;
}

// 30 keeps the game's interval. 60 flips at every guest vblank, which stays at 60 Hz; faster rates flip
// at once, and the host limiter paces the fixed ones. The game's update already scales by the measured frame time
// (sub_823B5318), so every flip is a newly simulated and rendered frame.
inline uint32_t FlipIntervalFor(int fps, uint32_t original) {
  if (fps == kFrameRateOriginal) {
    return original;
  }
  return fps == kFrameRateVblank ? 1 : 0;
}

inline uint32_t FlipArgumentFor(int fps, uint32_t argument) {
  return (argument & ~kFlipIntervalMask) | (FlipIntervalFor(fps, FlipInterval(argument)) << kFlipIntervalShift);
}

inline bool PacedByHost(int fps) {
  return fps > kFrameRateVblank;
}

inline const char* FramePacingMode(int fps) {
  if (fps == kFrameRateOriginal) {
    return "guest present interval";
  }
  if (fps == kFrameRateVblank) {
    return "every guest vblank";
  }
  return "immediate flip with host limiter";
}

// sub_823B5318 stores time_scale / measured frame time here each frame; every update step is their quotient.
inline constexpr uint32_t kGuestMeasuredFps = 0x8288D9F4;
inline constexpr uint32_t kGuestTimeScale = 0x8287AED0;

struct GuestWord {
  uint32_t address;
  uint32_t value;
};

// The flip callback's prologue and the instructions that decode its argument; any other image keeps the game's
// own pacing.
inline constexpr std::array<GuestWord, 6> kFlipCallbackFingerprint = {{
    {0x8241E0A0, 0x7D8802A6},  // mflr r12
    {0x8241E0AC, 0x7C7E1B78},  // mr r30,r3
    {0x8241E0E0, 0x815F4184},  // lwz r10,16772(r31)
    {0x8241E0E4, 0x817F5504},  // lwz r11,21764(r31)
    {0x8241E0E8, 0x57DDC73E},  // rlwinm r29,r30,24,28,31
    {0x8241E0F0, 0x57DB063E},  // clrlwi r27,r30,24
}};

template <typename LoadWord>
bool MatchesFingerprint(const auto& words, LoadWord load) {
  return std::all_of(std::begin(words), std::end(words),
                     [&](const GuestWord& word) { return load(word.address) == word.value; });
}

using LimiterClock = std::chrono::steady_clock;

inline LimiterClock::duration FramePeriod(int fps) {
  if (fps <= 0) {
    return LimiterClock::duration::zero();
  }
  return std::chrono::duration_cast<LimiterClock::duration>(std::chrono::duration<double>(1.0 / fps));
}

// The schedule of the frame limiter. Next() gives the time the caller has to wait for, if any.
class FrameLimiter {
 public:
  std::optional<LimiterClock::time_point> Next(int fps, LimiterClock::time_point now) {
    const auto period = FramePeriod(fps);
    if (period == LimiterClock::duration::zero()) {
      armed_ = false;
      return std::nullopt;
    }
    if (!armed_ || fps != fps_) {
      armed_ = true;
      fps_ = fps;
      target_ = now + period;
      return std::nullopt;
    }
    const auto deadline = target_;
    target_ = now - deadline > period ? now + period : deadline + period;
    if (deadline <= now) {
      return std::nullopt;
    }
    return deadline;
  }

  void Reset() { armed_ = false; }

 private:
  bool armed_ = false;
  int fps_ = 0;
  LimiterClock::time_point target_;
};

// Blocks the calling thread until the deadline: a high-resolution timer for most of it, then a short spin.
void WaitUntil(LimiterClock::time_point deadline);

int ConfiguredFrameRate();

// Called by the VdSwap hook before the swap: waits for the next frame time at the rates the vblank does not pace.
void PaceGuestFrame();

}  // namespace iron_man_2
