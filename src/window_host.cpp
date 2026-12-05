#include "window_host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>
#include <rex/ui/windowed_app_context.h>

#include "aspect_ratio.h"
#include "cursor_input.h"
#include "frame_counter.h"
#include "frame_rate.h"
#include "frame_sampler.h"
#include "hang_watchdog.h"
#include "input_activity.h"
#include "input_focus.h"
#include "retained_resources.h"
#include "settings.h"
#include "window_title.h"

// The SDK's VdSwap body, exported by rexruntime. The SDK has no header for it.
namespace rex::kernel::xboxkrnl {

void VdSwap_entry(mapped_void buffer_ptr, mapped_void fetch_ptr, mapped_void unk2, mapped_void unk3,
                  mapped_void unk4, mapped_u32 frontbuffer_ptr, mapped_u32 texture_format_ptr,
                  mapped_u32 color_space_ptr, mapped_u32 width, mapped_u32 height);

}  // namespace rex::kernel::xboxkrnl

namespace {

// Above the app's own input listener (z-order 0), so F11 never reaches the game.
constexpr size_t kWindowHostZOrder = 1000;

using Clock = iron_man_2::FrameSampler::Clock;

std::atomic<bool> g_active{false};
rex::ui::Window* g_window = nullptr;
rex::ui::WindowedAppContext* g_app_context = nullptr;
std::function<bool()> g_ui_wants_mouse;
iron_man_2::InputFocus g_input_focus;
// UI thread only.
iron_man_2::CursorHider g_cursor;
// Guarded by the input system's callback lock.
std::unordered_map<uint64_t, iron_man_2::ControllerActivityFilter> g_controller_filters;
std::optional<double> g_title_fps;
std::atomic<bool> g_wake_on_input{false};
// UI thread only.
bool g_launcher_handles_f11 = false;
std::string g_shown_title;

std::mutex g_sample_mutex;
iron_man_2::FrameSampler g_sampler;

// Composes all title parts together, so one update never drops another.
void RefreshTitle() {
  const iron_man_2::WindowTitleParts parts{
      REXCVAR_GET(iron_man_2_show_fps), g_title_fps, REXCVAR_GET(iron_man_2_show_render_resolution),
      std::atoi(rex::cvar::GetFlagByName("resolution_scale").c_str())};
  std::string title = iron_man_2::ComposeWindowTitle(parts, GetGuestFrameStats());
  if (title != g_shown_title) {
    g_shown_title = title;
    g_window->SetTitle(title);
  }
}

void ShowFps(double fps) {
  if (g_active.load(std::memory_order_relaxed)) {
    g_title_fps = fps;
    RefreshTitle();
  }
}

void CountGuestFrame(uint32_t width, uint32_t height) {
  if (!g_active.load(std::memory_order_relaxed)) {
    return;
  }
  std::lock_guard lock(g_sample_mutex);
  const auto now = Clock::now();
  if (!g_sampler.Count(now, width, height)) {
    return;
  }
  const double fps = g_sampler.Stats(now).fps;
  if (g_app_context) {
    g_app_context->CallInUIThreadDeferred([fps] { ShowFps(fps); });
  }
}

bool UiWantsMouse() { return g_ui_wants_mouse && g_ui_wants_mouse(); }

// UI thread only.
void WakeForInput() {
  if (g_window && g_wake_on_input.exchange(false, std::memory_order_relaxed)) {
    g_window->RequestPaint();
  }
}

void UpdateCursor() {
  if (!g_window || !g_active.load(std::memory_order_relaxed)) {
    return;
  }
  const bool visible = g_cursor.visible() || UiWantsMouse();
  const auto wanted = visible ? rex::ui::Window::CursorVisibility::kVisible
                              : rex::ui::Window::CursorVisibility::kHidden;
  if (g_window->GetCursorVisibility() != wanted) {
    g_window->SetCursorVisibility(wanted);
  }
}

void RestoreCursor() {
  if (g_window && g_active.load(std::memory_order_relaxed)) {
    g_window->SetCursorVisibility(rex::ui::Window::CursorVisibility::kVisible);
  }
}

void OnControllerActivity(rex::input::DeviceId device,
                          const rex::input::X_INPUT_GAMEPAD& gamepad) {
  if (!g_active.load(std::memory_order_relaxed) || !g_input_focus.accepted()) {
    return;
  }
  const uint64_t id = static_cast<uint64_t>(device);
  if (!g_controller_filters[id].Update(gamepad)) {
    return;
  }
  if (g_app_context) {
    g_app_context->CallInUIThread([] {
      if (!g_active.load(std::memory_order_relaxed)) {
        return;
      }
      WakeForInput();
      g_cursor.ControllerActivity();
      UpdateCursor();
    });
  }
}

class WindowHost final : public rex::ui::WindowListener, public rex::ui::WindowInputListener {
 public:
  void OnClosing(rex::ui::UIEvent&) override {
    rex::input::SetInputActivityCallback(nullptr);
    RestoreCursor();
    g_active.store(false, std::memory_order_relaxed);
  }

