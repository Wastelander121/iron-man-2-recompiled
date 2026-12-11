#include "window_host.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <imgui.h>

#include <rex/gpu/graphics_system.h>
#include <rex/hid/input_system.h>
#include <rex/input_keys.h>
#include <rex/kernel/export.h>
#include <rex/kernel/xboxkrnl.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/ui_system.h>

#include "app_settings.h"
#include "cursor_input.h"
#include "frame_pacing_stats.h"
#include "frame_rate.h"
#include "frame_sampler.h"
#include "hang_watchdog.h"
#include "input_focus.h"
#include "launcher.h"
#include "setting_access.h"
#include "window_title.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

using Clock = iron_man_2::FrameSampler::Clock;

iron_man_2::InputFocus g_input_focus;
std::mutex g_sample_mutex;
iron_man_2::FrameSampler g_sampler;
std::atomic<bool> g_minimized{false};
std::atomic<bool> g_launcher_handles_f11{false};

#if defined(_WIN32)
HWND NativeHandle(rex::ui::IUISystem& ui) {
  const auto native = ui.GetNativeWindow();
  return native && native->type == rex::NativeWindow::Type::kWin32 ? static_cast<HWND>(native->window) : nullptr;
}

// SDL's borderless fullscreen is a popup without a caption; a windowed window always has one.
bool IsDecorated(HWND hwnd) { return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION; }
#endif

bool IsGameplayKey(const rex::InputEvent& e) {
  switch (e.key) {
    case rex::VirtualKey::kNone:
    case rex::VirtualKey::kPacket:
    case rex::VirtualKey::kProcessKey:
    case rex::VirtualKey::kEscape:
    case rex::VirtualKey::kF2:
    case rex::VirtualKey::kF3:
    case rex::VirtualKey::kF4:
    case rex::VirtualKey::kF7:
    case rex::VirtualKey::kF10:
    case rex::VirtualKey::kF11:
    case rex::VirtualKey::kF12:
    case rex::VirtualKey::kOem3:
      return false;
    default:
      return true;
  }
}

class WindowHost final : public rex::ui::IUIEventListener {
 public:
  void Attach(rex::ui::IUISystem& ui, rex::hid::IInputSystem& input, std::function<void()> toggle_window_mode) {
    ui_ = &ui;
    input_ = &input;
    toggle_window_mode_ = std::move(toggle_window_mode);
    cursor_ = iron_man_2::CursorHider{};
    g_input_focus.Update(ui.IsFocused());
    cursor_.SetFocused(ui.IsFocused());
    {
      std::lock_guard lock(filters_mutex_);
      filters_.clear();
    }
    g_minimized.store(false, std::memory_order_relaxed);
    active_.store(true, std::memory_order_relaxed);
    RefreshTitle();
    listener_guard_ = ui.AddEventListener(*this);
    rex::hid::SetInputActivityCallback(
        [this](rex::hid::PadDeviceID device, bool synthetic, const rex::hid::PadState& state) {
          HandleControllerActivity(device, synthetic, state);
        });
    UpdateInputBlock();
    UpdateCursor();
  }

  void Detach() {
    if (!ui_) {
      return;
    }
    rex::hid::SetInputActivityCallback(nullptr);
    active_.store(false, std::memory_order_relaxed);
    RestoreCursor();
    ReleaseInputBlock();
    {
      std::lock_guard lock(filters_mutex_);
      filters_.clear();
    }
    listener_guard_ = {};
    ui_ = nullptr;
    input_ = nullptr;
    toggle_window_mode_ = nullptr;
  }

  void PushOverlay() {
    if (active_.load(std::memory_order_relaxed)) {
      cursor_.PushOverlay();
      UpdateCursor();
    }
  }

  void PopOverlay() {
    if (active_.load(std::memory_order_relaxed)) {
      cursor_.PopOverlay();
      UpdateCursor();
    }
  }

  void SetLauncherOpen(bool open) {
    launcher_open_ = open;
    UpdateInputBlock();
  }

