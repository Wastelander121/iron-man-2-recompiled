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
};

struct ImGuiIO;

namespace rex::hid {
class IInputSystem;
}  // namespace rex::hid

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace rex::gpu {
class IGraphicsSystem;
}  // namespace rex::gpu

// Window and cursor glue over IUISystem and IInputSystem. The cursor follows the last gameplay input device: mouse
// shows it, keyboard or controller hides it. Overlays and a lost focus force it visible.

// Registers the window listener, the cursor sync dialog and the controller activity callback. Call once the UI system
// has its window. `toggle_window_mode` runs on F11 outside the launcher; empty flips ui.fullscreen.
void AttachWindowHost(rex::ui::IUISystem& ui, rex::hid::IInputSystem& input, std::function<void()> toggle_window_mode);

// Must run before the UI system is released.
void DetachWindowHost();

// The current native client area in physical pixels: the extent the presenter draws into now.
iron_man_2::WindowSize CurrentDrawableSize(rex::ui::IUISystem& ui);

// Called by ModalDialog while an in-game overlay is open. Refcounted, so closing one of two overlays keeps the cursor
// shown; the last close restores the device in use before.
void PushCursorOverlay();
void PopCursorOverlay();

// While the launcher is open F11 is its own fullscreen, which it saves and restores; the game's F11 stands aside.
void SetLauncherHandlesF11(bool launcher);

// Blocks the pads from the title while the window has no focus or `launcher_open` is true.
void SetGameInputGate(bool launcher_open);

// Whether this window has keyboard focus, so a background instance never reads local input.
bool LocalInputAccepted();

// Whether the window is minimized, from the last UI event. Any thread.
bool WindowMinimized();

// Call at the top of a dialog's Draw: an unfocused window does not feed the mouse to ImGui.
void GateUnfocusedMouse(ImGuiIO& io);

// The ratio of window pixels to ImGui units, 1 when the window is not open.
float WindowContentScale(rex::ui::IUISystem& ui);

// The native window handle (HWND on Windows), null when the window is not open or the platform has none.
void* WindowNativeHandle(rex::ui::IUISystem& ui);

// The real window state, not the requested setting.
bool WindowIsFullscreen(rex::ui::IUISystem& ui);

// Writes ui.fullscreen at the runtime layer; the UI system applies it on its next frame.
void SetWindowFullscreen(bool fullscreen);

GuestFrameStats GetGuestFrameStats();

// The source of the presented-frame count in development builds' frame telemetry; null detaches it.
void SetFrameTelemetryGraphics(rex::gpu::IGraphicsSystem* graphics);
