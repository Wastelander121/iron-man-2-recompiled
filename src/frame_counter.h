#pragma once

#include <charconv>
#include <string>

#include <rex/cvar.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/ui_event.h>

#include "window_host.h"

namespace rex::ui {
class ImGuiDrawer;
}  // namespace rex::ui

namespace iron_man_2 {

// ReXGlue's own F3 debug, F4 settings and Backtick console overlay binds, removed in the launcher and in game.
inline constexpr const char* kRemovedSdkBinds[] = {"bind_debug_overlay", "bind_settings", "bind_console"};

inline constexpr const char* kFrameCounterBind = "bind_iron_man_2_frame_counter";

// The SDK runs a key bind on every auto-repeat, so a held key has to be consumed before it gets there.
inline bool IsFrameCounterKeyRepeat(const rex::ui::KeyEvent& e) {
  return e.prev_state() && e.virtual_key() == rex::ui::ParseVirtualKey(rex::cvar::GetFlagByName(kFrameCounterBind));
}

void RegisterFrameCounterBind();

// Adds the in-game counter and its F2 toggle.
void CreateFrameCounter(rex::ui::ImGuiDrawer* drawer);

// One corner readout in the frame counter's style, at `slot` (see corner_overlay.h).
void DrawCornerText(const std::string& text, int slot);

// "60 FPS  16.7 ms": the rate as a whole number and the average frame time to a tenth of a millisecond.
inline std::string FrameCounterText(const GuestFrameStats& stats) {
  char fps[32];
  char frame_time[32];
  const auto fps_end = std::to_chars(fps, fps + sizeof(fps), stats.fps, std::chars_format::fixed, 0).ptr;
  const auto frame_time_end =
      std::to_chars(frame_time, frame_time + sizeof(frame_time), stats.frame_time_ms, std::chars_format::fixed, 1).ptr;
  return std::string(fps, fps_end) + " FPS  " + std::string(frame_time, frame_time_end) + " ms";
}

// The counter is drawn when it is on and the game has a measured rate.
inline bool FrameCounterVisible(bool enabled, const GuestFrameStats& stats) {
  return enabled && stats.frame_count > 0;
}

}  // namespace iron_man_2
