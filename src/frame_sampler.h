#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

#include "window_host.h"

namespace iron_man_2 {

// Measures the game's swaps, which are the frames it presents, not its simulation steps.
class FrameSampler {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr double kSampleSeconds = 1.0;
  static constexpr double kStallSeconds = 2.0;

  // True when this swap closes a sample.
  bool Count(Clock::time_point now, uint32_t width, uint32_t height) {
    if (!start_) {
      start_ = now;
      return false;
    }
    ++frames_;
    ++total_;
    const double elapsed = Seconds(now);
    if (elapsed < kSampleSeconds) {
      return false;
    }
    stats_ = {frames_ / elapsed, elapsed * 1000.0 / frames_, total_, width, height};
    start_ = now;
    frames_ = 0;
    return true;
  }

  // While the game stops swapping, the rate falls instead of keeping the last good sample.
  GuestFrameStats Stats(Clock::time_point now) const {
    GuestFrameStats stats = stats_;
    if (stats.frame_count == 0 || !start_ || Seconds(now) < kStallSeconds) {
      return stats;
    }
    const double elapsed = Seconds(now);
    stats.fps = frames_ / elapsed;
    stats.frame_time_ms = elapsed * 1000.0 / std::max<uint64_t>(frames_, 1);
    return stats;
  }

 private:
  double Seconds(Clock::time_point now) const { return std::chrono::duration<double>(now - *start_).count(); }

  std::optional<Clock::time_point> start_;
  uint64_t frames_ = 0;
  uint64_t total_ = 0;
  GuestFrameStats stats_;
};

}  // namespace iron_man_2
