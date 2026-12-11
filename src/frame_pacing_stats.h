#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace iron_man_2 {

// DEBUG_SAULO: temporary frame-rate telemetry. Real intervals between the game's timer updates against the game's own
// clock (1 / measured FPS per update) and its script time scale, so a window tells a slow clock from scripted slow
// motion. Swaps are counted apart: the game may swap more or less often than it updates.
struct FramePacingSummary {
  uint64_t frames = 0;
  uint64_t swaps = 0;
  double real_seconds = 0.0;
  double game_seconds = 0.0;
  double clock_seconds = 0.0;
  double min_time_scale = 0.0;
  double min_ms = 0.0;
  double max_ms = 0.0;
  double jitter_ms = 0.0;
  // Nearest-rank percentiles of the frame times; 0 without frames.
  double p95_ms = 0.0;
  double p99_ms = 0.0;
  double p999_ms = 0.0;
  uint64_t late = 0;

  double update_hz() const { return real_seconds > 0.0 ? double(frames) / real_seconds : 0.0; }
  double swap_hz() const { return real_seconds > 0.0 ? double(swaps) / real_seconds : 0.0; }
  double swaps_per_update() const { return frames ? double(swaps) / double(frames) : 0.0; }
  double applied_ms() const { return frames ? game_seconds * 1000.0 / double(frames) : 0.0; }
  double average_ms() const { return frames ? real_seconds * 1000.0 / double(frames) : 0.0; }
  double game_speed() const { return real_seconds > 0.0 ? game_seconds / real_seconds : 0.0; }
  // 1.0 when the game's clock keeps up with real time, whatever the time scale.
  double clock_speed() const { return real_seconds > 0.0 ? clock_seconds / real_seconds : 0.0; }
  double average_time_scale() const { return clock_seconds > 0.0 ? game_seconds / clock_seconds : 0.0; }
  // The frame rate the slowest 1% and 0.1% of the frames stay under.
  double low_1_fps() const { return p99_ms > 0.0 ? 1000.0 / p99_ms : 0.0; }
  double low_01_fps() const { return p999_ms > 0.0 ? 1000.0 / p999_ms : 0.0; }
};

class FramePacingStats {
 public:
  // A frame later than this share of the target period counts as late (a dropped slot).
  static constexpr double kLateFactor = 1.5;
  // Frame times kept per window for the percentiles: 240 FPS for 68 s. Later frames count everywhere else.
  static constexpr size_t kMaxSamples = 16384;

  // interval: real seconds since the previous swap. clock_step: the game's step before its time scale (1 / measured
  // FPS). time_scale: the script time scale of the frame. target: the configured period.
  void Add(double interval, double clock_step, double time_scale, double target) {
    if (!(interval > 0.0) || !std::isfinite(interval)) {
      return;
    }
    const double ms = interval * 1000.0;
    const double step = std::isfinite(clock_step) && clock_step > 0.0 ? clock_step : 0.0;
    const double scale = std::isfinite(time_scale) && time_scale > 0.0 ? time_scale : 0.0;
    if (frames_ == 0) {
      min_ms_ = max_ms_ = ms;
      min_scale_ = scale;
    }
    ++frames_;
    real_ += interval;
    clock_ += step;
    game_ += step * scale;
    min_scale_ = std::min(min_scale_, scale);
    const double delta = ms - mean_ms_;
    mean_ms_ += delta / double(frames_);
    m2_ms_ += delta * (ms - mean_ms_);
    min_ms_ = std::min(min_ms_, ms);
    max_ms_ = std::max(max_ms_, ms);
    if (samples_.size() < kMaxSamples) {
      if (samples_.capacity() < kMaxSamples) {
        samples_.reserve(kMaxSamples);
      }
      samples_.push_back(float(ms));
    }
    if (target > 0.0 && interval > target * kLateFactor) {
      ++late_;
    }
  }

  double real_seconds() const { return real_; }

  // The window so far, with the swaps the caller counted meanwhile; starts a new one.
  FramePacingSummary Take(uint64_t swaps = 0) {
    FramePacingSummary summary;
    summary.frames = frames_;
    summary.swaps = swaps;
    summary.real_seconds = real_;
    summary.game_seconds = game_;
    summary.clock_seconds = clock_;
    summary.min_time_scale = min_scale_;
    summary.min_ms = min_ms_;
    summary.max_ms = max_ms_;
    summary.late = late_;
    if (frames_ > 1) {
      summary.jitter_ms = std::sqrt(std::max(0.0, m2_ms_ / double(frames_)));
    }
    if (!samples_.empty()) {
      std::sort(samples_.begin(), samples_.end());
      summary.p95_ms = Percentile(0.95);
      summary.p99_ms = Percentile(0.99);
      summary.p999_ms = Percentile(0.999);
    }
    std::vector<float> samples = std::move(samples_);
    samples.clear();
    *this = {};
    samples_ = std::move(samples);
    return summary;
  }

 private:
  uint64_t frames_ = 0;
  double real_ = 0.0;
  double game_ = 0.0;
  double clock_ = 0.0;
  double min_scale_ = 0.0;
  double mean_ms_ = 0.0;
  double m2_ms_ = 0.0;
  double min_ms_ = 0.0;
  double max_ms_ = 0.0;
  uint64_t late_ = 0;
  std::vector<float> samples_;

  // samples_ sorted ascending.
  double Percentile(double fraction) const {
    const size_t rank = size_t(std::ceil(fraction * double(samples_.size())));
    return samples_[std::clamp<size_t>(rank, 1, samples_.size()) - 1];
  }
};

}  // namespace iron_man_2
