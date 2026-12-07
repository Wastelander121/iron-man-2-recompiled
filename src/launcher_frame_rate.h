#pragma once

namespace iron_man_2 {

// The runtime's limit on UI-only frames, set while the launcher is open and cleared before the game starts.
inline constexpr char kUiFrameRateLimitCvar[] = "ui_frame_rate_limit";
inline constexpr char kShowAfterFirstPresentCvar[] = "window_show_after_first_present";

inline constexpr int kLauncherFrameRate = 60;
inline constexpr int kLauncherIdleFrameRate = 20;
inline constexpr int kLauncherMinimizedFrameRate = 4;
inline constexpr double kLauncherIdleSeconds = 10.0;

// The launcher's frame rate: 60 Hz while in use, lower once nothing has been touched for a while and nothing is
// running. Input brings 60 Hz back at once.
class LauncherFrameRate {
 public:
  // Returns the rate to draw at from now on.
  int Update(double now, bool input, bool busy) {
    if (!started_ || input || busy) {
      started_ = true;
      last_activity_ = now;
    }
    rate_ = now - last_activity_ >= kLauncherIdleSeconds ? kLauncherIdleFrameRate : kLauncherFrameRate;
    return rate_;
  }

  int rate() const { return rate_; }
  bool idle() const { return rate_ == kLauncherIdleFrameRate; }

 private:
  bool started_ = false;
  double last_activity_ = 0.0;
  int rate_ = kLauncherFrameRate;
};

}  // namespace iron_man_2
