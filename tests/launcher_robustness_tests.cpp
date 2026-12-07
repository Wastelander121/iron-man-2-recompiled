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

#include "display_changes.h"
#include "dpi.h"
#include "graphics_adapters.h"
#include "graphics_detection.h"
#include "graphics_failure.h"
#include "launcher_frame_rate.h"
#include "launcher_pacing.h"
#include "launcher_startup.h"
#include "lifecycle.h"
#include "play_gate.h"
#include "relaunch_command.h"
#include "retained_resources.h"
#include "session_lifecycle.h"
#if defined(IM2_ROBUSTNESS_LAUNCHER)
#include "settings.h"
#endif
#include "test_isolation.h"
#include "update_restart_arguments.h"
#include "window_placement.h"
#include "window_settings.h"

namespace fs = std::filesystem;
using namespace iron_man_2;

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

constexpr int64_t kFrame60 = kLauncherFrameNs;

void TestFramePacing() {
  std::printf("60 Hz launcher pacing on 60-360 Hz displays\n");
  for (const int display_hz : {60, 120, 144, 165, 240, 360}) {
    LauncherFramePacer pacer;
    const int64_t step_ns = kLauncherNsPerSecond / display_hz;
    int draws = 0;
    for (int64_t t = 0; t < kLauncherNsPerSecond; t += step_ns) {
      const LauncherFrameWait wait = pacer.Next(t);
      if (wait.draw) {
        ++draws;
      } else {
        EXPECT(wait.wait_ns > 0 && wait.wait_ns <= kFrame60);
      }
    }
    EXPECT(draws >= 58 && draws <= 61);
  }

  std::printf("absolute deadlines without drift\n");
  LauncherFramePacer drift;
  int64_t now = 1'000 * kLauncherNsPerSecond;
  EXPECT(drift.Next(now).draw);
  int64_t draws = 0;
  for (int i = 0; i < 100'000; ++i) {
    now += kFrame60 / 4;
    const LauncherFrameWait wait = drift.Next(now);
    draws += wait.draw ? 1 : 0;
    EXPECT(wait.draw || (wait.wait_ns > 0 && wait.wait_ns <= kFrame60));
  }
  EXPECT(draws >= 24'990 && draws <= 25'010);

  std::printf("stalls of 100, 250 and 500 ms recover without a burst\n");
  for (const int64_t stall : {100 * kLauncherNsPerMs, 250 * kLauncherNsPerMs, 500 * kLauncherNsPerMs}) {
    LauncherFramePacer stalled;
    EXPECT(stalled.Next(0).draw);
    const int64_t resumed = stall;
    EXPECT(stalled.Next(resumed).draw);
    const LauncherFrameWait after = stalled.Next(resumed + kLauncherNsPerMs);
    EXPECT(!after.draw && after.wait_ns >= kFrame60 - 2 * kLauncherNsPerMs);
  }
  LauncherFramePacer five_seconds;
  EXPECT(five_seconds.Next(0).draw && !five_seconds.Next(5 * kLauncherNsPerMs).draw);
  EXPECT(five_seconds.Next(5 * kLauncherNsPerSecond).draw);
  EXPECT(!five_seconds.Next(5 * kLauncherNsPerSecond + kLauncherNsPerMs).draw);

  std::printf("clock steps, wake-up and shutdown\n");
  LauncherFramePacer stepped;
  EXPECT(stepped.Next(10 * kLauncherNsPerSecond).draw);
  EXPECT(stepped.Next(2 * kLauncherNsPerSecond).draw);
  const LauncherFrameWait back = stepped.Next(2 * kLauncherNsPerSecond + 5 * kLauncherNsPerMs);
  EXPECT(!back.draw && back.wait_ns <= kFrame60);
  LauncherFramePacer woken;
  EXPECT(woken.Next(0).draw && !woken.Next(2 * kLauncherNsPerMs).draw);
  woken.WakeUp();
  EXPECT(woken.Next(3 * kLauncherNsPerMs).draw && !woken.Next(4 * kLauncherNsPerMs).draw);
  woken.RequestShutdown();
  EXPECT(woken.Next(5 * kLauncherNsPerMs).draw && woken.shutdown_requested());
  woken.Reset();
  EXPECT(!woken.shutdown_requested() && woken.Next(6 * kLauncherNsPerMs).draw);

  std::printf("minimized and occluded windows build nothing and poll slowly\n");
  const auto visible = EvaluateLauncherIdle({true, false, false, true, false, false});
  EXPECT(visible.build_ui && visible.present && visible.poll_controllers && visible.frame_interval_ns == kFrame60);
  const auto unfocused = EvaluateLauncherIdle({true, false, false, false, false, false});
  EXPECT(unfocused.build_ui && unfocused.present && !unfocused.poll_controllers && unfocused.poll_background);
  const auto minimized = EvaluateLauncherIdle({true, true, false, false, true, false});
  EXPECT(!minimized.build_ui && !minimized.present && !minimized.poll_controllers && minimized.poll_background);
  EXPECT(minimized.frame_interval_ns == kLauncherMinimizedIntervalNs);
  const auto occluded = EvaluateLauncherIdle({true, false, true, false, false, false});
  EXPECT(!occluded.build_ui && !occluded.present && occluded.frame_interval_ns == kLauncherOccludedIntervalNs);
  const auto shutdown = EvaluateLauncherIdle({true, true, false, false, true, true});
  EXPECT(!shutdown.build_ui && !shutdown.present && shutdown.frame_interval_ns == 0);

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
  LauncherLoopMonitor monitor;
  int64_t now = 0;
  int64_t cpu = 0;
  int lines = 0;
  std::optional<LauncherLoopSample> first;
  for (int frame = 0; frame < 60 * 60; ++frame) {
    now += kFrame60;
    cpu += 2 * kLauncherNsPerMs;
    monitor.RecordWait(3 * kLauncherNsPerMs);
    const auto sample =
        monitor.RecordFrame(now, {kLauncherNsPerMs, kLauncherNsPerMs / 2, 4 * kLauncherNsPerMs}, cpu);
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
    EXPECT(first->total.build_ns == first->frames * kLauncherNsPerMs);
    EXPECT(first->total.submit_ns == first->frames * (kLauncherNsPerMs / 2));
    EXPECT(first->total.present_ns == first->frames * 4 * kLauncherNsPerMs);
    EXPECT(first->ui_thread_cpu_pct == 12);
    EXPECT(first->wait_ns > 0 && first->wait_ns < first->elapsed_ns);
    EXPECT(!first->excessive_rate && !first->present_stall);
    const std::string line = FormatLauncherLoopSample("d3d12", *first);
    EXPECT(Has(line, "backend=d3d12") && Has(line, "avg_build_ms=1.00") && Has(line, "avg_submit_ms=0.50") &&
           Has(line, "avg_present_ms=4.00") && Has(line, "ui_cpu_pct=12"));
  }
  EXPECT(lines == 1);

  std::printf("excessive rate and present stalls are reported once\n");
  LauncherLoopMonitor fast;
  int excessive = 0;
  for (int frame = 0; frame < 240 * 60; ++frame) {
    if (const auto s = fast.RecordFrame(int64_t(frame) * kLauncherNsPerSecond / 240, {})) {
      excessive += s->excessive_rate;
    }
  }
  EXPECT(excessive == 1);
  LauncherLoopMonitor stalls;
  int stalled = 0;
  int64_t t = 0;
  for (int frame = 0; frame < 600; ++frame) {
    t += 100 * kLauncherNsPerMs;
    if (const auto s = stalls.RecordFrame(t, {0, 0, 90 * kLauncherNsPerMs})) {
      stalled += s->present_stall;
      EXPECT(s->max_present_ns == 90 * kLauncherNsPerMs);
    }
  }
  EXPECT(stalled == 1);
  LauncherLoopMonitor reset;
  EXPECT(!reset.RecordFrame(0, {}));
  reset.Reset();
  EXPECT(!reset.RecordFrame(4 * kLauncherNsPerSecond, {}));
  EXPECT(!reset.RecordFrame(7 * kLauncherNsPerSecond, {}));
  EXPECT(!reset.RecordFrame(8 * kLauncherNsPerSecond, {}));
  LauncherLoopMonitor no_cpu;
  for (int frame = 0; frame <= 11 * 60; ++frame) {
    if (const auto s = no_cpu.RecordFrame(int64_t(frame) * kFrame60, {}, -1)) {
      EXPECT(s->ui_thread_cpu_pct == -1);
    }
  }
  EXPECT(NowMonotonicNs() > 0);

  std::printf("present stall reports are rate limited and keep their context\n");
  PresentStallTracker tracker;
  const int64_t t0 = 1'000'000'000;
  EXPECT(!tracker.Observe(t0, {"launcher_interactive", "play", "d3d12", "windowed", 16 * kLauncherNsPerMs, false, false})
              .should_log);
  const auto first_stall = tracker.Observe(
      t0 + kLauncherNsPerSecond, {"launcher_interactive", "graphics", "d3d12", "windowed", 120 * kLauncherNsPerMs, false, false});
  EXPECT(first_stall.should_log && Has(first_stall.line, "backend=d3d12") && Has(first_stall.line, "page=graphics"));
  EXPECT(!tracker.Observe(t0 + 2 * kLauncherNsPerSecond,
                          {"launcher_interactive", "graphics", "d3d12", "windowed", 120 * kLauncherNsPerMs, false, false})
              .should_log);
  EXPECT(tracker.suppressed_count() == 1);
  EXPECT(!tracker.Observe(t0 + 20 * kLauncherNsPerSecond,
                          {"launcher_interactive", "display", "d3d12", "windowed", 150 * kLauncherNsPerMs, true, false})
              .should_log);
  const auto loss = tracker.Observe(t0 + 2 * kLauncherNsPerSecond + kLauncherNsPerMs,
                                    {"launcher_interactive", "play", "d3d12", "windowed", 10 * kLauncherNsPerMs, false, true});
  EXPECT(loss.should_log && Has(loss.line, "device_lost=1") && loss.suppressed_since_last == 1);
}