  void OnGotFocus(rex::ui::UISetupEvent&) override {
    g_input_focus.Update(true);
    g_cursor.SetFocused(true);
    UpdateCursor();
  }

  void OnLostFocus(rex::ui::UISetupEvent&) override {
    g_input_focus.Update(false);
    g_cursor.SetFocused(false);
    UpdateCursor();
  }

  // A zero-delta move is the cursor being re-shown or a window change, not the player.
  void OnMouseMove(rex::ui::MouseEvent& e) override {
    if (iron_man_2::MouseMotionIsActivity(e.dx(), e.dy())) {
      WakeForInput();
      NoteMouse(e);
    }
  }
  void OnMouseDown(rex::ui::MouseEvent& e) override {
    WakeForInput();
    NoteMouse(e);
  }
  void OnMouseWheel(rex::ui::MouseEvent& e) override {
    WakeForInput();
    NoteMouse(e);
  }

  void OnKeyDown(rex::ui::KeyEvent& e) override {
    if (e.target() != g_window || !g_window->HasFocus()) {
      return;
    }
    WakeForInput();
    if (iron_man_2::IsFrameCounterKeyRepeat(e)) {
      e.set_handled(true);
      return;
    }
    if (e.virtual_key() == rex::ui::VirtualKey::kF11 && !g_launcher_handles_f11) {
      e.set_handled(true);
      if (e.prev_state()) {
        return;
      }
      // SetFullscreen(true) is SDL's default fullscreen mode, which is borderless desktop.
      const bool fullscreen = !g_window->IsFullscreen();
      g_window->SetFullscreen(fullscreen);
      REXLOG_INFO("Window mode: {}", fullscreen ? "borderless fullscreen" : "windowed");
      UpdateCursor();
      return;
    }
    if (e.prev_state() || g_cursor.overlay_open()) {
      return;
    }
    g_cursor.KeyboardActivity();
    UpdateCursor();
  }

 private:
  static void NoteMouse(rex::ui::MouseEvent& e) {
    if (e.target() != g_window || !g_window->HasFocus()) {
      return;
    }
    if (!g_cursor.overlay_open() && !UiWantsMouse()) {
      g_cursor.MouseActivity();
    }
    UpdateCursor();
  }
};

WindowHost window_host;

// Runtime overlays are not ModalDialog, so ImGui's mouse capture is checked each frame.
class CursorSync final : public rex::ui::ImGuiDialog {
 public:
  explicit CursorSync(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO&) override { UpdateCursor(); }
};

}  // namespace