  void OnUIEvent(const rex::ui::UIEvent& event) override {
    using Type = rex::ui::UIEvent::Type;
    switch (event.GetType()) {
      case Type::kClosing:
        rex::hid::SetInputActivityCallback(nullptr);
        active_.store(false, std::memory_order_relaxed);
        RestoreCursor();
        break;
      case Type::kResize:
        iron_man_2::NotifyLauncherWindowResized();
        break;
      case Type::kFocus:
        OnFocus(ui_ && ui_->IsFocused());
        break;
      case Type::kMinimized:
        g_minimized.store(true, std::memory_order_relaxed);
        iron_man_2::NotifyLauncherWindowMinimized(true);
        break;
      case Type::kRestored:
        g_minimized.store(false, std::memory_order_relaxed);
        iron_man_2::NotifyLauncherWindowMinimized(false);
        break;
      case Type::kFileDrop:
        if (const auto* drop = event.As<rex::ui::FileDropEvent>()) {
          iron_man_2::LauncherFileDropped(drop->GetFilename());
        }
        break;
      default:
        break;
    }
  }

  void OnInputEvent(rex::InputEvent& e) override {
    using Type = rex::InputEvent::Type;
    switch (e.type) {
      case Type::kKeyDown:
        if (launcher_open_) {
          iron_man_2::NotifyLauncherInputActivity();
        }
        OnKeyDown(e);
        break;
      case Type::kKeyUp:
        if (e.key == rex::VirtualKey::kF11 && !g_launcher_handles_f11.load(std::memory_order_relaxed)) {
          e.handled = true;
        }
        break;
      case Type::kMotion: {
        const float dx = e.dx != 0.0f ? e.dx : (has_position_ ? e.x - last_x_ : 0.0f);
        const float dy = e.dy != 0.0f ? e.dy : (has_position_ ? e.y - last_y_ : 0.0f);
        last_x_ = e.x;
        last_y_ = e.y;
        has_position_ = true;
        if (iron_man_2::MouseMotionIsActivity(dx, dy)) {
          if (launcher_open_) {
            iron_man_2::NotifyLauncherInputActivity();
          }
          NoteMouse();
        }
        break;
      }
      case Type::kButtonDown:
      case Type::kWheel:
        if (launcher_open_) {
          iron_man_2::NotifyLauncherInputActivity();
        }
        NoteMouse();
        break;
      default:
        break;
    }
  }

  void HandleControllerActivity(rex::hid::PadDeviceID device, bool synthetic, const rex::hid::PadState& state) {
    if (!active_.load(std::memory_order_relaxed) || synthetic || !g_input_focus.accepted()) {
      return;
    }
    bool started = false;
    {
      std::lock_guard lock(filters_mutex_);
      started = filters_[device.value].Update(state);
    }
    if (!started) {
      return;
    }
    rex::ui::IUISystem* ui = ui_;
    if (!ui) {
      return;
    }
    ui->PostTask([this] {
      if (!active_.load(std::memory_order_relaxed)) {
        return;
      }
      if (launcher_open_) {
        iron_man_2::NotifyLauncherInputActivity();
      }
      cursor_.ControllerActivity();
      UpdateCursor();
    });
  }

  void UpdateCursor() {
    if (!ui_ || !input_ || !active_.load(std::memory_order_relaxed)) {
      return;
    }
    const bool ui_wants_mouse = ui_->GetImGuiIO().WantCaptureMouse;
    const bool visible = cursor_.visible() || ui_wants_mouse;
    const rex::PointerMode wanted = visible ? rex::PointerMode::kFree : rex::PointerMode::kHidden;
    if (wanted != applied_mode_) {
      applied_mode_ = wanted;
      input_->SetPointerMode(wanted);
    }
  }

  void RefreshTitle() {
    if (!ui_ || !active_.load(std::memory_order_relaxed)) {
      return;
    }
    const iron_man_2::WindowTitleParts parts{
        iron_man_2::Settings().show_fps.Get(), measured_fps_, iron_man_2::Settings().show_render_resolution.Get(),
        int(iron_man_2::Settings().resolution_scale.Get())};
    const std::string title = iron_man_2::ComposeWindowTitle(parts);
    if (title != shown_title_) {
      shown_title_ = title;
      (void)ui_->GetSettings().title.Set(title);
    }
  }