void TestPresenterIntegration() {
  std::printf("launcher wiring on the SDK dialog and pacing interfaces\n");
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(launcher, "class LauncherDialog final : public rex::ui::DialogBase"));
  EXPECT(Has(launcher, "LauncherFramePacer pacer_;") && Has(launcher, "LauncherLoopMonitor loop_monitor_;"));
  EXPECT(Has(launcher, "PresentStallTracker stall_tracker_;") && Has(launcher, "LauncherFrameRate frame_rate_;"));
  EXPECT(Has(launcher, "pacer_.RequestShutdown();") && Has(launcher, "pacer_.WakeUp();"));
  EXPECT(Has(launcher, "std::unique_ptr<rex::ui::IDialog> CreateLauncher(rex::ui::IUISystem& ui, LauncherPaths paths,"));
  const std::string host = Source("src/launcher_host.cpp");
  EXPECT(Has(host, "CreateLauncher("));
  EXPECT(Has(host, "SetGameInputGate(true);") && Has(host, "SetGameInputGate(false);"));
  const std::string pacing = Source("src/launcher_pacing.h");
  EXPECT(Has(pacing, "inline constexpr int kLauncherTargetHz = 60;"));
  EXPECT(Has(pacing, "inline constexpr int64_t kLauncherMinimizedIntervalNs = 100 * kLauncherNsPerMs;"));
  EXPECT(Has(Source("src/launcher_frame_rate.h"), "inline constexpr int kLauncherIdleFrameRate = 20;"));
  EXPECT(Has(launcher, "graphics_(GraphicsAdapters().Poll())") && !Has(launcher, "CachedGraphicsAdapters"));
}

