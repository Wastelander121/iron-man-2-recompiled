// Launcher robustness: UI frame pacing and its diagnostics, the first-frame window show, graphics failure reporting
// and recovery, asynchronous graphics card detection, display changes, window placement, DPI, F11, texture lifetime
// and the launcher-to-game lifecycle. Headless: the production helpers run on synthetic clocks, injected failures
// and blocked workers; no window, renderer, controller or process opens.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <rex/ui/ui_frame_pacing.h>

#include "display_changes.h"
#include "dpi.h"
#include "graphics_adapters.h"
#include "graphics_detection.h"
#include "graphics_failure.h"
#include "launcher_frame_rate.h"
#include "lifecycle.h"
#include "play_gate.h"
#include "retained_resources.h"
#include "session_lifecycle.h"
#if defined(IM2_ROBUSTNESS_LAUNCHER)
#include "settings.h"
#endif
#include "test_isolation.h"
#include "window_placement.h"
#include "window_settings.h"

namespace fs = std::filesystem;
using namespace iron_man_2;
using rex::ui::DeferredWindowShow;
using rex::ui::kUINsPerMs;
using rex::ui::kUINsPerSecond;
using rex::ui::UIFramePacer;
using rex::ui::UIFrameTimes;
using rex::ui::UILoopMonitor;

namespace {

int g_checks = 0;
int g_failures = 0;

void Expect(bool ok, const char* what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, what);
  }
}

#define EXPECT(condition) Expect(static_cast<bool>(condition), #condition, __LINE__)