  void ShowFps(double fps) {
    measured_fps_ = fps;
    RefreshTitle();
  }

  void PostFps(double fps) {
    rex::ui::IUISystem* ui = ui_;
    if (ui && active_.load(std::memory_order_relaxed)) {
      ui->PostTask([this, fps] { ShowFps(fps); });
    }
  }

  bool Minimized() const { return g_minimized.load(std::memory_order_relaxed); }

 private:
  void OnKeyDown(rex::InputEvent& e) {
    if (e.key == rex::VirtualKey::kF11 && !g_launcher_handles_f11.load(std::memory_order_relaxed)) {
      e.handled = true;
      if (e.repeat) {
        return;
      }
      ToggleFullscreen();
      return;
    }
    if (!IsGameplayKey(e) || e.repeat || cursor_.overlay_open()) {
      return;
    }
    cursor_.KeyboardActivity();
    UpdateCursor();
  }

  void OnFocus(bool focused) {
    g_input_focus.Update(focused);
    cursor_.SetFocused(focused);
    UpdateInputBlock();
    UpdateCursor();
  }

  void NoteMouse() {
    if (!ui_ || !ui_->IsFocused()) {
      return;
    }
    if (!cursor_.overlay_open() && !ui_->GetImGuiIO().WantCaptureMouse) {
      cursor_.MouseActivity();
    }
    UpdateCursor();
  }

  void UpdateInputBlock() {
    if (!input_) {
      return;
    }
    const bool want = !g_input_focus.accepted() || launcher_open_;
    if (want && !block_held_) {
      input_->AcquireUIBlock();
      block_held_ = true;
    } else if (!want && block_held_) {
      ReleaseInputBlock();
    }
  }

  void ReleaseInputBlock() {
    if (block_held_ && input_) {
      input_->ReleaseUIBlock();
    }
    block_held_ = false;
  }

  void ToggleFullscreen() {
    const bool fullscreen = !WindowIsFullscreen(*ui_);
    if (toggle_window_mode_) {
      toggle_window_mode_();
    } else {
      SetWindowFullscreen(fullscreen);
    }
    UpdateCursor();
    REXLOG_INFO("Window mode: {}", fullscreen ? "borderless fullscreen" : "windowed");
  }

  void RestoreCursor() {
    if (input_) {
      applied_mode_ = rex::PointerMode::kFree;
      input_->SetPointerMode(rex::PointerMode::kFree);
    }
  }

  rex::ui::IUISystem* ui_ = nullptr;
  rex::hid::IInputSystem* input_ = nullptr;
  rex::ScopeGuard listener_guard_;
  std::function<void()> toggle_window_mode_;
  iron_man_2::CursorHider cursor_;
  rex::PointerMode applied_mode_ = rex::PointerMode::kFree;
  float last_x_ = 0.0f;
  float last_y_ = 0.0f;
  bool has_position_ = false;
  bool launcher_open_ = false;
  bool block_held_ = false;
  std::optional<double> measured_fps_;
  std::string shown_title_;
  std::atomic<bool> active_{false};
  std::mutex filters_mutex_;
  std::unordered_map<uint64_t, iron_man_2::ControllerActivityFilter> filters_;
};

WindowHost window_host;

// Runtime overlays are not ModalDialog, so ImGui's mouse capture is checked each frame.
class CursorSync final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO&) override {
    window_host.UpdateCursor();
    return true;
  }
};

CursorSync cursor_sync;
rex::ScopeGuard cursor_sync_guard;

void CountGuestFrame() {
  const auto now = Clock::now();
  double fps = 0;
  {
    std::lock_guard lock(g_sample_mutex);
    if (!g_sampler.Count(now)) {
      return;
    }
    fps = g_sampler.Stats(now).fps;
  }
  window_host.PostFps(fps);
}

}  // namespace

void AttachWindowHost(rex::ui::IUISystem& ui, rex::hid::IInputSystem& input,
                      std::function<void()> toggle_window_mode) {
  window_host.Attach(ui, input, std::move(toggle_window_mode));
  cursor_sync_guard = ui.AddDialog(cursor_sync);
}