void AttachWindowHost(rex::ui::Window* window, rex::ui::WindowedAppContext& app_context,
                      std::function<bool()> ui_wants_mouse) {
  if (window == nullptr) {
    return;
  }
  g_window = window;
  g_app_context = &app_context;
  g_ui_wants_mouse = std::move(ui_wants_mouse);
  g_cursor = iron_man_2::CursorHider{};
  g_input_focus.Update(window->HasFocus());
  g_cursor.SetFocused(window->HasFocus());
  g_controller_filters.clear();
  RefreshTitle();
  g_active.store(true, std::memory_order_relaxed);
  window->AddListener(&window_host);
  window->AddInputListener(&window_host, kWindowHostZOrder);
  rex::input::SetInputActivityCallback(OnControllerActivity);
  UpdateCursor();
}

void PushCursorOverlay() {
  if (g_active.load(std::memory_order_relaxed)) {
    g_cursor.PushOverlay();
    UpdateCursor();
  }
}

void PopCursorOverlay() {
  if (g_active.load(std::memory_order_relaxed)) {
    g_cursor.PopOverlay();
    UpdateCursor();
  }
}

bool LocalInputAccepted() { return g_input_focus.accepted(); }

void SetWakeOnInput(bool wake) { g_wake_on_input.store(wake, std::memory_order_relaxed); }

void SetLauncherHandlesF11(bool launcher) { g_launcher_handles_f11 = launcher; }

iron_man_2::WindowSize CurrentDrawableSize(rex::ui::Window* window) {
  if (window == nullptr) {
    return {};
  }
#if defined(_WIN32)
  if (const HWND handle = static_cast<HWND>(window->GetNativeWindowHandle()); handle != nullptr) {
    RECT rect{};
    if (GetClientRect(handle, &rect)) {
      const int width = rect.right - rect.left;
      const int height = rect.bottom - rect.top;
      if (width > 0 && height > 0) {
        return {width, height};
      }
    }
  }
#endif
  return {int(window->GetActualPhysicalWidth()), int(window->GetActualPhysicalHeight())};
}

void CreateCursorSync(rex::ui::ImGuiDrawer* drawer) {
  new CursorSync(drawer);  // retained by the drawer for the session
}

namespace iron_man_2 {

DeferredRelease& LauncherResources() {
  static auto* resources = new DeferredRelease([](std::function<void()> release) {
    std::lock_guard lock(g_sample_mutex);
    return g_app_context != nullptr && g_app_context->CallInUIThreadDeferred(std::move(release));
  });
  return *resources;
}

}  // namespace iron_man_2

// The guest can end without the window receiving OnClosing.
void DetachWindowHost() {
  g_wake_on_input.store(false, std::memory_order_relaxed);
  g_launcher_handles_f11 = false;
  rex::input::SetInputActivityCallback(nullptr);
  RestoreCursor();
  g_active.store(false, std::memory_order_relaxed);
  g_controller_filters.clear();
  g_ui_wants_mouse = nullptr;
  {
    std::lock_guard lock(g_sample_mutex);
    g_app_context = nullptr;
    g_sampler = {};
  }
  g_window = nullptr;
}

GuestFrameStats GetGuestFrameStats() {
  std::lock_guard lock(g_sample_mutex);
  return g_sampler.Stats(Clock::now());
}

namespace {

void TrackGuestSwap(mapped_void buffer, mapped_void fetch, mapped_void writeback, mapped_void command,
                    mapped_void marker, mapped_u32 frontbuffer, mapped_u32 format, mapped_u32 colorspace,
                    mapped_u32 width, mapped_u32 height) {
  iron_man_2::PaceGuestFrame();
  rex::kernel::xboxkrnl::VdSwap_entry(buffer, fetch, writeback, command, marker, frontbuffer, format, colorspace,
                                     width, height);
  iron_man_2::NoteGuestFrame();
  if (width && height) {
    CountGuestFrame(*width, *height);
  }
}

}  // namespace

REX_HOOK(__imp__VdSwap, TrackGuestSwap)