bool Has(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

std::string Source(const char* relative) { return test_isolation::ReadText(fs::path(IM2_REPO_ROOT) / relative); }

std::string SdkSource(const char* relative) { return test_isolation::ReadText(fs::path(IM2_SDK_SOURCE_DIR) / relative); }

// The text between `from` and the next `to` after it.
std::string_view Between(std::string_view text, std::string_view from, std::string_view to) {
  const size_t start = text.find(from);
  if (start == std::string_view::npos) {
    return {};
  }
  const size_t end = text.find(to, start + from.size());
  return text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
}

constexpr int64_t kFrame60 = kUINsPerSecond / 60;

// The presenter's paint: due at the pacer's deadline, drawn at the next vertical blank of a `refresh_hz` display, and
// back from the present `present_ns` later. Returns the frames drawn in `seconds`.
struct PaintRun {
  int frames = 0;
  int64_t min_gap = INT64_MAX;
};

PaintRun RunPaced(double refresh_hz, double seconds, int64_t present_ns = 0) {
  UIFramePacer pacer;
  const bool paced = rex::ui::UIFrameLimitNeedsPacing(kLauncherFrameRate, refresh_hz);
  pacer.SetInterval(paced ? rex::ui::UIFrameIntervalNs(kLauncherFrameRate) : 0);
  const double vblank = double(kUINsPerSecond) / refresh_hz;
  const auto next_vblank = [vblank](int64_t t) { return int64_t(std::ceil(double(t) / vblank) * vblank); };
  PaintRun run;
  int64_t due = 0;
  int64_t last = -1;
  int64_t presented = 0;
  const int64_t end = int64_t(seconds * double(kUINsPerSecond));
  while (true) {
    const int64_t drawn = next_vblank(std::max(due, presented));
    if (drawn >= end) {
      break;
    }
    ++run.frames;
    if (last >= 0) {
      run.min_gap = std::min(run.min_gap, drawn - last);
    }
    last = drawn;
    presented = drawn + present_ns;
    // Unpaced, the repaint is requested at once and the next vertical blank paces it.
    due = paced ? pacer.FramePresented(presented) : presented + 1;
  }
  return run;
}

void TestFramePacing() {
  std::printf("60 Hz launcher pacing on 60-240 Hz displays\n");
  EXPECT(rex::ui::UIFrameIntervalNs(60) == kFrame60);
  EXPECT(rex::ui::UIFrameIntervalNs(0) == 0);
  EXPECT(!rex::ui::UIFrameLimitNeedsPacing(0, 240.0));
  EXPECT(!rex::ui::UIFrameLimitNeedsPacing(60, 60.0));
  EXPECT(rex::ui::UIFrameLimitNeedsPacing(60, 0.0));
  for (const double refresh : {60.0, 120.0, 144.0, 165.0, 240.0}) {
    const PaintRun run = RunPaced(refresh, 10.0);
    EXPECT(run.frames >= 590 && run.frames <= 602);
    EXPECT(run.min_gap >= int64_t(double(kUINsPerSecond) / refresh) - 1);
  }
  // A present that blocks past the next slot keeps the grid; one slower than a frame limits the rate itself.
  for (const double refresh : {120.0, 144.0, 165.0, 240.0}) {
    for (const int64_t present : {int64_t(0), 100 * int64_t(1000), 12 * kUINsPerMs}) {
      const PaintRun run = RunPaced(refresh, 10.0, present);
      EXPECT(run.frames >= 590 && run.frames <= 602);
    }
  }
  const PaintRun slow = RunPaced(144.0, 10.0, 20 * kUINsPerMs);
  EXPECT(slow.frames >= 340 && slow.frames <= 500 && slow.min_gap >= 20 * kUINsPerMs);

  std::printf("absolute deadlines without drift\n");
  UIFramePacer pacer;
  pacer.SetInterval(kFrame60);
  const int64_t start = 1'000 * kUINsPerSecond;
  int64_t deadline = pacer.FramePresented(start);
  EXPECT(deadline == start + kFrame60);
  for (int i = 2; i <= 100'000; ++i) {
    deadline = pacer.FramePresented(deadline + (i % 7) * 1000);
  }
  EXPECT(deadline == start + 100'000 * kFrame60);

  std::printf("stalls of 100, 250 and 500 ms recover without a burst\n");
  for (const int64_t stall : {100 * kUINsPerMs, 250 * kUINsPerMs, 500 * kUINsPerMs}) {
    UIFramePacer stalled;
    stalled.SetInterval(kFrame60);
    int64_t now = 0;
    int64_t due = stalled.FramePresented(now);
    now = due + stall;
    due = stalled.FramePresented(now);
    EXPECT(due == now + kFrame60);
    for (int i = 0; i < 10; ++i) {
      const int64_t next = stalled.FramePresented(due);
      EXPECT(next - due == kFrame60);
      due = next;
    }
  }

  std::printf("no busy wait, clock steps and early paints\n");
  UIFramePacer checked;
  checked.SetInterval(kFrame60);
  int64_t now = 5 * kUINsPerSecond;
  for (int i = 0; i < 2000; ++i) {
    const int64_t due = checked.FramePresented(now);
    EXPECT(due > now - kFrame60 && due - now <= 2 * kFrame60);
    now += (i % 3 == 0) ? kFrame60 / 4 : (i % 5 == 0 ? -3 * kUINsPerSecond : kFrame60 + 777);
  }
  UIFramePacer unlimited;
  EXPECT(unlimited.FramePresented(42) == 42);

  std::printf("minimized: 4 Hz, restore starts a new 60 Hz grid\n");
  UIFramePacer hidden;
  hidden.SetInterval(rex::ui::kUIHiddenFrameIntervalNs);
  int frames = 0;
  for (int64_t t = 0, due = 0; t < 10 * kUINsPerSecond; t = due) {
    due = hidden.FramePresented(t);
    ++frames;
  }
  EXPECT(frames >= 39 && frames <= 41);
  const int64_t restored = 20 * kUINsPerSecond;
  hidden.SetInterval(kFrame60);
  EXPECT(hidden.FramePresented(restored) == restored + kFrame60);

  std::printf("idle launcher: 20 Hz after 10 s without input, 60 Hz at once on input\n");
  LauncherFrameRate rate;
  EXPECT(rate.Update(0.0, false, false) == kLauncherFrameRate);
  EXPECT(rate.Update(9.9, false, false) == kLauncherFrameRate);
  EXPECT(rate.Update(10.0, false, false) == kLauncherIdleFrameRate && rate.idle());
  EXPECT(rate.Update(30.0, true, false) == kLauncherFrameRate && !rate.idle());
  EXPECT(rate.Update(45.0, false, true) == kLauncherFrameRate);
  EXPECT(rate.Update(54.9, false, false) == kLauncherFrameRate);
  EXPECT(rate.Update(55.0, false, false) == kLauncherIdleFrameRate);
}

void TestLoopDiagnostics() {
  std::printf("build, submit, present, wait and UI thread CPU samples\n");
  UILoopMonitor monitor(60);
  int64_t now = 0;
  int64_t cpu = 0;
  int lines = 0;
  std::optional<rex::ui::UILoopSample> first;
  for (int frame = 0; frame < 60 * 60; ++frame) {
    now += kFrame60;
    cpu += 2 * kUINsPerMs;
    monitor.Waited(3 * kUINsPerMs);
    const auto sample = monitor.FramePresented(now, {kUINsPerMs, kUINsPerMs / 2, 4 * kUINsPerMs}, cpu);
    if (!sample) {
      continue;
    }
    lines += sample->first + sample->excessive_rate + sample->present_stall;
    if (sample->first) {
      first = sample;
    }
  }
  EXPECT(first.has_value());
  if (first) {
    EXPECT(std::abs(first->hz - 60.0) < 0.5);
    EXPECT(first->total.build_ns == first->frames * kUINsPerMs);
    EXPECT(first->total.submit_ns == first->frames * (kUINsPerMs / 2));
    EXPECT(first->total.present_ns == first->frames * 4 * kUINsPerMs);
    EXPECT(first->cpu_pct == 12);
    EXPECT(first->wait_ns > 0 && first->wait_ns < first->elapsed_ns);
    EXPECT(!first->excessive_rate && !first->present_stall);
    const std::string line = rex::ui::UILoopSampleLine("d3d12", *first);
    EXPECT(Has(line, "renderer=d3d12") && Has(line, "avg_build_ms=1.00") && Has(line, "avg_submit_ms=0.50") &&
           Has(line, "avg_present_ms=4.00") && Has(line, "ui_thread_cpu_pct=12"));
  }
  EXPECT(lines == 1);

  std::printf("excessive rate and present stalls are reported once\n");
  UILoopMonitor fast(60);
  int excessive = 0;
  for (int frame = 0; frame < 240 * 60; ++frame) {
    if (const auto s = fast.FramePresented(int64_t(frame) * kUINsPerSecond / 240, {})) {
      excessive += s->excessive_rate;
    }
  }
  EXPECT(excessive == 1);
  UILoopMonitor stalls(60);
  int stalled = 0;
  int64_t t = 0;
  for (int frame = 0; frame < 600; ++frame) {
    t += 100 * kUINsPerMs;
    if (const auto s = stalls.FramePresented(t, {0, 0, 90 * kUINsPerMs})) {
      stalled += s->present_stall;
      EXPECT(s->max_present_ns == 90 * kUINsPerMs);
    }
  }
  EXPECT(stalled == 1);
  UILoopMonitor reset(60);
  EXPECT(!reset.FramePresented(0, {}));
  reset.Reset();
  EXPECT(!reset.FramePresented(4 * kUINsPerSecond, {}));
  EXPECT(!reset.FramePresented(8 * kUINsPerSecond, {}));
  EXPECT(!reset.FramePresented(9 * kUINsPerSecond, {}));
  UILoopMonitor no_cpu(60);
  for (int frame = 0; frame <= 11 * 60; ++frame) {
    if (const auto s = no_cpu.FramePresented(int64_t(frame) * kFrame60, {}, -1)) {
      EXPECT(s->cpu_pct == -1);
    }
  }
}

void TestPresenterIntegration() {
  std::printf("presenter, backends and launcher wiring\n");
  const std::string presenter = SdkSource("src/ui/presenter.cpp");
  EXPECT(Has(presenter, "REXCVAR_DEFINE_INT32(ui_frame_rate_limit, 0,"));
  const std::string_view schedule =
      Between(presenter, "void Presenter::ScheduleUIRepaintFromUIThread() {", "\nvoid Presenter::");
  // A refreshing guest output is checked first, so gameplay pacing never sees the launcher's limit.
  EXPECT(schedule.find("last_guest_output_refresh") < schedule.find("ui_frame_rate_limit"));
  EXPECT(Has(schedule, "IsHiddenFromView()") && Has(schedule, "kUIHiddenFrameIntervalNs") &&
         Has(schedule, "UIFrameLimitNeedsPacing(limit, refresh_rate)") && Has(schedule, "ScheduleUIRepaintAt("));
  EXPECT(Has(presenter, "NoteUIFramePainted(paint_result, paint_start_ns - wait_start_ns, paint_start_ns)"));
  EXPECT(Has(presenter, "window_->OnUIFramePresented();"));
  const std::string_view repaint_thread = Between(presenter, "void Presenter::UIRepaintThread() {", "\n}\n");
  EXPECT(Has(repaint_thread, "while (!ui_repaint_thread_shutdown_)") && Has(repaint_thread, "wait_until("));
  EXPECT(Has(presenter, "ui_repaint_thread_shutdown_ = true;") && Has(presenter, "ui_repaint_thread_.join();"));
  const std::string window_h = SdkSource("include/rex/ui/window.h");
  const std::string_view tail = Between(window_h, "virtual double GetDisplayRefreshRate() const", "};");
  EXPECT(Has(tail, "virtual bool IsHiddenFromView() const") && Has(tail, "virtual void OnUIFramePresented()"));

  const fs::path patches = fs::path(IM2_REPO_ROOT) / "patches/rexglue-sdk";
  const std::string shared = test_isolation::ReadText(patches / "0187-ui-frame-pacing-and-first-present-show.patch");
  EXPECT(!Has(shared, "d3d12_presenter") && !Has(shared, "vulkan_presenter"));
  EXPECT(Has(test_isolation::ReadText(patches / "0188-d3d12-ui-present-timing.windows.patch"), "+    NoteUIPresentCall();"));
  EXPECT(Has(test_isolation::ReadText(patches / "0189-vulkan-ui-present-timing.linux.patch"), "+    NoteUIPresentCall();"));
  const std::string inventory = test_isolation::ReadText(patches / "patches.txt");
  EXPECT(Has(inventory, "0187-ui-frame-pacing-and-first-present-show.patch  windows,linux"));
  EXPECT(Has(inventory, "0188-d3d12-ui-present-timing.windows.patch          windows "));
  EXPECT(Has(inventory, "0189-vulkan-ui-present-timing.linux.patch            linux "));

  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(Between(launcher, "LauncherDialog(rex::ui::ImGuiDrawer* drawer", "~LauncherDialog()"),
             "ApplyFrameRate(kLauncherFrameRate);"));
  const std::string_view finish = Between(launcher, "void Finish(std::function<void()> action", "\n  }\n");
  EXPECT(finish.find("ApplyFrameRate(0);") < finish.find("action();"));
  EXPECT(finish.find("SetLauncherHandlesF11(false);") < finish.find("action();"));
  EXPECT(Has(Between(launcher, "~LauncherDialog() override {", "\n  }\n"), "ApplyFrameRate(0);"));
  EXPECT(Has(Between(launcher, "void ApplyFrameRate(int rate) {", "\n  }\n"), "kUiFrameRateLimitCvar"));
  // The dialog opens with whatever the detection has; it never waits for the cards on the UI thread.
  EXPECT(Has(launcher, "graphics_(GraphicsAdapters().Poll())") && !Has(launcher, "CachedGraphicsAdapters"));
}

void TestFirstPresentShow() {
  std::printf("the window shows after its first presented frame\n");
  DeferredWindowShow show;
  EXPECT(!show.pending());
  EXPECT(show.FramePresented() == DeferredWindowShow::Show::kNo);
  show.Defer(1'000);
  EXPECT(show.pending());
  EXPECT(show.Tick(1'000 + DeferredWindowShow::kTimeoutNs - 1) == DeferredWindowShow::Show::kNo);
  EXPECT(show.FramePresented() == DeferredWindowShow::Show::kPresented);
  EXPECT(!show.pending() && show.FramePresented() == DeferredWindowShow::Show::kNo);
  EXPECT(show.Tick(INT64_MAX) == DeferredWindowShow::Show::kNo);

  std::printf("a renderer that never presents still shows the window after the timeout\n");
  DeferredWindowShow failed;
  failed.Defer(0);
  EXPECT(failed.Tick(DeferredWindowShow::kTimeoutNs / 2) == DeferredWindowShow::Show::kNo);
  EXPECT(failed.Tick(DeferredWindowShow::kTimeoutNs) == DeferredWindowShow::Show::kTimedOut);
  EXPECT(failed.Tick(2 * DeferredWindowShow::kTimeoutNs) == DeferredWindowShow::Show::kNo);
  EXPECT(failed.FramePresented() == DeferredWindowShow::Show::kNo);

  std::printf("Linux maps the window right before its first present; Windows shows it after\n");
  const std::string window_sdl = SdkSource("src/ui/window_sdl.cpp");
  const std::string_view open = Between(window_sdl, "bool WindowSDL::OpenImpl() {", "\n}\n");
  // Deferred on every platform now: no Windows-only guard around the show.
  EXPECT(Has(open, "  if (REXCVAR_GET(window_show_after_first_present)) {\n    deferred_show_.Defer(MonotonicNs());"));
  EXPECT(!Has(open, "const bool defer_show = false;"));
  EXPECT(Has(open, "SDL_AddTimer(") && Has(open, "} else {\n    SDL_ShowWindow(sdl_window_);"));
  EXPECT(Has(Between(window_sdl, "void WindowSDL::DestroySDLWindow() {", "\n}\n"), "SDL_RemoveTimer(deferred_show_timer_);"));
  EXPECT(Has(Between(window_sdl, "void WindowSDL::HandlePaintEvent() {", "\n}\n"), "ShowDeferredWindowIfDue();\n  OnPaint();"));
  // The timer carries the window ID by value, never a window pointer.
  EXPECT(!Has(Between(window_sdl, "Uint32 WindowSDL::DeferredShowTimerCallback(", "\n}\n"), "WindowSDL*"));
  const std::string_view ready = Between(window_sdl, "void WindowSDL::OnUIFrameReadyToPresent() {", "\n}\n");
  EXPECT(Has(ready, "#if !REX_PLATFORM_WIN32") && Has(ready, "deferred_show_presented_ = true;\n    ShowDeferredWindowIfDue();"));
  EXPECT(Has(Between(window_sdl, "void WindowSDL::OnUIFramePresented() {", "\n}\n"), "RequestPaintImpl();"));
  const std::string_view shown = Between(window_sdl, "void WindowSDL::ShowDeferredWindowIfDue() {", "\n}\n");
  EXPECT(Has(shown, "Window shown with its first frame") && Has(shown, "Window shown without a presented frame"));
  const std::string presenter = SdkSource("src/ui/presenter.cpp");
  EXPECT(Has(presenter, "if (is_in_ui_thread_paint_) {\n    ui_present_call_ns_ = int64_t(SteadyNowNs());\n"
                        "    window_->OnUIFrameReadyToPresent();"));
  const std::string window_h = SdkSource("include/rex/ui/window.h");
  // Appended after the last virtual, so the vtable of existing subclasses keeps its layout.
  EXPECT(window_h.find("virtual void OnUIFrameReadyToPresent() {}") > window_h.find("virtual void OnUIFramePresented()"));
  EXPECT(Has(SdkSource("include/rex/ui/window_sdl.h"), "void OnUIFrameReadyToPresent() override;"));
  const fs::path patches = fs::path(IM2_REPO_ROOT) / "patches/rexglue-sdk";
  const std::string shared = test_isolation::ReadText(patches / "0187-ui-frame-pacing-and-first-present-show.patch");
  EXPECT(Has(shared, "+void WindowSDL::OnUIFrameReadyToPresent() {") && Has(shared, "window_->OnUIFrameReadyToPresent();"));

  const std::string host = Source("src/launcher_host.cpp");
  EXPECT(Has(Between(host, "void OnPreSetup(rex::RuntimeConfig&) override {", "\n  }\n"),
             "rex::cvar::SetFlagByName(kShowAfterFirstPresentCvar, \"true\");"));
  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view place = Between(launcher, "void PlaceOnceShown() {", "\n  }\n");
  EXPECT(Has(place, "if (window && !WindowVisible(window)) {\n      waiting_for_show_ = true;\n      return;"));
  EXPECT(Has(Between(launcher, "void TrackPlacement() {", "const double now"), "PlaceOnceShown();"));

  std::printf("the hidden window gets its final size before the first frame\n");
  const std::string_view constructor = Between(launcher, "LauncherDialog(rex::ui::ImGuiDrawer* drawer", "~LauncherDialog()");
  EXPECT(constructor.find("PlaceHiddenWindow(window, PlanPreShow(SavedLauncherPlacement(), WorkAreas()));") <
         constructor.find("PlaceOnceShown();"));
  const std::string platform = Source("src/platform.cpp");
  const std::string_view hidden = Between(platform, "void PlaceHiddenWindow(void* native_handle, const PreShowPlan& plan) {", "\n}\n");
  EXPECT(Has(hidden, "IsWindowVisible(window) || !plan.Needed()") && Has(hidden, "AdjustWindowRectExForDpi(") &&
         Has(hidden, "MaximizedWindowRect(") && Has(hidden, "g_created = Rect{"));
  const std::string_view hook = Between(platform, "LRESULT CALLBACK PreShowProc(", "\n}\n");
  // The startup rectangle the game returns to is where the window was created, not where it was moved while hidden.
  EXPECT(Has(hook, "g_created.value_or(") && Has(hook, "MaximizeWithRestoreRect(window, g_plan.normal.value_or(created));"));
  EXPECT(Has(Between(platform, "void MaximizeWithRestoreRect(HWND window, const Rect& normal) {", "\n}\n"),
             "placement.showCmd = SW_SHOWMAXIMIZED;"));
  EXPECT(Has(platform, "void PlaceHiddenWindow(void*, const PreShowPlan&) {}"));

  std::printf("a maximized window's rectangle on primary and negative-coordinate displays\n");
  // AdjustWindowRectEx at 100%: 8 px borders and a 23 px caption.
  EXPECT(MaximizedWindowRect({0, 0, 1920, 1040}, {-8, -31, 1928, 1048}) == (Rect{-8, -8, 1928, 1048}));
  EXPECT(MaximizedWindowRect({-2560, -300, 0, 1100}, {-2568, -331, 8, 1108}) == (Rect{-2568, -308, 8, 1108}));
  // 150%: 11 px borders; the client area is the work area less the caption.
  const Rect scaled = MaximizedWindowRect({0, 40, 2560, 1400}, {-11, -5, 2571, 1411});
  EXPECT(scaled.width() == 2560 + 22 && scaled.top == 40 - 11 && scaled.bottom == 1411);
}

std::vector<GraphicsAdapter> Cards(int count) {
  std::vector<GraphicsAdapter> cards;
  for (int i = 0; i < count; ++i) {
    cards.push_back({i, "Card " + std::to_string(i), 0x10de, uint32_t(0x2000 + i)});
  }
  return cards;
}

// An enumeration that runs only as far as the test lets it: each call waits for its own Release().
class ScriptedCards {
 public:
  std::vector<GraphicsAdapter> List() {
    std::unique_lock lock(mutex_);
    const int call = ++started_;
    max_active_ = std::max(max_active_, ++active_);
    changed_.notify_all();
    const bool released = changed_.wait_for(lock, std::chrono::seconds(10), [&] { return released_ >= call; });
    --active_;
    timed_out_ |= !released;
    const auto step = results_.find(call);
    const int count = step == results_.end() ? 1 : step->second;
    if (count < 0) {
      throw std::runtime_error("driver failure");
    }
    return Cards(count);
  }

  // Cards for the n-th enumeration; a negative count throws.
  void Script(int call, int cards) {
    std::lock_guard lock(mutex_);
    results_[call] = cards;
  }

  void Release(int call) {
    std::lock_guard lock(mutex_);
    released_ = std::max(released_, call);
    changed_.notify_all();
  }

  bool WaitStarted(int call) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(10), [&] { return started_ >= call; });
  }

  int started() {
    std::lock_guard lock(mutex_);
    return started_;
  }
  int max_active() {
    std::lock_guard lock(mutex_);
    return max_active_;
  }
  bool timed_out() {
    std::lock_guard lock(mutex_);
    return timed_out_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::map<int, int> results_;
  int started_ = 0;
  int released_ = 0;
  int active_ = 0;
  int max_active_ = 0;
  bool timed_out_ = false;
};

// Polls like the launcher does each frame, bounded.
template <typename Ready>
GraphicsAdapterSnapshot PollUntil(GraphicsAdapterDetection& detection, Ready ready) {
  GraphicsAdapterSnapshot snapshot = detection.Poll();
  for (int i = 0; i < 2000 && !ready(snapshot); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    snapshot = detection.Poll();
  }
  return snapshot;
}

bool Ready(const GraphicsAdapterSnapshot& s) { return !s.detecting() && !s.stale; }

void TestGraphicsDetection() {
  using State = GraphicsAdapterSnapshot::State;
  std::printf("a slow enumeration never blocks the frame and is published once it ends\n");
  {
    ScriptedCards cards;
    cards.Script(1, 2);
    GraphicsAdapterDetection detection([&] { return cards.List(); });
    EXPECT(detection.Poll().state == State::kNotStarted && detection.Poll().detecting());
    detection.Start();
    EXPECT(cards.WaitStarted(1));
    for (int frame = 0; frame < 20; ++frame) {
      const auto snapshot = detection.Poll();
      EXPECT(snapshot.state == State::kDetecting && snapshot.adapters.empty());
    }
    // The Play gate holds while the first list is missing.
    EXPECT(EvaluatePlayGate(false, GameFiles::kReady, true, detection.Poll().detecting()) == PlayBlock::kDetectingGraphics);
    detection.Start();
    cards.Release(1);
    const auto ready = PollUntil(detection, Ready);
    EXPECT(ready.state == State::kReady && ready.adapters.size() == 2 && ready.error.empty());
    EXPECT(EvaluatePlayGate(false, GameFiles::kReady, true, ready.detecting() || ready.stale) == PlayBlock::kNone);
    for (int frame = 0; frame < 50; ++frame) {
      detection.Poll();
      detection.Start();
    }
    EXPECT(detection.enumerations() == 1 && cards.started() == 1);
  }

  std::printf("a hardware change marks the list stale, and a result from before it is discarded\n");
  {
    ScriptedCards cards;
    cards.Script(1, 1);
    cards.Script(2, 3);
    GraphicsAdapterDetection detection([&] { return cards.List(); });
    detection.Start();
    EXPECT(cards.WaitStarted(1));
    detection.Invalidate();  // while the first enumeration still runs
    detection.Invalidate();
    EXPECT(detection.Poll().stale);
    cards.Release(1);
    // The next frame's poll takes the old result and starts the detection that was asked for meanwhile.
    PollUntil(detection, [&](const GraphicsAdapterSnapshot&) { return cards.started() >= 2; });
    EXPECT(cards.started() == 2);
    auto snapshot = detection.Poll();
    // The first card list described the hardware before the change: never shown.
    EXPECT(snapshot.adapters.empty() && snapshot.stale);
    cards.Release(2);
    snapshot = PollUntil(detection, Ready);
    EXPECT(snapshot.adapters.size() == 3 && !snapshot.stale && snapshot.generation == 2);
    EXPECT(detection.enumerations() == 2 && cards.max_active() == 1 && !cards.timed_out());
  }

  std::printf("the last list is kept while detecting again and when detection fails\n");
  {
    ScriptedCards cards;
    cards.Script(1, 2);
    cards.Script(2, 0);
    cards.Script(3, -1);
    GraphicsAdapterDetection detection([&] { return cards.List(); });
    cards.Release(1);
    EXPECT(detection.Wait().adapters.size() == 2);
    detection.Invalidate();
    auto during = detection.Poll();
    EXPECT(during.adapters.size() == 2 && during.stale && during.state == State::kReady);
    // A stale list never opens Play, so a card that vanished cannot be started on.
    EXPECT(EvaluatePlayGate(false, GameFiles::kReady, true, during.detecting() || during.stale) ==
           PlayBlock::kDetectingGraphics);
    cards.Release(2);
    auto empty = detection.Wait();
    EXPECT(empty.adapters.size() == 2 && empty.state == State::kReady && !empty.stale);
    detection.Invalidate();
    cards.Release(3);
    auto failed = detection.Wait();
    EXPECT(failed.adapters.size() == 2 && failed.state == State::kReady && failed.error == "driver failure");
  }
  {
    GraphicsAdapterDetection broken([]() -> std::vector<GraphicsAdapter> { throw std::runtime_error("no driver"); });
    const auto failed = broken.Wait();
    EXPECT(failed.state == State::kFailed && failed.adapters.empty() && failed.error == "no driver");
    // A failure is an answer: Play is not held, the Graphics page says no card was found.
    EXPECT(!failed.detecting() && !failed.stale);
    GraphicsAdapterDetection none([] { return std::vector<GraphicsAdapter>(); });
    EXPECT(none.Wait().state == State::kFailed);
  }

  std::printf("shutdown during an enumeration waits for it and publishes nothing\n");
  {
    ScriptedCards cards;
    cards.Script(1, 2);
    auto detection = std::make_unique<GraphicsAdapterDetection>([&] { return cards.List(); });
    detection->Start();
    EXPECT(cards.WaitStarted(1));
    std::atomic<bool> shut{false};
    std::thread closer([&] {
      detection->Shutdown();
      shut = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT(!shut.load());
    cards.Release(1);
    closer.join();
    EXPECT(shut.load());
    const auto after = detection->Poll();
    EXPECT(after.adapters.empty());
    detection->Invalidate();
    detection->Start();
    EXPECT(detection->Wait().adapters.empty() && cards.started() == 1);
    detection.reset();
  }
  {
    ScriptedCards cards;
    auto detection = std::make_unique<GraphicsAdapterDetection>([&] { return cards.List(); });
    detection->Start();
    EXPECT(cards.WaitStarted(1));
    std::thread releaser([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      cards.Release(1);
    });
    detection.reset();  // the destructor joins the worker
    releaser.join();
    EXPECT(cards.started() == 1);
  }

  std::printf("many threads polling, waiting and invalidating run one enumeration at a time\n");
  {
    std::atomic<int> active{0};
    std::atomic<int> max_active{0};
    std::atomic<int> calls{0};
    GraphicsAdapterDetection detection([&] {
      const int now = ++active;
      int seen = max_active.load();
      while (now > seen && !max_active.compare_exchange_weak(seen, now)) {
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      ++calls;
      --active;
      return Cards(2);
    });
    std::vector<std::thread> threads;
    std::atomic<bool> all_two{true};
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        for (int i = 0; i < 25; ++i) {
          if (t == 0 && i % 5 == 0) {
            detection.Invalidate();
          }
          detection.Poll();
          if (detection.Wait().adapters.size() != 2) {
            all_two = false;
          }
        }
      });
    }
    for (std::thread& thread : threads) {
      thread.join();
    }
    EXPECT(all_two.load() && max_active.load() == 1 && calls.load() <= 1 + 5);
    EXPECT(!detection.Wait().stale);
  }

  std::printf("the first detection waits for a few drawn frames\n");
  EXPECT(kProbeAfterFrames == 3 && kProbeAfterSeconds == 0.5);
  EXPECT(!GraphicsProbeDue(0, 0.0) && !GraphicsProbeDue(1, 0.02));
  EXPECT(!GraphicsProbeDue(kProbeAfterFrames - 1, kProbeAfterSeconds + 1.0));
  EXPECT(!GraphicsProbeDue(kProbeAfterFrames + 100, kProbeAfterSeconds - 0.001));
  EXPECT(GraphicsProbeDue(kProbeAfterFrames, kProbeAfterSeconds));

  const std::string detection_h = Source("src/graphics_detection.h");
  EXPECT(!Has(detection_h, "detach()") && Has(detection_h, "worker.join();"));
  const std::string adapters = Source("src/graphics_adapters.cpp");
  EXPECT(Has(adapters, "static GraphicsAdapterDetection detection(ListGraphicsAdapters);"));
  EXPECT(Has(Between(adapters, "std::vector<GraphicsAdapter> CachedGraphicsAdapters() {", "\n}\n"), "GraphicsAdapters().Wait().adapters"));
  // The game start still reads one settled list, through the same detection.
  EXPECT(!Has(Source("src/settings.h"), "= ListGraphicsAdapters)"));
  EXPECT(Has(Source("src/settings.cpp"), "const std::vector<GraphicsAdapter> adapters = CachedGraphicsAdapters();"));
  const std::string host = Source("src/launcher_host.cpp");
  EXPECT(Has(Between(host, "void OnPostInitLogging() override {", "\n  }\n"), "GraphicsAdapters().Start();"));
  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view poll = Between(launcher, "void PollGraphics() {", "\n  }\n");
  EXPECT(Has(poll, "GraphicsProbeDue(++frames_shown_, ImGui::GetTime() - opened_at_)") &&
         Has(poll, "graphics_ = GraphicsAdapters().Poll();") && !Has(poll, "Wait()"));
  EXPECT(Has(Between(launcher, "PlayBlock CurrentPlayBlock() const {", "\n  }\n"), "graphics_.detecting() || graphics_.stale"));
  EXPECT(Has(Between(launcher, "void RequestPlay() {", "\n  }\n"), "CurrentPlayBlock() != PlayBlock::kNone"));
  EXPECT(Has(launcher, "c.can_play = [this] { return PlayCheckFor(CurrentPlayBlock()); };"));
  const std::string pages = Source("src/launcher_pages.cpp");
  EXPECT(Has(Between(pages, "void GraphicsCardRow(", "\n}\n"), "if (detecting && adapters.empty()) {"));
  EXPECT(Has(Between(pages, "trg::PlayCheck PlayCheckFor(PlayBlock block) {", "\n}\n"), "case PlayBlock::kDetectingGraphics:"));
  EXPECT(Has(Source("src/localization/pt_br_ui_text.cpp"), "Detecting graphics cards...\tDetectando placas de"));
}

void TestGraphicsFailure() {
  std::printf("graphics failures name the component, the reason and what to do\n");
  GraphicsFailureFacts facts;
  facts.backend = "Direct3D 12";
  facts.config_file = "iron_man_2.toml";
  facts.settings_file = "C:/Users/Test/iron_man_2_settings.toml";
  facts.log_file = "C:/Users/Test/logs/iron_man_2_001.log";

  GraphicsFailure failure = DescribeGraphicsFailure(facts);
  EXPECT(failure.component == "GPU plugin" && Has(failure.reason, "was not found"));
  facts.config_found = true;
  EXPECT(Has(DescribeGraphicsFailure(facts).reason, "does not select a GPU plugin"));
  facts.config_names_plugin = true;
  EXPECT(Has(DescribeGraphicsFailure(facts).reason, "could not be applied"));

  facts.gpu_plugin = "xenos";
  failure = DescribeGraphicsFailure(facts);
  EXPECT(failure.component == "Graphics card" && Has(failure.reason, "Direct3D 12"));

  facts.usable_cards = 2;
  facts.selected_card = "Card 1";
  failure = DescribeGraphicsFailure(facts);
  EXPECT(failure.component == "Direct3D 12 renderer" && Has(failure.reason, "Card 1"));
  EXPECT(std::none_of(failure.actions.begin(), failure.actions.end(),
                      [](const std::string& a) { return Has(a, "iron_man_2_graphics_adapter"); }));
  facts.saved_card = "4318:8193:0:0:Card 1";
  failure = DescribeGraphicsFailure(facts);
  EXPECT(std::any_of(failure.actions.begin(), failure.actions.end(), [&](const std::string& a) {
    return Has(a, "iron_man_2_graphics_adapter") && Has(a, facts.settings_file);
  }));
  const std::string text = GraphicsFailureText(failure);
  EXPECT(Has(text, "Failed: Direct3D 12 renderer") && Has(text, facts.log_file));

  std::printf("recovery names the real fallback; there is no Automatic card choice any more\n");
  for (const char* backend : {"Direct3D 12", "Vulkan"}) {
    facts.backend = backend;
    const GraphicsFailure renderer = DescribeGraphicsFailure(facts);
    const std::string all = GraphicsFailureText(renderer);
    EXPECT(!Has(all, "Automatic") && !Has(all, "automatic") && !Has(all, "pick it again"));
    EXPECT(Has(all, "Reset the saved Graphics card choice") && Has(all, FallbackCardText(backend)));
  }
  EXPECT(FallbackCardText("Vulkan") != FallbackCardText("Direct3D 12"));
  EXPECT(Has(kResetGraphicsCardQuestion, "Saves, achievements, installed game files and other settings are kept"));
  facts.backend = "Direct3D 12";

  std::printf("the error path is independent of the renderer and never retries\n");
  const std::string host = Source("src/launcher_host.cpp");
  const std::string_view setup = Between(host, "bool SetupPresentation() override {", "\n  }\n");
  EXPECT(Has(setup, "RunLauncherWithoutGraphics(") && Has(setup, "return false;"));
  EXPECT(!Has(setup, "Relaunch") && !Has(setup, "SetupPresentation();\n    }"));
  EXPECT(!Has(setup, "ReplaceSavedValue") && !Has(setup, "SaveNow"));
  const std::string platform = Source("src/platform.cpp");
  EXPECT(Has(platform, "info.failure_text.empty() ? text : info.failure_text"));
  // The reset is offered only when a card was saved, and only a Yes the player picks (No is the default) runs it.
  EXPECT(Has(setup, "if (!rex::cvar::GetFlagByName(kGraphicsAdapterSetting).empty()) {") &&
         Has(setup, "ResetGraphicsCardChoice(file)"));
  EXPECT(Has(platform, "MB_ICONERROR | MB_YESNO | MB_DEFBUTTON2) == IDYES) {\n    info.reset_graphics_card();"));
  EXPECT(Has(platform, "SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, \"No\"}"));
  const std::string settings_source = Source("src/settings.cpp");
  const std::string_view reset = Between(settings_source, "bool ResetGraphicsCardChoice(", "\n}\n");
  EXPECT(Has(reset, "file.Set(kGraphicsAdapterSetting, TomlString(\"\"));") && !Has(reset, "remove(") &&
         !Has(reset, "ResetToDefault"));
#if defined(IM2_ROBUSTNESS_LAUNCHER)
  std::printf("the reset clears only the saved card in a real settings file\n");
  {
    test_isolation::IsolatedTempDir temp("im2-launcher-robustness");
    EXPECT(temp.ok());
    const fs::path file = temp.Child("user_data/iron_man_2_settings.toml");
    const std::string original =
        "# player settings\n"
        "iron_man_2_graphics_adapter = \"4318:8193:0:0:Card 1\"\n"
        "iron_man_2_future_setting = 7\n"
        "monitor = 2\n";
    EXPECT(test_isolation::WriteText(temp, file, original));
    EXPECT(ResetGraphicsCardChoice(file));
    const std::string after = test_isolation::ReadText(file);
    EXPECT(Has(after, "iron_man_2_graphics_adapter = \"\"") && !Has(after, "Card 1"));
    EXPECT(Has(after, "iron_man_2_future_setting = 7") && Has(after, "monitor = 2") && Has(after, "# player settings"));
    EXPECT(!ResetGraphicsCardChoice(file));  // nothing left to reset
    const fs::path missing = temp.Child("elsewhere/iron_man_2_settings.toml");
    std::error_code ec;
    EXPECT(!ResetGraphicsCardChoice(missing) && !fs::exists(missing.parent_path(), ec));
    EXPECT(temp.Cleanup());
  }
#else
  std::printf("SKIPPED: the settings file reset needs the launcher library (TRG Launcher headers)\n");
#endif

  std::printf("no Play without verified game files\n");
  EXPECT(EvaluatePlayGate(false, GameFiles::kMissing, true) != PlayBlock::kNone);
  EXPECT(EvaluatePlayGate(true, GameFiles::kReady, true) != PlayBlock::kNone);
  EXPECT(EvaluatePlayGate(false, GameFiles::kReady, false) != PlayBlock::kNone);
  EXPECT(EvaluatePlayGate(false, GameFiles::kReady, true) == PlayBlock::kNone);
}

struct FakeSettings {
  std::map<std::string, int> ints;
  std::map<std::string, bool> bools;
  int GetInt(std::string_view key, int fallback) const {
    const auto found = ints.find(std::string(key));
    return found == ints.end() ? fallback : found->second;
  }
  bool GetBool(std::string_view key, bool fallback) const {
    const auto found = bools.find(std::string(key));
    return found == bools.end() ? fallback : found->second;
  }
};

void TestWindowPlacement() {
  std::printf("placement on primary, secondary and negative-coordinate displays\n");
  const std::vector<Rect> two = {{0, 0, 1920, 1040}, {-2560, -300, 0, 1100}};
  const WindowPlacement left{{-2000, -200, -800, 500}, false};
  EXPECT(PlacementIsVisible(left, two));
  EXPECT(PlanPreShow(left, two).normal == left.normal);
  const WindowPlacement primary{{100, 100, 1380, 820}, false};
  EXPECT(PlacementIsVisible(primary, two));

  std::printf("a disconnected display, a reduced work area and off-screen windows\n");
  const std::vector<Rect> one = {{0, 0, 1920, 1040}};
  EXPECT(!PlacementIsVisible(left, one));
  const WindowPlacement maximized_left{left.normal, true};
  const PreShowPlan plan = PlanPreShow(maximized_left, one);
  EXPECT(!plan.normal && plan.maximized && plan.Needed());
  const std::vector<Rect> small = {{0, 0, 1280, 680}};
  EXPECT(PlacementIsVisible(WindowPlacement{{1180, 600, 2460, 1320}, false}, small));
  EXPECT(!PlacementIsVisible(WindowPlacement{{1250, 660, 2530, 1380}, false}, small));
  EXPECT(!PlacementIsVisible(WindowPlacement{{5000, 5000, 6280, 5720}, false}, two));

  std::printf("invalid, extreme and old settings\n");
  EXPECT(!PlacementIsSet(ReadPlacement(FakeSettings{})));
  FakeSettings tiny{{{kLauncherXKey, 10}, {kLauncherYKey, 10}, {kLauncherWidthKey, 100}, {kLauncherHeightKey, 80}}};
  EXPECT(!PlacementIsSet(ReadPlacement(tiny)));
  FakeSettings negative{{{kLauncherWidthKey, -500}, {kLauncherHeightKey, -500}}};
  EXPECT(!PlacementIsSet(ReadPlacement(negative)));
  FakeSettings extreme{{{kLauncherXKey, INT_MAX}, {kLauncherYKey, INT_MIN}, {kLauncherWidthKey, INT_MAX},
                        {kLauncherHeightKey, INT_MAX}}};
  const WindowPlacement clamped = ReadPlacement(extreme);
  EXPECT(clamped.normal.left == kMaxPlacementCoordinate && clamped.normal.top == -kMaxPlacementCoordinate);
  EXPECT(clamped.normal.width() == kMaxPlacementCoordinate && !PlacementIsVisible(clamped, two));
  FakeSettings saved{{{kLauncherXKey, -1800}, {kLauncherYKey, -100}, {kLauncherWidthKey, 1280},
                      {kLauncherHeightKey, 720}},
                     {{kLauncherMaximizedKey, true}}};
  const WindowPlacement read = ReadPlacement(saved);
  EXPECT(read.normal == (Rect{-1800, -100, -520, 620}) && read.maximized);
  const SettingValues values = PlacementValues(read);
  EXPECT(values.at(kLauncherXKey) == "-1800" && values.at(kLauncherWidthKey) == "1280" &&
         values.at(kLauncherMaximizedKey) == "true");

  std::printf("maximized keeps the restore bounds; minimized changes nothing; saves are debounced\n");
  WindowPlacement restored = read;
  restored.maximized = false;
  PlacementTracker tracker(restored);
  tracker.Observe({{0, 0, 1920, 1040}, true, false}, false, 1.0);
  EXPECT(!tracker.TakeSettled(1.2));
  const auto maximized = tracker.TakeSettled(1.6);
  EXPECT(maximized && maximized->maximized && maximized->normal == read.normal);
  tracker.Observe({{-32000, -32000, -31840, -31970}, false, true}, false, 2.0);
  EXPECT(!tracker.TakeSettled(5.0) && tracker.Current()->maximized && tracker.Current()->normal == read.normal);
  tracker.Observe({{200, 150, 1480, 870}, false, false}, false, 6.0);
  for (double t = 6.0; t < 6.45; t += 0.05) {
    tracker.Observe({{200 + int(t * 10), 150, 1480 + int(t * 10), 870}, false, false}, false, t);
    EXPECT(!tracker.TakeSettled(t));
  }
  const auto moved = tracker.TakeSettled(7.0);
  EXPECT(moved && !moved->maximized && moved->normal.width() == 1280);
  tracker.Observe({{0, 0, 3840, 2160}, false, false}, true, 8.0);
  EXPECT(!tracker.TakeSettled(9.0));
  EXPECT(!tracker.Flush());

  std::printf("launcher placement and fullscreen stay apart from the game's window settings\n");
  const std::vector<std::string> game_keys = WindowSettingKeys();
  for (const auto& [key, value] : values) {
    EXPECT(!IsWindowSetting(game_keys, key) && key.starts_with("iron_man_2_launcher_"));
  }
  for (const auto& [key, value] : LauncherFullscreenValues(true)) {
    EXPECT(!IsWindowSetting(game_keys, key) && key != "fullscreen");
  }
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(!Has(Between(launcher, "bool LeavingFullscreen() {", "\n  }\n"), "UserSet"));
  EXPECT(Has(Between(launcher, "void RestoreStartupWindow() {", "\n  }\n"), "*startup_"));
}

MonitorInfo Display(const char* device, int left, int top, int width, int height, bool primary = false,
                    float scale = 1.0f) {
  MonitorInfo m;
  m.device = device;
  m.left = left;
  m.top = top;
  m.width = width;
  m.height = height;
  m.work_width = width;
  m.work_height = height - 40;
  m.primary = primary;
  m.scale = scale;
  return m;
}

void TestDisplayChanges() {
  std::printf("displays are listed again only when the runtime reports a change\n");
  DisplayChangeWatch watch(7);
  EXPECT(!watch.Changed(7) && !watch.Changed(7));
  EXPECT(watch.Changed(8) && !watch.Changed(8));
  EXPECT(watch.Changed(11) && !watch.Changed(11));

  const MonitorInfo main = Display("\\\\.\\DISPLAY1", 0, 0, 1920, 1080, true);
  const MonitorInfo left = Display("\\\\.\\DISPLAY2", -2560, -300, 2560, 1440);
  const MonitorInfo right = Display("\\\\.\\DISPLAY3", 1920, 0, 1920, 1080);
  const std::vector<MonitorInfo> three = {main, left, right};

  std::printf("the chosen display keeps its setting when the order, primary or arrangement changes\n");
  EXPECT(RemapMonitorSetting(2, three, three).setting == 2 && !RemapMonitorSetting(2, three, three).changed);
  MonitorRemap moved = RemapMonitorSetting(2, three, {left, main, right});
  EXPECT(moved.setting == 1 && moved.changed && !moved.lost);
  MonitorInfo new_primary = left;
  new_primary.primary = true;
  MonitorInfo old_primary = main;
  old_primary.primary = false;
  moved = RemapMonitorSetting(1, three, {new_primary, old_primary, right});
  EXPECT(moved.setting == 2 && moved.changed && !moved.lost);
  MonitorInfo rearranged = left;
  rearranged.left = 1920;
  rearranged.top = 0;
  EXPECT(RemapMonitorSetting(2, three, {main, rearranged, right}).setting == 2);

  std::printf("resolution, DPI and work area changes keep the same display\n");
  MonitorInfo resized = left;
  resized.width = 3840;
  resized.height = 2160;
  MonitorInfo scaled = left;
  scaled.scale = 1.5f;
  scaled.work_height = 1000;
  for (const MonitorInfo& changed : {resized, scaled}) {
    const MonitorRemap same = RemapMonitorSetting(2, three, {main, changed, right});
    EXPECT(same.setting == 2 && !same.changed && !same.lost);
  }
  EXPECT(!DisplaysAddedOrRemoved(three, {main, scaled, right}) && !DisplaysAddedOrRemoved(three, {left, right, main}));

  std::printf("a disconnected display falls back to Default and says so\n");
  MonitorRemap lost = RemapMonitorSetting(2, three, {main, right});
  EXPECT(lost.setting == 0 && lost.changed && lost.lost);
  // Already past the end, the game treats it as the primary display: the number is kept for when it returns.
  lost = RemapMonitorSetting(3, three, {main, left});
  EXPECT(lost.setting == 3 && !lost.changed && lost.lost);
  EXPECT(RemapMonitorSetting(0, three, {main}).setting == 0 && !RemapMonitorSetting(0, three, {main}).lost);
  EXPECT(!RemapMonitorSetting(5, three, {main}).changed);
  EXPECT(DisplaysAddedOrRemoved(three, {main, right}) && DisplaysAddedOrRemoved({main}, {main, left}));
  EXPECT(DisplaysAddedOrRemoved({main, left}, {main, Display("\\\\.\\DISPLAY9", -2560, -300, 2560, 1440)}));

  std::printf("identical displays sharing a name are told apart by position\n");
  const MonitorInfo a = Display("DELL U2720Q", 0, 0, 3840, 2160, true);
  const MonitorInfo b = Display("DELL U2720Q", 3840, 0, 3840, 2160);
  EXPECT(RemapMonitorSetting(2, {a, b}, {b, a}).setting == 1);
  EXPECT(RemapMonitorSetting(2, {a, b}, {a}).lost);
  MonitorInfo b_scaled = b;
  b_scaled.scale = 2.0f;
  EXPECT(RemapMonitorSetting(2, {a, b}, {a, b_scaled}).setting == 2);
  // Without device names (an old list), the rectangle alone identifies the display.
  MonitorInfo unnamed = left;
  unnamed.device.clear();
  EXPECT(FindSameMonitor(unnamed, {main, left}) == size_t(1));

  std::printf("the launcher follows runtime display events without polling each frame\n");
  const std::string sdk = SdkSource("src/ui/windowed_app_context_sdl.cpp");
  EXPECT(Has(sdk, "if (event.type >= SDL_EVENT_DISPLAY_FIRST && event.type <= SDL_EVENT_DISPLAY_LAST) {\n"
                  "    g_display_configuration_generation.fetch_add(1, std::memory_order_release);"));
  EXPECT(Has(SdkSource("include/rex/ui/display_configuration.h"), "uint64_t DisplayConfigurationGeneration();"));
  const fs::path patches = fs::path(IM2_REPO_ROOT) / "patches/rexglue-sdk";
  const std::string patch = test_isolation::ReadText(patches / "0190-display-configuration-generation.patch");
  EXPECT(Has(patch, "+uint64_t DisplayConfigurationGeneration()") && !Has(patch, "+#include <atomic>"));
  EXPECT(Has(test_isolation::ReadText(patches / "patches.txt"),
             "0190-display-configuration-generation.patch       windows,linux  rexruntime"));
  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view watch_body = Between(launcher, "void WatchDisplays() {", "\n  }\n");
  EXPECT(Has(watch_body, "if (!display_watch_.Changed(rex::ui::DisplayConfigurationGeneration())) {\n      return;"));
  EXPECT(watch_body.find("return;") < watch_body.find("ListMonitors()"));
  EXPECT(Has(watch_body, "if (DisplaysAddedOrRemoved(monitors_, monitors)) {\n      GraphicsAdapters().Invalidate();"));
  // Shown and left unsaved, like any other change on the page: Save or Play writes it.
  EXPECT(Has(watch_body, "settings_.SetInt(\"monitor\", remap.setting);") && !Has(watch_body, "SaveNow") &&
         Has(watch_body, "launcher_->SetStatus("));
  EXPECT(Has(Between(launcher, "void OnDraw(ImGuiIO& io) override {", "TrackPlacement();"), "WatchDisplays();"));
  // The launcher window's own moves only touch the launcher keys, never the game's monitor.
  EXPECT(!Has(Between(launcher, "void TrackPlacement() {", "\n  }\n"), "\"monitor\""));
  EXPECT(Has(Source("src/localization/pt_br_ui_text.cpp"),
             "The chosen display was disconnected. The game will open on the primary display.\tA tela escolhida"));
  const std::string platform = Source("src/platform.cpp");
  EXPECT(Has(platform, "found.device = Utf8(std::filesystem::path(info.szDevice));"));
}

void TestDpi() {
  std::printf("100%%, 150%% and 225%%: one conversion between logical and physical pixels\n");
  for (const float scale : {1.0f, 1.5f, 2.25f}) {
    const int physical = ScaleLogicalToPhysical(32, scale);
    EXPECT(physical == int(std::lround(32 * scale)));
    EXPECT(ScalePhysicalToLogical(physical, scale) == 32);
    const DpiWindowSize fit = FitWindowToWorkArea(1280, 720, 1920, 1040, scale, 0.9);
    EXPECT(ScaleLogicalToPhysical(fit.width, scale) <= 1920 && ScaleLogicalToPhysical(fit.height, scale) <= 1040);
  }
  EXPECT(DpiScaleFromDpi(144) == 1.5f && DpiScaleFromDpi(216) == 2.25f && DpiScaleFromDpi(0) == 1.0f);
  EXPECT(ValidDpiScale(-1.0f) == 1.0f);
  const std::string manifest = Source("packaging/windows/iron_man_2.manifest");
  EXPECT(Has(manifest, ">PerMonitorV2</dpiAwareness>") && Has(manifest, ">true/pm</dpiAware>"));
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(Between(launcher, "void UpdateLauncherFonts(", "\n}\n"), "if (std::abs(density - g_font_density) < 0.001f) {\n    return;"));
  EXPECT(Has(Between(launcher, "ImTextureID PageIconTexture(", "\n  }\n"), "if (!slot.tried) {"));
}

void TestF11() {
  std::printf("F11: request, landing, timeout and restore bounds\n");
  FullscreenGate gate;
  EXPECT(gate.Update(false, 0.0).observe);
  gate.Request(true);
  EXPECT(gate.Pending());
  FullscreenGate::Step step = gate.Update(false, 1.0);
  EXPECT(!step.observe && !step.restore);
  step = gate.Update(true, 1.1);
  EXPECT(!gate.Pending() && !step.observe && !step.restore);
  EXPECT(!gate.Update(true, 1.2).observe);
  gate.Request(false);
  step = gate.Update(false, 2.0);
  EXPECT(step.restore && !gate.Pending());
  gate.Request(true);
  gate.Update(false, 3.0);
  step = gate.Update(false, 3.0 + FullscreenGate::kTimeoutSeconds);
  EXPECT(!gate.Pending() && step.observe);

  LauncherFullscreenPreference preference(false);
  preference.UserSet(true);
  EXPECT(preference.wanted());
  EXPECT(LauncherFullscreenValues(true).at(kLauncherFullscreenKey) == "true");

  std::printf("F11 belongs to the launcher while it is open, without key repeat or during Play\n");
  const std::string host = Source("src/window_host.cpp");
  EXPECT(Has(host, "e.virtual_key() == rex::ui::VirtualKey::kF11 && !g_launcher_handles_f11"));
  EXPECT(Has(Between(host, "void DetachWindowHost() {", "\n}\n"), "g_launcher_handles_f11 = false;"));
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(launcher, "if (!starting_ && ImGui::IsKeyPressed(ImGuiKey_F11, false) && !fullscreen_gate_.Pending())"));
  EXPECT(Has(Between(launcher, "LauncherDialog(rex::ui::ImGuiDrawer* drawer", "~LauncherDialog()"),
             "SetLauncherHandlesF11(true);"));
  EXPECT(Has(Between(launcher, "void ToggleLauncherFullscreen() {", "\n  }\n"), "fullscreen_pref_.UserSet(fullscreen);"));
}

void TestController() {
  std::printf("controller polling stays on the runtime's SDL and stops without focus\n");
  const std::string gamepad = Source("src/imgui_gamepad.cpp");
  for (const char* banned : {"SDL_InitSubSystem", "SDL_PollEvent", "std::thread", "detach()"}) {
    EXPECT(!Has(gamepad, banned));
  }
  EXPECT(Has(gamepad, "GetRuntimeSdl()"));
  const std::string host = Source("src/window_host.cpp");
  const std::string_view activity = Between(host, "void OnControllerActivity(", "\n}\n");
  EXPECT(Has(activity, "!g_input_focus.accepted()") && Has(activity, "WakeForInput();"));
  EXPECT(Has(Between(host, "void WakeForInput() {", "\n}\n"), "g_wake_on_input.exchange(false"));
}

void TestLifecycle() {
  std::printf("a failed relaunch keeps the launcher; a relaunch is a clean exit\n");
  EXPECT(!RelaunchSession([] { return false; }));
  EXPECT(GlobalLifecycle().exit_classification() == ExitClassification::kUnknown);
  int started = 0;
  EXPECT(RelaunchSession([&] {
    ++started;
    return true;
  }));
  EXPECT(started == 1);
  EXPECT(GlobalLifecycle().exit_classification() == ExitClassification::kSettingsRelaunch);
  EXPECT(IsNormalExit(GlobalLifecycle().exit_classification()));
  RequestExit(ExitClassification::kLauncherQuit);
  EXPECT(GlobalLifecycle().exit_classification() == ExitClassification::kSettingsRelaunch);
  EXPECT(!IsFailureExit(ExitClassification::kSettingsRelaunch) && !IsFailureExit(ExitClassification::kUpdaterRestart));

  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view request = Between(launcher, "void RequestPlay() {", "\n  }\n");
  EXPECT(Has(request, "if (starting_ ||") && request.find("launcher_->Save()") < request.find("starting_ = true;"));
  EXPECT(Has(Between(launcher, "void StartGame() {", "\n  }\n"), "starting_ = false;"));

  const std::string platform = Source("src/platform.cpp");
  const std::string_view relaunch = Between(platform, "bool RelaunchSelf(std::wstring_view extra_args) {", "\n}\n");
  EXPECT(Has(relaunch, "startup.wShowWindow = SW_SHOWNORMAL;") &&
         Has(relaunch, "AllowSetForegroundWindow(process.dwProcessId)"));
  EXPECT(relaunch.find("CancelSessionLogHandoff();") < relaunch.find("AllowSetForegroundWindow"));
  const std::string host = Source("src/launcher_host.cpp");
  const std::string_view restart = Between(host, "callbacks.restart = [this] {", "};");
  EXPECT(Has(restart, "if (!RelaunchSession(") && Has(restart, "return false;"));
}

struct Counted {
  explicit Counted(int& count) : count(count) {}
  ~Counted() { ++count; }
  int& count;
};

void TestResourceLifetime() {
  std::printf("dialog textures outlive the frame that drew them and are released once, after it\n");
  std::vector<std::function<void()>> ui_queue;
  bool loop_running = true;
  DeferredRelease release([&](std::function<void()> call) {
    if (!loop_running) {
      return false;
    }
    ui_queue.push_back(std::move(call));
    return true;
  });
  int destroyed = 0;
  // The dialog's destructor runs inside its last frame: nothing may go before that frame is rendered.
  release.Add(std::make_unique<Counted>(destroyed));
  release.Add(std::make_unique<Counted>(destroyed));
  release.Add(std::unique_ptr<Counted>());
  EXPECT(destroyed == 0 && release.pending() == 2 && ui_queue.size() == 1);
  release.Add(std::make_unique<Counted>(destroyed));
  EXPECT(ui_queue.size() == 1);  // one posted release for the whole frame
  std::vector<std::function<void()>> frame_done = std::move(ui_queue);
  ui_queue.clear();
  for (auto& call : frame_done) {
    call();
  }
  EXPECT(destroyed == 3 && release.pending() == 0);
  release.ReleaseNow();
  EXPECT(destroyed == 3);  // exactly once
  release.Add(std::make_unique<Counted>(destroyed));
  EXPECT(ui_queue.size() == 1);
  ui_queue.front()();
  EXPECT(destroyed == 4);

  std::printf("without a UI loop the resources wait, bounded, and the host releases them at shutdown\n");
  loop_running = false;
  ui_queue.clear();
  release.Add(std::make_unique<Counted>(destroyed));
  release.Add(std::make_unique<Counted>(destroyed));
  EXPECT(destroyed == 4 && release.pending() == 2 && ui_queue.empty());
  release.ReleaseNow();
  EXPECT(destroyed == 6 && release.pending() == 0);
  {
    DeferredRelease no_loop(nullptr);
    no_loop.Add(std::make_unique<Counted>(destroyed));
    EXPECT(destroyed == 6 && no_loop.pending() == 1);
  }
  EXPECT(destroyed == 7);  // nothing is lost when the owner goes

  std::printf("icon textures for sizes no longer drawn are released\n");
  RecentSizes sizes(4);
  EXPECT(!sizes.Use(32) && !sizes.Use(32) && !sizes.Use(48) && !sizes.Use(64) && !sizes.Use(72));
  EXPECT(!sizes.Use(32));  // in use again: moves to the front, nothing drops
  const auto dropped = sizes.Use(96);
  EXPECT(dropped && *dropped == 48 && sizes.size() == 4);
  for (int scale = 0; scale < 100; ++scale) {
    sizes.Use(16 + scale);
  }
  EXPECT(sizes.size() == 4);

  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view destructor = Between(launcher, "~LauncherDialog() override {", "\n  }\n");
  for (const char* member : {"header_art_", "sponsor_icon_", "slot.texture", "achievements_"}) {
    EXPECT(Has(destructor, std::string("resources.Add(std::move(") + member + "))"));
  }
  EXPECT(!Has(launcher, "RetainUntilExit") && !Has(Source("src/retained_resources.h"), "RetainUntilExit"));
  const std::string_view icon = Between(launcher, "ImTextureID PageIconTexture(", "\n  }\n");
  EXPECT(Has(icon, "page_icon_sizes_.Use(physical_pixels)") &&
         Has(icon, "LauncherResources().Add(std::move(it->second.texture));"));
  const std::string host = Source("src/window_host.cpp");
  const std::string_view resources = Between(host, "DeferredRelease& LauncherResources() {", "\n}\n");
  EXPECT(Has(resources, "static auto* resources = new DeferredRelease(") &&
         Has(resources, "g_app_context->CallInUIThreadDeferred(std::move(release))"));
  const std::string launcher_host = Source("src/launcher_host.cpp");
  const std::string_view shutdown = Between(launcher_host, "void OnShutdown() override {", "\n  }\n");
  EXPECT(shutdown.find("GraphicsAdapters().Shutdown();") < shutdown.find("DetachWindowHost();"));
  EXPECT(shutdown.find("LauncherResources().ReleaseNow();") < shutdown.find("DetachWindowHost();"));

  std::printf("the immediate drawers keep a destroyed texture until the GPU is done with it\n");
  const std::string d3d12 = SdkSource("src/ui/d3d12/d3d12_immediate_drawer.cpp");
  EXPECT(Has(d3d12, "textures_deleted_.emplace_back(resource, last_usage_submission_index);"));
  const std::string vulkan = SdkSource("src/ui/vulkan/vulkan_immediate_drawer.cpp");
  EXPECT(Has(vulkan, "textures_deleted_.emplace_back("));

  std::printf("the in-game achievement overlays open only with a running game and close before the window goes\n");
  for (const char* file : {"src/launcher.cpp", "src/window_host.cpp"}) {
    const std::string text = Source(file);
    EXPECT(!Has(text, "AchievementToast(") && !Has(text, "AchievementsOverlay("));
  }
  const std::string_view open = Between(launcher_host, "void OpenAchievements() {", "\n  }\n");
  EXPECT(Has(open, "ModalDialog::AnyOpen()") && Has(open, "!runtime()->kernel_state()") &&
         Has(open, "[this] { achievements_ = nullptr; }"));
  EXPECT(shutdown.find("CloseAchievements();") < shutdown.find("DetachWindowHost();"));
  EXPECT(shutdown.find("ModalDialog::DetachEscapeKey();") < shutdown.find("DetachWindowHost();"));
  EXPECT(!Has(launcher_host, "\"bind_achievements\"") && !Has(launcher_host, "OnPostLoadXexImage"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  test_isolation::ClearSessionLogEnvironment();
  TestFramePacing();
  TestLoopDiagnostics();
  TestPresenterIntegration();
  TestFirstPresentShow();
  TestGraphicsDetection();
  TestGraphicsFailure();
  TestWindowPlacement();
  TestDisplayChanges();
  TestDpi();
  TestF11();
  TestController();
  TestLifecycle();
  TestResourceLifetime();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