void DetachWindowHost() {
  cursor_sync_guard = {};
  g_launcher_handles_f11.store(false, std::memory_order_relaxed);
  window_host.Detach();
  std::lock_guard lock(g_sample_mutex);
  g_sampler = {};
}

iron_man_2::WindowSize CurrentDrawableSize(rex::ui::IUISystem& ui) {
#if defined(_WIN32)
  if (const HWND handle = NativeHandle(ui); handle != nullptr) {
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
  const ImGuiIO& io = ui.GetImGuiIO();
  return {int(io.DisplaySize.x * io.DisplayFramebufferScale.x), int(io.DisplaySize.y * io.DisplayFramebufferScale.y)};
}

void PushCursorOverlay() { window_host.PushOverlay(); }

void PopCursorOverlay() { window_host.PopOverlay(); }

void SetLauncherHandlesF11(bool launcher) { g_launcher_handles_f11.store(launcher, std::memory_order_relaxed); }

void SetGameInputGate(bool launcher_open) { window_host.SetLauncherOpen(launcher_open); }

bool LocalInputAccepted() { return g_input_focus.accepted(); }

bool WindowMinimized() { return window_host.Minimized(); }

void GateUnfocusedMouse(ImGuiIO& io) {
  if (g_input_focus.accepted()) {
    return;
  }
  std::memset(io.MouseDown, 0, sizeof(io.MouseDown));
  io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
  io.MouseWheel = 0.0f;
  io.MouseWheelH = 0.0f;
}

float WindowContentScale(rex::ui::IUISystem& ui) {
#if defined(_WIN32)
  if (const HWND handle = NativeHandle(ui); handle != nullptr) {
    if (const UINT dpi = GetDpiForWindow(handle); dpi > 0) {
      return float(dpi) / 96.0f;
    }
  }
#endif
  const float scale = ui.GetImGuiIO().DisplayFramebufferScale.x;
  return scale > 0.0f ? scale : 1.0f;
}

void* WindowNativeHandle(rex::ui::IUISystem& ui) {
  const auto native = ui.GetNativeWindow();
  return native ? native->window : nullptr;
}

bool WindowIsFullscreen(rex::ui::IUISystem& ui) {
#if defined(_WIN32)
  if (const HWND handle = NativeHandle(ui); handle != nullptr) {
    return !IsDecorated(handle);
  }
#endif
  return ui.GetSettings().fullscreen.Get();
}

void SetWindowFullscreen(bool fullscreen) {
  iron_man_2::SetSettingText("ui.fullscreen", fullscreen ? "true" : "false");
}

GuestFrameStats GetGuestFrameStats() {
  std::lock_guard lock(g_sample_mutex);
  return g_sampler.Stats(Clock::now());
}

namespace {

std::atomic<rex::gpu::IGraphicsSystem*> g_telemetry_graphics{nullptr};

#ifdef IM2_DEV_QOL_DIAGNOSTICS
// DEBUG_SAULO: temporary frame-rate telemetry. Updates are the game's frame-timer calls (the clock the whole game
// steps by), swaps the game's presents, presented frames the new title frames the present thread showed; one line per
// window, never per frame.
constexpr double kFrameTelemetrySeconds = 10.0;

std::mutex g_telemetry_mutex;
iron_man_2::FramePacingStats g_pacing;
std::optional<Clock::time_point> g_last_update;
std::atomic<uint64_t> g_swaps{0};
uint64_t g_swaps_start = 0;
uint64_t g_presented_start = 0;

float GuestFloat(const uint8_t* base, uint32_t address) {
  return rex::memory::load_and_swap<float>(base + address);
}

uint64_t PresentedFrames() {
  rex::gpu::IGraphicsSystem* graphics = g_telemetry_graphics.load(std::memory_order_acquire);
  return graphics ? graphics->GetFrameStats().frame_count : 0;
}

void CountSwapTelemetry() {
  g_swaps.fetch_add(1, std::memory_order_relaxed);
}

void RecordFrameTelemetry(const uint8_t* base) {
  const auto now = Clock::now();
  const int fps = iron_man_2::ConfiguredFrameRate();
  const float measured = GuestFloat(base, iron_man_2::kGuestMeasuredFps);
  const double clock_step = measured > 0.0f ? 1.0 / measured : 0.0;
  const double time_scale = GuestFloat(base, iron_man_2::kGuestTimeScale);
  std::lock_guard lock(g_telemetry_mutex);
  if (!g_last_update) {
    g_last_update = now;
    g_presented_start = PresentedFrames();
    g_swaps_start = g_swaps.load(std::memory_order_relaxed);
    return;
  }
  const double interval = std::chrono::duration<double>(now - *g_last_update).count();
  g_last_update = now;
  g_pacing.Add(interval, clock_step, time_scale, fps > 0 ? 1.0 / fps : 0.0);
  if (g_pacing.real_seconds() < kFrameTelemetrySeconds) {
    return;
  }
  const uint64_t presented = PresentedFrames();
  const uint64_t swaps = g_swaps.load(std::memory_order_relaxed);
  const iron_man_2::FramePacingSummary window = g_pacing.Take(swaps - g_swaps_start);
  g_swaps_start = swaps;
  const double presented_fps =
      presented >= g_presented_start ? double(presented - g_presented_start) / window.real_seconds : 0.0;
  g_presented_start = presented;
  REXLOG_INFO(
      "[DEBUG_SAULO][FrameRate] configured {} ({}) | real {:.2f} s, guest {:.2f} s | updates {:.1f} Hz, swaps {:.1f} Hz "
      "({:.2f} per update), presented {:.1f} FPS | game speed {:.3f} = clock {:.3f} x time scale avg {:.3f} (min "
      "{:.3f}, last {:.3f}) | raw delta avg {:.2f} ms min {:.2f} max {:.2f} jitter {:.2f}, applied step avg {:.2f} ms, "
      "last {:.2f} ms | p95 {:.2f} p99 {:.2f} p99.9 {:.2f} ms, 1% low {:.1f} FPS, 0.1% low {:.1f} FPS | late {} of {}",
      iron_man_2::FrameRateLabel(fps), iron_man_2::FramePacingMode(fps), window.real_seconds, window.game_seconds,
      window.update_hz(), window.swap_hz(), window.swaps_per_update(), presented_fps, window.game_speed(),
      window.clock_speed(), window.average_time_scale(), window.min_time_scale, time_scale, window.average_ms(),
      window.min_ms, window.max_ms, window.jitter_ms, window.applied_ms(), clock_step * time_scale * 1000.0,
      window.p95_ms, window.p99_ms, window.p999_ms, window.low_1_fps(), window.low_01_fps(), window.late,
      window.frames);
}
#endif

}  // namespace

void SetFrameTelemetryGraphics(rex::gpu::IGraphicsSystem* graphics) {
  g_telemetry_graphics.store(graphics, std::memory_order_release);
}

// Named like the SDK's export, so REX_EXTERN would call this hook again: the original comes from the export table.
REX_HOOK_RAW(__imp__VdSwap) {
  static PPCFunc* const original = [] {
    for (const rex::kernel::ExportEntry& entry : rex::kernel::GetExports(rex::kernel::ExportModule::kXboxkrnl)) {
      if (entry.name == "VdSwap") {
        return entry.fn == &__imp__VdSwap ? static_cast<PPCFunc*>(nullptr) : entry.fn;
      }
    }
    return static_cast<PPCFunc*>(nullptr);
  }();
  iron_man_2::PaceGuestFrame();
  if (original) {
    original(ctx, base);
  }
  iron_man_2::NoteGuestFrame();
  CountGuestFrame();
#ifdef IM2_DEV_QOL_DIAGNOSTICS
  CountSwapTelemetry();
#endif
}

#ifdef IM2_DEV_QOL_DIAGNOSTICS
REX_EXTERN(__imp__sub_823B5318);

REX_HOOK_RAW(sub_823B5318) {
  __imp__sub_823B5318(ctx, base);
  RecordFrameTelemetry(base);
}
#endif
