#pragma once

#include <cstdint>
#include <functional>

#include "aspect_ratio.h"

inline constexpr char kWindowTitle[] = "Iron Man 2 Recompiled";

// The latest one-second sample of the game's swaps; all zero until the first one is measured.
struct GuestFrameStats {
  double fps = 0;
  double frame_time_ms = 0;
  uint64_t frame_count = 0;
  uint32_t guest_width = 0;
  uint32_t guest_height = 0;
};

namespace rex::ui {
class ImGuiDrawer;
class Window;
class WindowedAppContext;
}  // namespace rex::ui

// `ui_wants_mouse` reports whether ImGui currently captures the mouse, so
// runtime menus force the cursor visible like the project's own overlays.
void AttachWindowHost(rex::ui::Window* window, rex::ui::WindowedAppContext& app_context,
                      std::function<bool()> ui_wants_mouse);
void DetachWindowHost();

// The current native client area in physical pixels: the extent the presenter draws into now, not the
// last size event cached by the window.
iron_man_2::WindowSize CurrentDrawableSize(rex::ui::Window* window);

// Called by ModalDialog while an in-game overlay is open. Refcounted, so closing
// one of two overlays keeps the cursor shown; the last close restores the device in use before.
void PushCursorOverlay();
void PopCursorOverlay();

// While set, the next mouse, keyboard or controller input repaints the window at once, so a UI drawn at a low idle
// rate answers the first input without waiting for its next frame. Cleared by that input.
void SetWakeOnInput(bool wake);

// While the launcher is open F11 is its own fullscreen, which it saves and restores; the game's F11 stands aside.
void SetLauncherHandlesF11(bool launcher);

// Whether this window has keyboard focus, so a background instance never reads local input.
bool LocalInputAccepted();

// Keeps the cursor in step with ImGui overlays that do not use ModalDialog.
void CreateCursorSync(rex::ui::ImGuiDrawer* drawer);
GuestFrameStats GetGuestFrameStats();