void TestFirstPresentShow() {
  std::printf("the window stays hidden until its first presented frame\n");
  WindowRevealController reveal;
  reveal.Begin(1'000'000'000);
  EXPECT(!reveal.revealed() && reveal.state() == WindowRevealState::kHidden);
  reveal.OnFrameSubmitted();
  EXPECT(reveal.state() == WindowRevealState::kFirstFrameSubmitted);
  EXPECT(reveal.OnFramePresented() && reveal.revealed());
  EXPECT(!reveal.OnFramePresented());

  std::printf("a renderer that never presents still reveals the window after the timeout\n");
  WindowRevealController timeout;
  timeout.Begin(1'000'000'000);
  EXPECT(!timeout.CheckTimeout(2'000'000'000));
  EXPECT(timeout.CheckTimeout(1'000'000'000 + WindowRevealController::kRevealSafetyTimeoutNs));
  EXPECT(timeout.revealed() && timeout.timed_out());
  EXPECT(!timeout.CheckTimeout(INT64_MAX));

  WindowRevealController failed;
  failed.Begin(0);
  failed.OnFailure();
  EXPECT(!failed.CheckTimeout(10 * kLauncherNsPerSecond) && !failed.revealed());

  std::printf("startup stages record the last good stage and the failure\n");
  StartupStageTracker stages;
  stages.Start(100 * kLauncherNsPerMs);
  stages.Mark(StartupStage::kSettingsReady, 120 * kLauncherNsPerMs);
  stages.Mark(StartupStage::kWindowCreated, 150 * kLauncherNsPerMs);
  stages.Fail(StartupStage::kRendererInitStarted, 200 * kLauncherNsPerMs, "device init failed");
  EXPECT(stages.last_successful_stage() == StartupStage::kWindowCreated);
  EXPECT(stages.failed_stage() == StartupStage::kRendererInitStarted);
  EXPECT(stages.Record(StartupStage::kWindowCreated).elapsed_ms == 50);

  std::printf("the hidden window gets its final size before the first frame\n");
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(launcher, "PlaceHiddenWindow(window, PlanPreShow(SavedLauncherPlacement(), WorkAreas()));"));
  const std::string platform = Source("src/platform.cpp");
  const std::string_view hidden =
      Between(platform, "void PlaceHiddenWindow(void* native_handle, const PreShowPlan& plan) {", "\n}\n");
  EXPECT(Has(hidden, "IsWindowVisible(window) || !plan.Needed()") && Has(hidden, "AdjustWindowRectExForDpi(") &&
         Has(hidden, "MaximizedWindowRect(") && Has(hidden, "g_created = Rect{"));
  EXPECT(Has(platform, "void PlaceHiddenWindow(void*, const PreShowPlan&) {}"));

  std::printf("a maximized window's rectangle on primary and negative-coordinate displays\n");
  EXPECT(MaximizedWindowRect({0, 0, 1920, 1040}, {-8, -31, 1928, 1048}) == (Rect{-8, -8, 1928, 1048}));
  EXPECT(MaximizedWindowRect({-2560, -300, 0, 1100}, {-2568, -331, 8, 1108}) == (Rect{-2568, -308, 8, 1108}));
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
  EXPECT(Has(Between(host, "rex::Result<void> OnInit() override {", "\n  }\n"), "GraphicsAdapters().Start();"));
  EXPECT(Has(Between(host, "void OnShutdown() override {", "\n  }\n"), "GraphicsAdapters().Shutdown();"));
  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view poll = Between(launcher, "void PollGraphics() {", "\n  }\n");
  EXPECT(Has(poll, "GraphicsProbeDue(++frames_shown_,") && Has(poll, "GraphicsAdapters().Start();") &&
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
  const std::string_view setup = Between(host, "rex::Result<void> OnInit() override {", "\n  }\n");
  EXPECT(Has(setup, "RunLauncherWithoutGraphics(") && Has(setup, "return std::unexpected("));
  EXPECT(!Has(setup, "Relaunch"));
  EXPECT(!Has(setup, "ReplaceSavedValue") && !Has(setup, "SaveNow"));
  const std::string platform = Source("src/platform.cpp");
  EXPECT(Has(platform, "info.failure_text.empty() ? text : info.failure_text"));
  // The reset is offered only when a card was saved, and only a Yes the player picks (No is the default) runs it.
  EXPECT(Has(host, "if (!Settings().graphics_adapter.Get().empty()) {") &&
         Has(host, "return ResetGraphicsCardChoice(file);"));
  EXPECT(Has(platform, "MB_ICONERROR | MB_YESNO | MB_DEFBUTTON2) == IDYES) {\n    info.reset_graphics_card();"));
  EXPECT(Has(platform, "SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, \"No\"}"));
  const std::string settings_source = Source("src/settings.cpp");
  const std::string_view reset = Between(settings_source, "bool ResetGraphicsCardChoice(", "\n}\n");
  EXPECT(Has(reset, "file.Set(StoredName(kGraphicsAdapterSetting), TomlString(\"\"));") && !Has(reset, "remove(") &&
         !Has(reset, "ResetToDefault"));
#if defined(IM2_ROBUSTNESS_LAUNCHER)
  std::printf("the reset clears only the saved card in a real settings file\n");
  {
    test_isolation::IsolatedTempDir temp("im2-launcher-robustness");
    EXPECT(temp.ok());
    const fs::path file = temp.Child("user_data/iron_man_2_settings.toml");
    const std::string original =
        "# player settings\n"
        "iron_man_2.graphics_adapter = \"4318:8193:0:0:Card 1\"\n"
        "iron_man_2_future_setting = 7\n"
        "monitor = 2\n";
    EXPECT(test_isolation::WriteText(temp, file, original));
    EXPECT(ResetGraphicsCardChoice(file));
    const std::string after = test_isolation::ReadText(file);
    EXPECT(Has(after, "iron_man_2.graphics_adapter = \"\"") && !Has(after, "Card 1"));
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
  const std::string event_watch = Source("src/display_configuration.cpp");
  EXPECT(Has(event_watch, "type >= SDL_EVENT_DISPLAY_FIRST && type <= SDL_EVENT_DISPLAY_LAST") &&
         Has(event_watch, "g_generation.fetch_add(1, std::memory_order_relaxed);"));
  EXPECT(Has(event_watch, "SDL_AddEventWatch(OnEvent, nullptr);") && Has(event_watch, "SDL_RemoveEventWatch(OnEvent, nullptr);"));
  EXPECT(Has(Source("src/display_configuration.h"), "uint64_t DisplayConfigurationGeneration();"));
  const std::string launcher_host_source = Source("src/launcher_host.cpp");
  EXPECT(Has(Between(launcher_host_source, "rex::Result<void> OnInit() override {", "\n  }\n"),
             "StartDisplayConfigurationWatch();"));
  EXPECT(Has(Between(launcher_host_source, "void OnShutdown() override {", "\n  }\n"),
             "StopDisplayConfigurationWatch();"));
  const std::string launcher = Source("src/launcher.cpp");
  const std::string_view watch_body = Between(launcher, "void WatchDisplays() {", "\n  }\n");
  EXPECT(Has(watch_body, "if (!display_watch_.Changed(DisplayConfigurationGeneration())) {\n      return;"));
  EXPECT(watch_body.find("return;") < watch_body.find("ListMonitors()"));
  EXPECT(Has(watch_body, "if (DisplaysAddedOrRemoved(monitors_, monitors)) {\n      GraphicsAdapters().Invalidate();"));
  // Shown and left unsaved, like any other change on the page: Save or Play writes it.
  EXPECT(Has(watch_body, "settings_.SetInt(\"monitor\", remap.setting);") && !Has(watch_body, "SaveNow") &&
         Has(watch_body, "launcher_->SetStatus("));
  EXPECT(Has(Between(launcher, "void DrawLauncherFrame(ImGuiIO& io) {", "\n  }\n"), "WatchDisplays();"));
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
  EXPECT(Has(host, "e.key == rex::VirtualKey::kF11 && !g_launcher_handles_f11.load(std::memory_order_relaxed)"));
  EXPECT(Has(Between(host, "void DetachWindowHost() {", "\n}\n"),
             "g_launcher_handles_f11.store(false, std::memory_order_relaxed);"));
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(launcher, "if (!starting_ && ImGui::IsKeyPressed(ImGuiKey_F11, false) && !fullscreen_gate_.Pending())"));
  EXPECT(Has(Between(launcher, "class LauncherDialog final", "~LauncherDialog() override {"), "SetLauncherHandlesF11(true);"));
  EXPECT(Has(Between(launcher, "~LauncherDialog() override {", "\n  }\n"), "SetLauncherHandlesF11(false);"));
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
  const std::string_view activity = Between(host, "void HandleControllerActivity(", "\n  }\n");
  EXPECT(Has(activity, "synthetic || !g_input_focus.accepted()") && Has(activity, "ui->PostTask("));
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
  const std::string_view close = Between(launcher, "void CloseLauncher(ImGuiIO& io) {", "\n  }\n");
  for (const char* member : {"header_tex_.reset();", "sponsor_tex_.reset();", "page_icons_.clear();", "graveyard_.clear();",
                             "achievements_.reset();"}) {
    EXPECT(Has(close, member));
  }
  EXPECT(Has(Between(launcher, "bool Draw(ImGuiIO& io) override {", "\n  }\n"), "graveyard_.clear();"));
  EXPECT(!Has(launcher, "RetainUntilExit") && !Has(Source("src/retained_resources.h"), "RetainUntilExit"));
  const std::string_view icon = Between(launcher, "ImTextureID PageIconTexture(", "\n  }\n");
  EXPECT(Has(icon, "page_icon_sizes_.Use(physical_pixels)") && Has(icon, "graveyard_.push_back(std::move(it->second.texture));"));
  const std::string texture = Source("src/ui_texture.cpp");
  EXPECT(Has(texture, "ImGui::RegisterUserTexture(&texture->data_);") && Has(texture, "ImGui::UnregisterUserTexture(&data_);"));
  const std::string launcher_host = Source("src/launcher_host.cpp");
  const std::string_view shutdown = Between(launcher_host, "void OnShutdown() override {", "\n  }\n");
  EXPECT(shutdown.find("GraphicsAdapters().Shutdown();") < shutdown.find("DetachWindowHost();"));
  EXPECT(shutdown.find("TeardownTitleUi();") < shutdown.find("DetachWindowHost();"));

  std::printf("the in-game achievement overlays open only with a running game and close before the window goes\n");
  for (const char* file : {"src/launcher.cpp", "src/window_host.cpp"}) {
    const std::string text = Source(file);
    EXPECT(!Has(text, "AchievementToast(") && !Has(text, "AchievementsOverlay("));
  }
  const std::string_view open = Between(launcher_host, "void OpenAchievements() {", "\n  }\n");
  EXPECT(Has(open, "ModalDialog::AnyOpen()") && Has(open, "!GetTitleRuntime().IsLoaded()") &&
         Has(open, "achievements_ = nullptr;"));
  EXPECT(Has(Between(launcher_host, "void TeardownTitleUi() {", "\n  }\n"), "achievements_->RequestClose();"));
  EXPECT(shutdown.find("ModalDialog::DetachEscapeKey();") < shutdown.find("DetachWindowHost();"));
  EXPECT(!Has(launcher_host, "\"bind_achievements\"") && !Has(launcher_host, "OnPostLoadXexImage"));
}

void TestRelaunchCommandAndOverlayPacing() {
  std::printf("relaunch command line strips duplicate/legacy flags across repeated relaunches and bounds loops\n");
  // Windows command line construction: strips legacy/canonical/negated/two-token transient flags, preserves unrelated
  // quoted args, and appends canonical skip_launcher + relaunch_attempt without accumulation.
  const std::wstring first = BuildWindowsRelaunchCommandLine(
      L"\"C:\\Games\\Iron Man 2\\iron_man_2.exe\" --user_data_root \"C:\\My Data\\IM2\" --iron_man_2_skip_launcher=true",
      FormatRelaunchExtraWideArgs(1));
  EXPECT(first.find(L"\"C:\\Games\\Iron Man 2\\iron_man_2.exe\"") == 0);
  EXPECT(first.find(L"--user_data_root") != std::wstring::npos);
  EXPECT(first.find(L"\"C:\\My Data\\IM2\"") != std::wstring::npos);
  EXPECT(first.find(L"iron_man_2_skip_launcher") == std::wstring::npos);
  EXPECT(first.find(L"--iron_man_2.skip_launcher=true") != std::wstring::npos);
  EXPECT(first.find(L"--iron_man_2.relaunch_attempt=1") != std::wstring::npos);

  // Repeated relaunches must never accumulate flags even when prior runs had duplicates or two-token forms.
  const std::wstring second = BuildWindowsRelaunchCommandLine(
      first + L" --iron_man_2.skip_launcher true --iron_man_2.relaunch_attempt 1 --no-iron_man_2_skip_launcher",
      FormatRelaunchExtraWideArgs(2));
  const auto count_occurrences = [](std::wstring_view haystack, std::wstring_view needle) {
    int n = 0;
    for (size_t pos = 0; (pos = haystack.find(needle, pos)) != std::wstring_view::npos; pos += needle.size()) {
      ++n;
    }
    return n;
  };
  EXPECT(count_occurrences(second, L"skip_launcher") == 1);
  EXPECT(count_occurrences(second, L"relaunch_attempt") == 1);
  EXPECT(second.find(L"--iron_man_2.skip_launcher=true") != std::wstring::npos);
  EXPECT(second.find(L"--iron_man_2.relaunch_attempt=2") != std::wstring::npos);

  // Linux argv relaunch command strips prior transient flags across repeated relaunches too.
  const std::vector<std::string> linux_argv = {"/opt/im2/iron_man_2", "--user_data_root=/tmp/im2",
                                               "--iron_man_2_skip_launcher=true", "--iron_man_2.relaunch_attempt=1"};
  const auto linux_cmd = MakeRelaunchCommand(linux_argv, nullptr, "/opt/im2/iron_man_2",
                                             "--iron_man_2.skip_launcher=true --iron_man_2.relaunch_attempt=2");
  EXPECT(linux_cmd.has_value());
  if (linux_cmd) {
    EXPECT(linux_cmd->argv.size() == 4);
    EXPECT(linux_cmd->argv[1] == "--user_data_root=/tmp/im2");
    EXPECT(linux_cmd->argv[2] == "--iron_man_2.skip_launcher=true");
    EXPECT(linux_cmd->argv[3] == "--iron_man_2.relaunch_attempt=2");
  }

  // Update restart strips both legacy and canonical launcher/relaunch flags and emits canonical launcher=true.
  const std::vector<std::string> restart_args = UpdateRestartArguments(
      {"--user_data_root=D:\\IM2", "--iron_man_2_skip_launcher=true", "--iron_man_2.skip_launcher=true",
       "--iron_man_2.relaunch_attempt=2", "--iron_man_2_launcher=false"});
  EXPECT(restart_args.size() == 2);
  EXPECT(restart_args[0] == "--user_data_root=D:\\IM2");
  EXPECT(restart_args[1] == "--iron_man_2.launcher=true");

  // Relaunch loop guard blocks concurrent in-flight spawns, counts failed spawns toward the cap, and resets on success.
  RelaunchLoopGuard guard(0);
  EXPECT(guard.TryReserveRelaunch() && guard.attempt() == 1 && guard.in_flight());
  EXPECT(!guard.TryReserveRelaunch());  // blocked while in-flight
  guard.CancelFailedRelaunch();
  EXPECT(!guard.in_flight() && guard.attempt() == 1);
  EXPECT(guard.TryReserveRelaunch() && guard.attempt() == 2);
  guard.CancelFailedRelaunch();
  EXPECT(!guard.TryReserveRelaunch() && guard.attempt() == kMaxRelaunchAttempts);
  guard.MarkSessionSucceeded();
  EXPECT(!guard.in_flight() && guard.attempt() == 0 && guard.TryReserveRelaunch());
  RelaunchLoopGuard inherited_limit(kMaxRelaunchAttempts);
  EXPECT(!inherited_limit.TryReserveRelaunch() && inherited_limit.attempt() == kMaxRelaunchAttempts);

  // Production wiring for relaunch handoff, title launch phase transition, and overlay pacing + input wake.
  const std::string launcher = Source("src/launcher.cpp");
  EXPECT(Has(launcher, "Launcher closed, handing off to relaunched process"));
  EXPECT(Has(launcher, "rex::gpu::SetOverlayFrameRateLimit("));
  EXPECT(Has(launcher, "rex::gpu::WakeOverlayPresent()"));
  EXPECT(Has(launcher, "rex::gpu::GetLastOverlayFrameTiming()"));
  EXPECT(Has(launcher, "kLauncherMinimizedFrameRate"));
  EXPECT(Has(Source("src/launcher_frame_rate.h"), "inline constexpr int kLauncherMinimizedFrameRate = 4;"));
  const std::string window_host = Source("src/window_host.cpp");
  EXPECT(Has(window_host, "NotifyLauncherInputActivity();"));
  const std::string host = Source("src/launcher_host.cpp");
  EXPECT(Has(host, "ResolveLauncherCliOverrides(args_.GetAll())"));
  EXPECT(Has(host, "RememberPlayerWindow();"));
  EXPECT(Has(host, "FormatRelaunchExtraWideArgs(relaunch_guard_.attempt())"));
  EXPECT(Has(host, "Title launch: starting guest module"));
  EXPECT(Has(host, "EnterStartupPhase(StartupPhase::kRunning);"));
  const std::string platform = Source("src/platform.cpp");
  EXPECT(Has(platform, "BuildWindowsRelaunchCommandLine(GetCommandLineW(), extra_args)"));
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
  TestRelaunchCommandAndOverlayPacing();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
