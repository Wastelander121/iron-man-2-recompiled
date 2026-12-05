#pragma once

#include <cstdint>
#include <cstdlib>
#include <optional>

#include <rex/input/state_merge.h>

namespace iron_man_2 {

enum class CursorInputDevice { kMouse, kKeyboard, kController };

// The last meaningful gameplay input device decides the cursor. Overlays and a
// lost focus force it visible; nested overlays are refcounted and closing the
// last one restores the device that was active before the first opened.
class CursorHider {
 public:
  bool visible() const { return visible_; }
  bool overlay_open() const { return overlay_count_ > 0; }
  int overlay_depth() const { return overlay_count_; }
  CursorInputDevice last_device() const { return last_device_; }

  std::optional<bool> MouseActivity() { return Note(CursorInputDevice::kMouse); }
  std::optional<bool> KeyboardActivity() { return Note(CursorInputDevice::kKeyboard); }
  std::optional<bool> ControllerActivity() { return Note(CursorInputDevice::kController); }

  std::optional<bool> PushOverlay() {
    if (overlay_count_ == 0) {
      device_before_overlay_ = last_device_;
    }
    ++overlay_count_;
    return Recalculate();
  }

  std::optional<bool> PopOverlay() {
    if (overlay_count_ == 0) {
      return std::nullopt;
    }
    if (--overlay_count_ == 0) {
      last_device_ = device_before_overlay_;
    }
    return Recalculate();
  }

  std::optional<bool> SetOverlayOpen(bool open) {
    if (open) {
      if (overlay_count_ == 0) {
        device_before_overlay_ = last_device_;
        overlay_count_ = 1;
      }
    } else if (overlay_count_ > 0) {
      overlay_count_ = 0;
      last_device_ = device_before_overlay_;
    }
    return Recalculate();
  }

  std::optional<bool> SetFocused(bool focused) {
    focused_ = focused;
    return Recalculate();
  }

 private:
  std::optional<bool> Note(CursorInputDevice device) {
    if (focused_) {
      last_device_ = device;
    }
    return Recalculate();
  }

  std::optional<bool> Recalculate() {
    const bool visible = overlay_count_ > 0 || !focused_ || last_device_ == CursorInputDevice::kMouse;
    if (visible == visible_) {
      return std::nullopt;
    }
    visible_ = visible;
    return visible;
  }

  CursorInputDevice last_device_ = CursorInputDevice::kMouse;
  CursorInputDevice device_before_overlay_ = CursorInputDevice::kMouse;
  int overlay_count_ = 0;
  bool focused_ = true;
  bool visible_ = true;
};

inline bool MouseMotionIsActivity(float dx, float dy) { return dx != 0.0f || dy != 0.0f; }

// Release thresholds below the press thresholds, so drift hovering at the
// deadzone edge cannot keep re-reporting controller activity.
inline constexpr int32_t kThumbReleaseDeadzone = rex::input::kThumbDeadzone - 1024;
inline constexpr uint8_t kTriggerReleaseThreshold = rex::input::kTriggerThreshold - 10;

// Reports only the start of meaningful controller input, not a held button,
// stick, or trigger, so mouse movement is not overridden by input already down.
class ControllerActivityFilter {
 public:
  bool Update(const rex::input::X_INPUT_GAMEPAD& gamepad);

 private:
  uint16_t buttons_ = 0;
  bool left_trigger_ = false;
  bool right_trigger_ = false;
  bool thumb_lx_ = false;
  bool thumb_ly_ = false;
  bool thumb_rx_ = false;
  bool thumb_ry_ = false;
};

inline bool ControllerActivityFilter::Update(const rex::input::X_INPUT_GAMEPAD& gamepad) {
  const uint16_t buttons = static_cast<uint16_t>(gamepad.buttons);
  bool started = (buttons & ~buttons_) != 0;
  buttons_ = buttons;

  const auto trigger_started = [&started](uint8_t value, bool& was_active) {
    const bool active =
        was_active ? value >= kTriggerReleaseThreshold : value >= rex::input::kTriggerThreshold;
    started = started || (active && !was_active);
    was_active = active;
  };
  const auto thumb_started = [&started](rex::be<int16_t> value, bool& was_active) {
    const int magnitude = std::abs(static_cast<int>(value.get()));
    const bool active =
        was_active ? magnitude >= kThumbReleaseDeadzone : magnitude >= rex::input::kThumbDeadzone;
    started = started || (active && !was_active);
    was_active = active;
  };

  trigger_started(gamepad.left_trigger, left_trigger_);
  trigger_started(gamepad.right_trigger, right_trigger_);
  thumb_started(gamepad.thumb_lx, thumb_lx_);
  thumb_started(gamepad.thumb_ly, thumb_ly_);
  thumb_started(gamepad.thumb_rx, thumb_rx_);
  thumb_started(gamepad.thumb_ry, thumb_ry_);
  return started;
}

}  // namespace iron_man_2
