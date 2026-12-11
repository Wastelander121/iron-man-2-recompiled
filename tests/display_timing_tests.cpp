// Frame pacing, presentation and display settings: the guest vblank schedule of the v0.13 GPU plugin with the
// one-vblank-per-wake patch, the D3D12 frame latency patch, the presenter fit, the launcher's VSync and window keys, the
// port's settings registry and the patch series wiring. Headless: no device, window or audio.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <gpu/overlay_pacing_policy.h>
#include <gpu/xenos/host/present_policy.h>
#include <gpu/xenos/vblank_pacing.h>
#include <rex/gpu/overlay_pacing.h>

#include "aspect_ratio.h"
#include "frame_pacing_stats.h"
#include "frame_rate.h"
#include "setting_migration.h"
#include "log_policy.h"
#include "presentation_setting.h"
#include "settings_fixture.h"
#include "test_isolation.h"
#include "ultrawide_diagnostics.h"
#include "window_settings.h"

namespace {

using namespace iron_man_2;
namespace isolation = iron_man_2::test_isolation;

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* expr, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, expr);
  }
}
#define EXPECT(cond) Expect(static_cast<bool>(cond), #cond, __LINE__)

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, std::string_view needle) {
  return text.find(needle) != std::string::npos;
}

size_t Count(const std::string& text, std::string_view needle) {
  size_t count = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

// The guest timebase the runtime reports (chrono::Clock::guest_tick_frequency on Xenon).
constexpr uint64_t kGuestTicks = 50'000'000;

struct VblankRun {
  int vblanks = 0;
  int wakes = 0;
  int64_t shortest_sleep_us = INT64_MAX;
  int max_vblanks_per_wake = 0;
};

// The vsync worker of xenos_graphics_driver_base.cpp on a synthetic clock, with patch 0147's one vblank per wake and
// the worker's 1 ms to 50 ms sleep clamp. host_late_us is how late the host wakes after each sleep; stall_at/stall_us
// inject one long stall.
VblankRun RunVsyncWorker(double guest_hz, double seconds, int64_t host_late_us, double time_scalar = 1.0,
                         double stall_at = -1.0, int64_t stall_us = 0) {
  constexpr uint32_t kVblanksPerWake = 1;
  const uint64_t interval = rex::gpu::GetVblankIntervalTicks(0.0, guest_hz, kGuestTicks);
  uint64_t now = 1'000'000;
  uint64_t last = now;
  uint64_t scheduled = 0;
  const uint64_t end = now + uint64_t(seconds * double(kGuestTicks));
  const double ns_per_tick = 1e9 / double(kGuestTicks);
  bool stalled = false;
  VblankRun run;
  while (now < end) {
    rex::gpu::ApplyVblankInterval(now, last, scheduled, interval);
    const uint32_t delivered =
        rex::gpu::DeliverVblanks(now, last, interval, kVblanksPerWake, [] {}, [] { return true; });
    run.vblanks += int(delivered);
    run.max_vblanks_per_wake = std::max(run.max_vblanks_per_wake, int(delivered));
    ++run.wakes;
    int64_t sleep_us = 0;
    if (last + interval > now) {
      const double remaining_ns = double(last + interval - now) * ns_per_tick / std::max(time_scalar, 1e-3);
      sleep_us = int64_t(std::clamp(remaining_ns, 1e6, 50e6)) / 1000;
      run.shortest_sleep_us = std::min(run.shortest_sleep_us, sleep_us);
    }
    int64_t host_us = std::max<int64_t>(sleep_us, 50) + host_late_us;
    if (!stalled && stall_at >= 0.0 && double(now - 1'000'000) >= stall_at * double(kGuestTicks)) {
      host_us += stall_us;
      stalled = true;
    }
    now += uint64_t(double(host_us) * double(kGuestTicks) * time_scalar / 1e6);
  }
  return run;
}

// The guest's 60 Hz vblank is independent of how often the host wakes or presents: a host that presents at 15 to
// 240 FPS on a 60 to 240 Hz monitor still delivers 60 vblanks per guest second, never bursts after a stall, and
// sleeps between them instead of spinning.
void TestGuestVblankCadence() {
  using rex::gpu::GetVblankIntervalTicks;
  EXPECT(GetVblankIntervalTicks(0.0, 60.0, kGuestTicks) == kGuestTicks / 60);
  EXPECT(GetVblankIntervalTicks(0.0, 0.0, kGuestTicks) == kGuestTicks);
  EXPECT(GetVblankIntervalTicks(30.0, 60.0, kGuestTicks) == kGuestTicks / 30);
  EXPECT(GetVblankIntervalTicks(5000.0, 60.0, kGuestTicks) == kGuestTicks / 1000);
  for (const int64_t late_us : {0, 50, 500, 2000}) {
    const VblankRun run = RunVsyncWorker(60.0, 10.0, late_us);
    EXPECT(run.vblanks >= 598 && run.vblanks <= 601);
    EXPECT(run.max_vblanks_per_wake == 1);
    EXPECT(run.shortest_sleep_us >= 1000);
    EXPECT(run.wakes < 1300);
  }
  // Fractional NTSC rate: one vblank fewer per 16.7 s than 60 Hz, never more.
  const VblankRun ntsc = RunVsyncWorker(59.94, 10.0, 0);
  EXPECT(ntsc.vblanks >= 598 && ntsc.vblanks <= 600);

  // The worker never waits on the presenter, so host refresh and presented FPS do not enter it; what the host can do
  // is wake it late. Delays up to one 240 Hz period keep the cadence; longer ones give at most one vblank per wake
  // and never a burst.
  for (const int period_hz : {15, 20, 24, 30, 40, 50, 60, 90, 120, 144, 165, 240}) {
    const int64_t late_us = 1'000'000 / period_hz;
    const VblankRun run = RunVsyncWorker(60.0, 5.0, late_us);
    EXPECT(run.max_vblanks_per_wake == 1);
    if (period_hz >= 90) {
      EXPECT(run.vblanks >= 298 && run.vblanks <= 301);
    } else {
      EXPECT(run.vblanks <= run.wakes && run.vblanks <= 301);
    }
  }

  // A 500 ms stall loses its vblanks instead of firing 30 of them at once.
  const VblankRun stall = RunVsyncWorker(60.0, 5.0, 0, 1.0, 2.0, 500'000);
  EXPECT(stall.max_vblanks_per_wake == 1);
  EXPECT(stall.vblanks >= 268 && stall.vblanks <= 272);

  // The guest time scale changes the host sleep, not the guest cadence.
  const VblankRun half = RunVsyncWorker(60.0, 4.0, 0, 0.5);
  EXPECT(half.vblanks >= 238 && half.vblanks <= 241);

  // Upstream's own catch-up bound and interval change handling.
  uint64_t last = 0;
  EXPECT(rex::gpu::DeliverVblanks(100, last, 10, rex::gpu::kMaxVblankCatchUp, [] {}, [] { return true; }) ==
         rex::gpu::kMaxVblankCatchUp);
  EXPECT(last == 100);
  last = 0;
  EXPECT(rex::gpu::DeliverVblanks(100, last, 10, 1, [] {}, [] { return true; }) == 1);
  uint64_t scheduled = 0;
  last = 0;
  rex::gpu::ApplyVblankInterval(1000, last, scheduled, 10);
  EXPECT(scheduled == 10 && last == 0);
  rex::gpu::ApplyVblankInterval(1000, last, scheduled, 20);
  EXPECT(scheduled == 20 && last == 980);

  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string driver = ReadText(sdk / "src/gpu/xenos/xenos_graphics_driver_base.cpp");
  EXPECT(Has(driver, "constexpr u32 kVblanksPerWake = 1;"));
  EXPECT(Has(driver, "Clock::QueryGuestTickCount(), last_frame_time, interval_ticks, kVblanksPerWake,"));
  EXPECT(Has(driver, "constexpr std::chrono::milliseconds kLongestSleep{50};"));
}

// D3D12 swap chain frame latency (patch 0176) and the upstream sync choice it builds on.
void TestPresentLatencyPolicy() {
  using namespace rex::gpu;
  EXPECT(ChoosePresentSync(true, true).sync_interval == 1 && !ChoosePresentSync(true, true).allow_tearing);
  EXPECT(ChoosePresentSync(false, true).sync_interval == 0 && ChoosePresentSync(false, true).allow_tearing);
  EXPECT(ChoosePresentSync(false, false).sync_interval == 0 && !ChoosePresentSync(false, false).allow_tearing);
  EXPECT(IsVsyncImplicit(ChoosePresentSync(true, false)) && !IsVsyncImplicit(ChoosePresentSync(false, true)));
  EXPECT(IsPaintConnectionVsyncStale(true, false) && !IsPaintConnectionVsyncStale(true, true));

  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string presenter = ReadText(sdk / "src/gpu/xenos/host/d3d12/d3d12_presenter.cpp");
  EXPECT(!presenter.empty());
  EXPECT(Has(presenter, "swap_chain_desc.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;"));
  EXPECT(Has(presenter, "provider_.GetSettings().present_latency_wait.Get()"));
  EXPECT(Has(presenter, "paint_context_.swap_chain->SetMaximumFrameLatency(2);"));
  EXPECT(Has(presenter, "CloseHandle(frame_latency_waitable);"));
  EXPECT(Count(presenter, "ResizeBuffers(") == 1);
  EXPECT(Has(presenter, "(paint_context_.frame_latency_waitable ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT"));
  // The wait comes before the paint takes a command allocator, and is the only wait on that object.
  const size_t paint = presenter.find("D3D12Presenter::DriverPaintAndPresent(bool execute_ui_drawers) {");
  const size_t wait = presenter.find("WaitForSingleObjectEx(paint_context_.frame_latency_waitable, 100, TRUE);");
  const size_t allocator = presenter.find("paint_submission_tracker.GetCurrentSubmission()", paint);
  EXPECT(paint != std::string::npos && wait > paint && wait < allocator);
  EXPECT(Count(presenter, "WaitForSingleObjectEx(paint_context_.frame_latency_waitable") == 1);
  EXPECT(Has(ReadText(sdk / "src/gpu/xenos/host/d3d12/d3d12_settings.h"),
             "REX_SETTING(bool, present_latency_wait, true,"));
}

// VSync On must leave the Vulkan presenter only FIFO; older Linux player files that stored only the first key.
void TestVsyncSettings() {
  const auto windows = VsyncOffSettingsForPlatform(true);
  const auto linux_keys = VsyncOffSettingsForPlatform(false);
  EXPECT(windows.size() == 1 && windows[0] == "d3d12_allow_variable_refresh_rate_and_tearing");
  EXPECT(linux_keys.size() == 3 && linux_keys[0] == "vulkan_allow_present_mode_immediate" &&
         linux_keys[1] == "vulkan_allow_present_mode_mailbox" &&
         linux_keys[2] == "vulkan_allow_present_mode_fifo_relaxed");
#if defined(_WIN32)
  EXPECT(kVsyncOffSettings.data() == windows.data());
#else
  EXPECT(kVsyncOffSettings.data() == linux_keys.data());
#endif

  using Mode = VulkanPresentMode;
  for (int supported = 0; supported < 8; ++supported) {
    const bool imm = supported & 1, mail = supported & 2, relaxed = supported & 4;
    EXPECT(SelectVulkanPresentMode(false, false, false, imm, mail, relaxed) == Mode::kFifo);
  }
  EXPECT(SelectVulkanPresentMode(true, true, true, true, true, true) == Mode::kImmediate);
  EXPECT(SelectVulkanPresentMode(true, true, true, false, true, true) == Mode::kMailbox);
  EXPECT(SelectVulkanPresentMode(true, true, true, false, false, true) == Mode::kFifoRelaxed);
  EXPECT(SelectVulkanPresentMode(true, true, true, false, false, false) == Mode::kFifo);
  // Old file with VSync On: only immediate=false was stored, so mailbox would still have been picked.
  EXPECT(SelectVulkanPresentMode(false, true, true, true, true, true) == Mode::kMailbox);

  std::map<std::string, std::string, std::less<>> file = {{"vulkan_allow_present_mode_immediate", "false"}};
  std::map<std::string, std::string, std::less<>> values = {{"vulkan_allow_present_mode_immediate", "false"},
                                                            {"vulkan_allow_present_mode_mailbox", "true"},
                                                            {"vulkan_allow_present_mode_fifo_relaxed", "true"}};
  auto has = [&](std::string_view key) { return file.find(key) != file.end(); };
  auto set = [&](std::string_view key, std::string_view value) { values[std::string(key)] = std::string(value); };
  MatchVsyncOffSettings(linux_keys, "false", has, set);
  EXPECT(values["vulkan_allow_present_mode_mailbox"] == "false");
  EXPECT(values["vulkan_allow_present_mode_fifo_relaxed"] == "false");
  EXPECT(SelectVulkanPresentMode(false, values["vulkan_allow_present_mode_mailbox"] == "true",
                                 values["vulkan_allow_present_mode_fifo_relaxed"] == "true", true, true,
                                 true) == Mode::kFifo);
  // A key the player set by hand is kept.
  file["vulkan_allow_present_mode_mailbox"] = "true";
  values["vulkan_allow_present_mode_mailbox"] = "true";
  MatchVsyncOffSettings(linux_keys, "false", has, set);
  EXPECT(values["vulkan_allow_present_mode_mailbox"] == "true");
  // Windows has one key: nothing follows.
  int writes = 0;
  MatchVsyncOffSettings(windows, "false", [](std::string_view) { return false; },
                        [&](std::string_view, std::string_view) { ++writes; });
  EXPECT(writes == 0);

  EXPECT(LetterboxSegment(true) == 0 && LetterboxSegment(false) == 1);
  EXPECT(LetterboxFromSegment(0) && !LetterboxFromSegment(1));
  EXPECT(std::string_view(kLetterboxSetting) == "present_letterbox");

  // With VSync Off the upstream chooser takes the same order as the port's helper, and with every key off it is FIFO.
  for (int allowed = 0; allowed < 8; ++allowed) {
    for (int supported = 0; supported < 8; ++supported) {
      const bool allow_i = allowed & 1, allow_m = allowed & 2, allow_r = allowed & 4;
      const rex::gpu::VulkanPresentModeSupport support{allow_i && (supported & 1), allow_m && (supported & 2),
                                                       allow_r && (supported & 4)};
      const auto upstream = rex::gpu::ChooseVulkanPresentMode(false, support);
      const Mode port = SelectVulkanPresentMode(allow_i, allow_m, allow_r, supported & 1, supported & 2,
                                                supported & 4);
      EXPECT(int(upstream) == int(port));
    }
  }
  EXPECT(rex::gpu::ChooseVulkanPresentMode(true, {false, false, false}) == rex::gpu::VulkanPresentMode::kFifo);
  const std::string vulkan = ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) /
                                      "src/gpu/xenos/host/vulkan/vulkan_presenter.cpp");
  EXPECT(Has(vulkan, "settings.allow_present_mode_immediate.Get() &&"));
  EXPECT(Has(vulkan, "settings.allow_present_mode_mailbox.Get() && has_present_mode(VK_PRESENT_MODE_MAILBOX_KHR)"));
}

// Window, monitor, graphics card and VSync need a new process; render resolution, aspect ratio, presentation and
// display mode do not, and none of them is derived from another.
void TestSettingIndependence() {
  const std::vector<std::string> keys = WindowSettingKeys();
  for (const char* key : {"window_width", "window_height", "monitor", "iron_man_2_graphics_adapter"}) {
    EXPECT(IsWindowSetting(keys, key));
  }
  for (std::string_view key : kVsyncOffSettings) {
    EXPECT(IsWindowSetting(keys, key));
  }
  for (const char* key : {"resolution_scale", "iron_man_2_aspect_ratio",
                          "present_letterbox", "fullscreen", "swap_post_effect", "video_mode_refresh_rate", "vsync"}) {
    EXPECT(!IsWindowSetting(keys, key));
  }
  EXPECT(std::set<std::string>(keys.begin(), keys.end()).size() == keys.size());

  const std::filesystem::path repo(IM2_REPO_ROOT);
  const std::string settings = ReadText(repo / "src/settings.cpp");
  const std::string launcher = ReadText(repo / "src/launcher.cpp") + ReadText(repo / "src/launcher_pages.cpp");
  EXPECT(!settings.empty() && !launcher.empty());
  EXPECT(Has(settings, "const std::vector<std::string> kWindowKeys = WindowSettingKeys();"));
  EXPECT(Has(settings, "keys.emplace_back(kLetterboxSetting);"));
  EXPECT(Has(settings, "MatchVsyncOffSettings("));
  EXPECT(Has(launcher, "for (std::string_view key : kVsyncOffSettings) {"));
  // The guest's own vblank rate, vsync and video mode are never set by the launcher: VSync is host-only, and the
  // game's speed never follows a launcher option.
  for (const std::string* source : {&settings, &launcher}) {
    EXPECT(!Has(*source, "\"video_mode_refresh_rate\""));
    EXPECT(!Has(*source, "\"video_mode_width\""));
    for (const char* write : {"SetBool(\"vsync\"", "SetFlagByName(\"vsync\"", "Set(\"vsync\""}) {
      EXPECT(!Has(*source, write));
    }
  }
  // The render resolution never changes the window, nor the window the render resolution.
  // Its only other write lowers it to what the Graphics card draws.
  EXPECT(Count(launcher, "SetInt(\"resolution_scale\"") == 1);
  EXPECT(Has(launcher, "SetInt(\"resolution_scale\", max_scale);"));
  EXPECT(Count(launcher, "\"resolution_scale\"") == 3);
  // The render resolution row sits above Anti-aliasing and is saved with the other graphics choices.
  EXPECT(Has(settings, "      \"resolution_scale\",\n      \"swap_post_effect\",\n"));
  const size_t render = launcher.find("ui.Combo(\"Render resolution\"");
  const size_t anti_aliasing = launcher.find("ui.Choice(\"Anti-aliasing\"");
  EXPECT(render != std::string::npos && anti_aliasing != std::string::npos);
  EXPECT(render < anti_aliasing);
}

// Only 16:9 reaches the game: True Ultrawide is not implemented, so other shapes are never stretched into it.
void TestAspectRatios() {
  EXPECT(ParseAspectRatio("21:9") == AspectRatio::k21x9);
  EXPECT(ParseAspectRatio("") == AspectRatio::k16x9);
  EXPECT(ParseAspectRatio("bogus") == AspectRatio::k16x9);
  for (const AspectRatioInfo& info : kAspectRatios) {
    EXPECT(EffectiveAspectRatio(info.key) == AspectRatio::k16x9);
    EXPECT(info.supported == (info.aspect == AspectRatio::k16x9));
    bool has_default = false;
    for (const WindowSize& size : kWindowSizes) {
      has_default |= size.aspect == info.aspect && size.width == info.default_width &&
                     size.height == info.default_height;
    }
    EXPECT(has_default);
  }
  for (const WindowSize& size : kWindowSizes) {
    const double ratio = double(size.width) / double(size.height);
    EXPECT(std::fabs(ratio / InfoFor(size.aspect).ratio - 1.0) < 0.002);
  }
  EXPECT(InfoFor(AspectRatio::k16x9).default_width == 1280 && InfoFor(AspectRatio::k16x9).default_height == 720);
}

// The presenter's fit of the 16:9 guest picture (patch 0177 widens the overflow checks): pillarbox on wider screens,
// letterbox on taller, stretch when present_letterbox is off, and the overscan crop when allowed.
void TestPresenterOutputFit() {
  using rex::gpu::ComputePresentRect;
  struct Case {
    uint32_t w, h, out_w, out_h;
    int32_t x, y;
  };
  const Case letterboxed[] = {{1280, 720, 1280, 720, 0, 0},     {1920, 1080, 1920, 1080, 0, 0},
                              {1024, 768, 1024, 576, 0, 96},    {1680, 1050, 1680, 945, 0, 52},
                              {2560, 1080, 1920, 1080, 320, 0}, {3440, 1440, 2560, 1440, 440, 0},
                              {5120, 1440, 2560, 1440, 1280, 0}, {1280, 1024, 1280, 720, 0, 152}};
  for (const Case& c : letterboxed) {
    const rex::gpu::PresentRect fit = ComputePresentRect(c.w, c.h, 16, 9, 100, 100, false, true);
    EXPECT(fit.width == c.out_w && fit.height == c.out_h && fit.x == c.x && fit.y == c.y);
    if (fit.width != c.out_w || fit.height != c.out_h || fit.x != c.x || fit.y != c.y) {
      std::printf("  %ux%u -> %ux%u at %d,%d\n", c.w, c.h, fit.width, fit.height, fit.x, fit.y);
    }
    const rex::gpu::PresentRect stretched = ComputePresentRect(c.w, c.h, 16, 9, 100, 100, false, false);
    EXPECT(stretched.width == c.w && stretched.height == c.h && stretched.x == 0 && stretched.y == 0);
  }
  // Odd and real-world sizes: inside the surface, centred within a pixel, the shape kept within a pixel.
  for (const auto& [w, h] : std::array<std::pair<uint32_t, uint32_t>, 6>{
           {{2561, 1081}, {3840, 1600}, {3840, 1080}, {1366, 768}, {800, 1280}, {7680, 2160}}}) {
    const rex::gpu::PresentRect fit = ComputePresentRect(w, h, 16, 9, 100, 100, false, true);
    EXPECT(fit.x >= 0 && fit.y >= 0 && fit.x + int32_t(fit.width) <= int32_t(w) &&
           fit.y + int32_t(fit.height) <= int32_t(h));
    EXPECT(std::abs(int32_t(w) - int32_t(fit.width) - 2 * fit.x) <= 1);
    EXPECT(std::abs(int32_t(h) - int32_t(fit.height) - 2 * fit.y) <= 1);
    EXPECT(std::fabs(double(fit.width) * 9.0 - double(fit.height) * 16.0) <= 16.0);
  }
  // Surfaces whose 32-bit products would overflow keep their shape.
  const rex::gpu::PresentRect huge = ComputePresentRect(60000, 20000, 16, 9, 100, 100, false, true);
  EXPECT(huge.height == 20000 && huge.width == 35556 && huge.x == 12222 && huge.y == 0);
  // The 90% overscan crop: a 21:9 surface crops up to 10% of the height before it pillarboxes.
  const rex::gpu::PresentRect cropped = ComputePresentRect(2520, 1080, 16, 9, 90, 90, true, true);
  EXPECT(cropped.height == 1200 && cropped.width == 2133 && cropped.y == -60 && cropped.x == 193);
  // Within the safe area the picture fills the width and crops instead of pillarboxing.
  const rex::gpu::PresentRect within = ComputePresentRect(2000, 1080, 16, 9, 90, 90, true, true);
  EXPECT(within.width == 2000 && within.height == 1125 && within.x == 0 && within.y == -22);
  // Without the cutoff the safe area is ignored.
  const rex::gpu::PresentRect ignored = ComputePresentRect(2520, 1080, 16, 9, 90, 90, false, true);
  EXPECT(ignored.height == 1080 && ignored.width == 1920 && ignored.x == 300 && ignored.y == 0);

  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string presenter = ReadText(sdk / "src/gpu/xenos/host/presenter.cpp");
  EXPECT(Has(presenter, "ComputePresentRect(surface_width_in_paint_connection_"));
  EXPECT(Has(presenter, "config.GetAllowOverscanCutoff(), driver_.present_letterbox.Get());"));
  const std::string patch = ReadText(std::filesystem::path(IM2_PATCH_DIR) / "0177-presenter-output-fit-helper.patch");
  EXPECT(Has(patch, "+    if (static_cast<u64>(rect.height) * safe_area > static_cast<u64>(surface_height) * 100) {"));
  EXPECT(Has(patch, "+    if (static_cast<u64>(rect.width) * safe_area > static_cast<u64>(surface_width) * 100) {"));
}

// The v0.13 settings the display path reads: GPU plugin defaults from the patched sources, and the port's registry
// keeping render resolution and presentation independent of each other.
void TestRuntimeConfiguration() {
  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string xenos = ReadText(sdk / "src/gpu/xenos/xenos_settings.h");
  EXPECT(Has(xenos, "REX_SETTING(bool, present_letterbox, true,"));
  EXPECT(Has(xenos, "REX_SETTING(i32, present_safe_area_x, 90,"));
  EXPECT(Has(xenos, "REX_SETTING(i32, present_safe_area_y, 90,"));
  EXPECT(Has(xenos, "REX_SETTING(bool, present_allow_overscan_cutoff, false,"));
  EXPECT(Has(xenos, "REX_SETTING(i32, internal_render_scale, 100,"));
  EXPECT(Has(xenos, "Range{50, 100}, kRequiresRestart);"));
  EXPECT(Has(xenos, "REX_SETTING(bool, execute_unclipped_draw_vs_on_cpu, true,"));
  const std::string d3d12 = ReadText(sdk / "src/gpu/xenos/host/d3d12/d3d12_settings.h");
  EXPECT(Has(d3d12, "REX_SETTING(bool, present_latency_wait, true,"));
  EXPECT(Has(d3d12, "allow_tearing"));
  const std::string vulkan = ReadText(sdk / "src/gpu/xenos/host/vulkan/vulkan_settings.h");
  for (const char* key : {"allow_present_mode_immediate", "allow_present_mode_mailbox",
                          "allow_present_mode_fifo_relaxed"}) {
    EXPECT(Has(vulkan, key));
  }

  // Each platform's VSync keys resolve to registered v0.13 settings.
  for (std::string_view key : kVsyncOffSettings) {
    EXPECT(im2_test::HasFlag(key));
  }
  for (const char* name : {"resolution_scale", "gpu.xenos.internal_render_scale", "present_letterbox", "vsync"}) {
    EXPECT(im2_test::HasFlag(name));
    if (!im2_test::HasFlag(name)) {
      std::printf("  missing setting %s\n", name);
    }
  }
  EXPECT(im2_test::GetFlag("present_letterbox") == "true");
  EXPECT(im2_test::GetFlag("gpu.xenos.internal_render_scale") == "100");
  EXPECT(im2_test::GetFlag("resolution_scale") == "1");
  EXPECT(!im2_test::SetFlag("resolution_scale", "0"));
  EXPECT(!im2_test::SetFlag("resolution_scale", "9"));
  for (const char* value : {"1", "2", "3", "4"}) {
    EXPECT(im2_test::SetFlag("resolution_scale", value));
    EXPECT(im2_test::GetFlag("resolution_scale") == value);
  }
  im2_test::ResetFlag("resolution_scale");
  EXPECT(im2_test::GetFlag("resolution_scale") == "1");

  isolation::IsolatedTempDir temp("im2-display-timing");
  EXPECT(temp.ok());
  if (!temp.ok()) {
    return;
  }
  // A file from an older launcher with VSync On: only the first VSync key was stored.
  const std::filesystem::path config = temp.path() / "settings.toml";
  {
    std::ofstream out(config);
    out << "# written by an older launcher\n"
        << "gpu.xenos.present_letterbox = false\n"
           "iron_man_2.resolution_scale = 2\n";
  }
  EXPECT(im2_test::LoadFile(config));
  EXPECT(im2_test::GetFlag("present_letterbox") == "false");
  EXPECT(im2_test::GetFlag("resolution_scale") == "2");
  im2_test::ResetFlag("present_letterbox");
  im2_test::ResetFlag("resolution_scale");

  // A saved Internal render resolution has no control left, so the migration drops it and the game draws at 100%.
  const std::filesystem::path reduced = temp.path() / "reduced.toml";
  {
    std::ofstream out(reduced);
    out << MigrateSettingNames("iron_man_2.resolution_scale = 3\ngpu.xenos.internal_render_scale = 75\n"
                               "internal_render_scale = 50\n");
  }
  EXPECT(im2_test::LoadFile(reduced));
  EXPECT(im2_test::GetFlag("resolution_scale") == "3");
  EXPECT(im2_test::GetFlag("gpu.xenos.internal_render_scale") == "100");
  EXPECT(im2_test::GetFlag("present_letterbox") == "true");
  im2_test::ResetFlag("resolution_scale");
}

// GraphicsSystem::ClearCaches has no caller, so the render target cache's ClearCache (which drops pending resolve
// writebacks) cannot run on resize or a render resolution change: those recreate the window or need a restart.
void TestClearCacheUnreachable() {
  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::filesystem::path repo(IM2_REPO_ROOT);
  int callers = 0;
  for (const std::filesystem::path& root : {sdk / "src/gpu", sdk / "src/ui", sdk / "include", repo / "src"}) {
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      const std::string ext = it->path().extension().string();
      if (!it->is_regular_file() || (ext != ".cpp" && ext != ".h" && ext != ".inl")) {
        continue;
      }
      const std::string text = ReadText(it->path());
      for (size_t at = text.find("ClearCaches()"); at != std::string::npos;
           at = text.find("ClearCaches()", at + 1)) {
        const size_t line_start = text.rfind('\n', at) + 1;
        const std::string line = text.substr(line_start, text.find('\n', at) - line_start);
        const bool declaration = Has(line, "void ") || Has(line, "virtual ");
        const bool forward = Has(line, "CommandProcessor::ClearCaches();") ||
                             Has(line, "command_processor_->ClearCaches(); });");
        if (!declaration && !forward) {
          ++callers;
          std::printf("  caller: %s: %s\n", it->path().filename().string().c_str(), line.c_str());
        }
      }
    }
  }
  EXPECT(callers == 0);
  for (const char* backend : {"src/gpu/xenos/d3d12/command_processor.cpp", "src/gpu/xenos/vulkan/command_processor.cpp"}) {
    const std::string text = ReadText(sdk / backend);
    EXPECT(Count(text, "cache_clear_requested_ = true;") == 1);
    EXPECT(Count(text, "render_target_cache_->ClearCache();") == 1);
  }
}

// The patch series: 0176 is Windows only, 0177 is shared, and the installed SDK source holds both.
void TestPatchSeries() {
  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string inventory = ReadText(patches / "patches.txt");
  const std::string latency = ReadText(patches / "0176-d3d12-present-latency-wait.windows.patch");
  const std::string fit = ReadText(patches / "0177-presenter-output-fit-helper.patch");
  EXPECT(Has(inventory, "0176-d3d12-present-latency-wait.windows.patch                windows "));
  EXPECT(Has(inventory, "0177-presenter-output-fit-helper.patch                       windows,linux "));
  EXPECT(Has(latency, "Copyright (c) 2026, Jerrod (Unowa001). BSD 3-Clause License"));
  EXPECT(Has(latency, "+++ b/src/gpu/xenos/host/d3d12/d3d12_presenter.cpp"));
  EXPECT(Has(latency, "+    WaitForSingleObjectEx(paint_context_.frame_latency_waitable, 100, TRUE);"));
  EXPECT(Has(fit, "diff --git a/src/gpu/xenos/host/present_policy.h b/src/gpu/xenos/host/present_policy.h"));
  // 0147 (one vblank per wake), 0148 (bounded UI tick wait) and 0044 (async submission) are still in the series.
  for (const char* name : {"0147-vsync-worker-one-vblank-per-wake.patch",
                           "0148-presenter-bounded-ui-tick-wait.windows.patch", "0044-d3d12-async-submission.windows.patch"}) {
    EXPECT(Has(inventory, name));
    EXPECT(std::filesystem::exists(patches / name));
  }
  // Internal render resolution: one shared patch and one per renderer, paired in the inventory.
  EXPECT(Has(inventory, "0178-internal-render-scale.patch                             windows,linux  rexgpu-xenos-null,rexgpu-xenos-vulkan,rexgpu-xenos-d3d12 hard-corps pair:0179,0180"));
  EXPECT(Has(inventory, "0179-d3d12-internal-render-scale.windows.patch               windows        rexgpu-xenos-d3d12                       hard-corps pair:0178"));
  EXPECT(Has(inventory, "0180-vulkan-internal-render-scale.linux.patch                linux          rexgpu-xenos-vulkan                      hard-corps pair:0178"));
  const std::string scale = ReadText(patches / "0178-internal-render-scale.patch");
  const std::string scale_d3d12 = ReadText(patches / "0179-d3d12-internal-render-scale.windows.patch");
  const std::string scale_vulkan = ReadText(patches / "0180-vulkan-internal-render-scale.linux.patch");
  EXPECT(Has(scale, "+  REX_SETTING(i32, internal_render_scale, 100,"));
  EXPECT(!Has(scale, "hcu_internal_render_scale"));
  EXPECT(Has(scale_d3d12, "+  render_target_cache_->SetHostScaleQuarters(host_scale_quarters_x, host_scale_quarters_y);"));
  EXPECT(Has(scale_d3d12, "xenos::kEDRAMSizeBytes * (GetDrawResolutionScaleX() * GetDrawResolutionScaleY());"));
  EXPECT(Has(scale_d3d12, "+  u32 tile_width_samples = GuestToHostX(xenos::kEDRAMTileWidthSamples);"));
  EXPECT(Has(scale_vulkan, "GetHostScaleQuartersX()"));
  const std::string licenses = ReadText(std::filesystem::path(IM2_REPO_ROOT) / "packaging/licenses/THIRD-PARTY-LICENSES.txt");
  EXPECT(Has(licenses, "patches/rexglue-sdk/0176 is adapted from 0027"));
  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string driver = ReadText(sdk / "src/gpu/xenos/xenos_graphics_driver_base.cpp");
  EXPECT(Has(driver, "GetVblankIntervalTicks("));
  EXPECT(Has(driver, "ApplyVblankInterval("));
  EXPECT(Has(driver, "DeliverVblanks("));
  EXPECT(!Has(driver, "GetDisplayRefreshRate"));
  EXPECT(Has(ReadText(sdk / "src/gpu/xenos/host/d3d12/d3d12_presenter.cpp"),
             "WaitForSingleObjectEx(paint_context_.frame_latency_waitable, 100, TRUE);"));
  EXPECT(Has(inventory, "0206-present-thread-overlay-pacing.patch                     windows,linux  rexgpu"));
  const std::string overlay_patch = ReadText(patches / "0206-present-thread-overlay-pacing.patch");
  EXPECT(Has(overlay_patch, "include/rex/gpu/overlay_pacing.h"));
  EXPECT(Has(overlay_patch, "src/gpu/overlay_pacing_policy.h"));
  EXPECT(Has(overlay_patch, "SetOverlayFrameRateLimit"));
}

void TestOverlayPacingPolicy() {
  using namespace rex::gpu;
  constexpr int64_t kNsPerMs = 1'000'000;
  constexpr int64_t kNsPerSec = 1'000'000'000;

  // Active 60 Hz, idle 20 Hz, minimized 4 Hz, and clamping.
  EXPECT(EffectiveOverlayFrameHz(0.0) == kDefaultOverlayFrameHz);
  EXPECT(EffectiveOverlayFrameHz(60.0) == 60.0);
  EXPECT(EffectiveOverlayFrameHz(20.0) == 20.0);
  EXPECT(EffectiveOverlayFrameHz(4.0) == 4.0);
  EXPECT(EffectiveOverlayFrameHz(0.1) == kMinOverlayFrameHz);
  EXPECT(EffectiveOverlayFrameHz(1000.0) == kMaxOverlayFrameHz);

  // Active launcher cadence (~16.67 ms) has no 100 ms artificial stall; idle is 50 ms; minimized is 250 ms.
  const int64_t active_period = OverlayFramePeriodNs(60.0);
  const int64_t idle_period = OverlayFramePeriodNs(20.0);
  const int64_t minimized_period = OverlayFramePeriodNs(4.0);
  EXPECT(active_period >= 16 * kNsPerMs && active_period <= 17 * kNsPerMs);
  EXPECT(idle_period == 50 * kNsPerMs);
  EXPECT(minimized_period == 250 * kNsPerMs);

  // Overlay-only pacing runs when the title is idle and overlays drew or an explicit limit is set;
  // when title frames are actively arriving or no overlays/limit exist, guest WaitForFrame pacing stands.
  EXPECT(ShouldPaceOverlayOnly(true, true, true));
  EXPECT(ShouldPaceOverlayOnly(true, false, true));
  EXPECT(ShouldPaceOverlayOnly(false, true, true));
  EXPECT(!ShouldPaceOverlayOnly(true, true, false));
  EXPECT(!ShouldPaceOverlayOnly(false, false, true));

  // Monotonic deadline grid stays phase-locked on steady frames and resets immediately after a wake or stall.
  int64_t deadline = AdvanceOverlayDeadlineNs(10 * kNsPerSec, 0, active_period, false);
  EXPECT(deadline == 10 * kNsPerSec + active_period);
  const int64_t next = AdvanceOverlayDeadlineNs(deadline + 2 * kNsPerMs, deadline, active_period, false);
  EXPECT(next == deadline + active_period);
  const int64_t after_wake = AdvanceOverlayDeadlineNs(next + 2 * kNsPerMs, next, active_period, true);
  EXPECT(after_wake == next + 2 * kNsPerMs + active_period);
  const int64_t after_stall = AdvanceOverlayDeadlineNs(next + 200 * kNsPerMs, next, active_period, false);
  EXPECT(after_stall == next + 200 * kNsPerMs + active_period);

  // Exported rexgpu.dll symbols are reachable and reset cleanly.
  rex::gpu::ResetOverlayFrameTiming();
  const rex::gpu::OverlayFrameTiming initial = rex::gpu::GetLastOverlayFrameTiming();
  EXPECT(initial.sequence == 0 && initial.wait_ns == 0 && initial.present_ns == 0);
  rex::gpu::SetOverlayFrameRateLimit(60.0);
  rex::gpu::WakeOverlayPresent();
  rex::gpu::SetOverlayFrameRateLimit(0.0);

  // Both D3D12 (Windows) and Vulkan (Windows/Linux) share rexgpu's PresentThread and GraphicsSystem.
  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string present = ReadText(sdk / "src/gpu/present_thread.cpp");
  EXPECT(Has(present, "ShouldPaceOverlayOnly(") && Has(present, "DrawTrackingRenderer"));
  EXPECT(Has(present, "g_overlay_cv.wait_until("));
  const std::string graphics = ReadText(sdk / "src/gpu/graphics_system.cpp");
  EXPECT(Has(graphics, "title_attached.store(true") && Has(graphics, "WakeOverlayPresent();"));
}

// The True Ultrawide diagnostics only read: every hook calls the original once, unconditionally, and nothing writes
// guest memory or registers. Both sides stay off unless the player turns them on, and log a bounded number of lines.
void TestUltrawideDiagnostics() {
  GuestEventLog log(3);
  EXPECT(log.Admit(GuestEventKey({1, 1280, 720})));
  EXPECT(!log.Admit(GuestEventKey({1, 1280, 720})));
  EXPECT(log.Admit(GuestEventKey({1, 1680, 720})));
  EXPECT(log.Admit(GuestEventKey({1, 1280, 720})));
  EXPECT(!log.Admit(GuestEventKey({2, 1280, 720})));
  EXPECT(!log.Admit(GuestEventKey({3, 1280, 720})));
  EXPECT(GuestEventKey({1, 2}) != GuestEventKey({2, 1}));

  const std::filesystem::path root(IM2_REPO_ROOT);
  const std::string hooks = ReadText(root / "src/ultrawide_diagnostics.cpp");
  EXPECT(Has(ReadText(root / "src/app_settings.h"), "REX_SETTING(bool, ultrawide_diagnostics, false,"));
  EXPECT(Has(hooks, "Settings().ultrawide_diagnostics.Get()"));
  EXPECT(!Has(hooks, "store_and_swap"));
  EXPECT(!std::regex_search(hooks, std::regex(R"(ctx\.[a-z]+[0-9]*\.[a-z0-9]+\s*=[^=])")));
  for (const char* function : {"sub_82460168", "sub_822A5B00", "sub_822FA3E0", "sub_823093A0"}) {
    const std::string hook = std::string("REX_HOOK_RAW(") + function + ")";
    const std::string call = std::string("  __imp__") + function + "(ctx, base);\n";
    EXPECT(Count(hooks, hook) == 1);
    const size_t start = hooks.find(hook);
    const size_t end = hooks.find("\n}\n", start);
    EXPECT(start != std::string::npos && end != std::string::npos);
    if (start != std::string::npos && end != std::string::npos) {
      EXPECT(Count(hooks.substr(start, end + 1 - start), call) == 1);
    }
  }
  const std::string host = ReadText(root / "src/launcher_host.cpp");
  EXPECT(Has(host, "    LogUltrawideDiagnosticsState();\n    EnterStartupPhase(StartupPhase::kGuestExecution);"));
  const std::string launcher = ReadText(root / "src/launcher.cpp") + ReadText(root / "src/launcher_pages.cpp");
  EXPECT(!Has(launcher, kUltrawideDiagnosticsSetting));
  EXPECT(!Has(launcher, "render_target_diagnostics"));
  EXPECT(KeepWithoutDetailedLogging(LogSeverity::kInfo, "Ultrawide diagnostics: projection fov 1"));
  EXPECT(KeepWithoutDetailedLogging(LogSeverity::kInfo, "Render target diagnostics: resolve color"));

  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string inventory = ReadText(patches / "patches.txt");
  EXPECT(Has(inventory, "0181-render-target-diagnostics.patch                         windows,linux  rexgpu-xenos-null,rexgpu-xenos-vulkan,rexgpu-xenos-d3d12 iron-man-2 pair:0182,0183"));
  EXPECT(Has(inventory, "0182-d3d12-render-target-diagnostics.windows.patch           windows        rexgpu-xenos-d3d12                       iron-man-2 pair:0181"));
  EXPECT(Has(inventory, "0183-vulkan-render-target-diagnostics.linux.patch            linux          rexgpu-xenos-vulkan                      iron-man-2 pair:0181"));
  const std::string shared = ReadText(patches / "0181-render-target-diagnostics.patch");
  EXPECT(Has(shared, "+  REX_SETTING(bool, render_target_diagnostics, false,"));
  for (const char* renderer : {"0182-d3d12-render-target-diagnostics.windows.patch",
                               "0183-vulkan-render-target-diagnostics.linux.patch"}) {
    EXPECT(Has(ReadText(patches / renderer), "+  if (RenderTargetDiagnosticsEnabled()) {\n+    LogResolveDiagnostics(resolve_info);\n+  }"));
  }
  const std::string cache =
      ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) / "src/gpu/xenos/pipeline/render_target/cache.cpp");
  EXPECT(Count(cache, "if (RenderTargetDiagnosticsEnabled()") == 3);
}

struct LimiterRun {
  int frames = 0;
  int unpaced_after_stall = 0;
  double longest_gap = 0.0;
};

// The VdSwap pacing on a synthetic clock: each frame takes `work` seconds before it swaps, and one stall is
// injected once `stall_at` seconds have passed.
LimiterRun RunLimiter(int fps, double seconds, double work, double stall_at = -1.0, double stall = 0.0) {
  using Clock = LimiterClock;
  FrameLimiter limiter;
  Clock::time_point now{};
  const Clock::time_point end = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
  const auto step = [](double s) { return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s)); };
  LimiterRun run;
  bool stalled = false;
  int after_stall = -1;
  Clock::time_point previous = now;
  while (now < end) {
    now += step(work);
    if (!stalled && stall_at >= 0.0 && now - Clock::time_point{} >= step(stall_at)) {
      now += step(stall);
      stalled = true;
      after_stall = 0;
    }
    if (const auto deadline = limiter.Next(fps, now)) {
      now = *deadline;
    } else if (after_stall >= 1 && after_stall <= 3) {
      ++run.unpaced_after_stall;
    }
    if (after_stall >= 0) {
      ++after_stall;
    }
    run.longest_gap = std::max(run.longest_gap, std::chrono::duration<double>(now - previous).count());
    previous = now;
    ++run.frames;
  }
  return run;
}

void TestFrameRatePolicy() {
  // One setting, seven choices in the launcher's order; old, hand-edited or unknown values read as 60.
  const std::vector<std::pair<std::string, std::string>> expected = {
      {"30", "30 FPS (Original)"}, {"60", "60 FPS (Recommended)"}, {"90", "90 FPS"}, {"120", "120 FPS"},
      {"144", "144 FPS"},          {"165", "165 FPS"},             {"240", "240 FPS"}};
  EXPECT(FrameRateChoices() == expected);
  EXPECT(kFrameRateDefault == 60);
  for (const int fps : kFrameRates) {
    EXPECT(NormalizeFrameRate(fps) == fps);
  }
  for (const int invalid : {0, 75, -60, -1, 1, 59, 61, 300, 1000}) {
    EXPECT(NormalizeFrameRate(invalid) == kFrameRateDefault);
  }
  EXPECT(std::string(FramePacingMode(30)) == "guest present interval");
  EXPECT(std::string(FramePacingMode(60)) == "every guest vblank");
  EXPECT(std::string(FramePacingMode(144)) == "immediate flip with host limiter");

  // sub_8241E250 packs frontbuffer | interval << 8 | threshold; only the interval may change.
  const uint32_t game = 0x1FF3A000u | (2u << kFlipIntervalShift) | 0x5Au;
  EXPECT(FlipInterval(game) == 2);
  EXPECT(FlipArgumentFor(30, game) == game);
  EXPECT(FlipArgumentFor(60, game) == ((game & ~kFlipIntervalMask) | (1u << kFlipIntervalShift)));
  for (const int fps : {90, 120, 144, 165, 240}) {
    EXPECT(FlipArgumentFor(fps, game) == (game & ~kFlipIntervalMask));
    EXPECT(PacedByHost(fps));
  }
  EXPECT(!PacedByHost(30) && !PacedByHost(60));
  for (uint32_t interval = 0; interval <= 3; ++interval) {
    const uint32_t argument = 0x12345000u | (interval << kFlipIntervalShift) | 0x7Fu;
    EXPECT(FlipArgumentFor(30, argument) == argument);
    EXPECT((FlipArgumentFor(240, argument) & ~kFlipIntervalMask) == (argument & ~kFlipIntervalMask));
  }
  EXPECT(MatchesFingerprint(kFlipCallbackFingerprint, [](uint32_t address) {
    for (const GuestWord& word : kFlipCallbackFingerprint) {
      if (word.address == address) {
        return word.value;
      }
    }
    return 0u;
  }));
  EXPECT(!MatchesFingerprint(kFlipCallbackFingerprint, [](uint32_t) { return 0x60000000u; }));

  // The host limiter holds each rate whether frames are fast or close to the period, and a stall re-anchors it
  // instead of releasing a burst of catch-up frames.
  for (const int fps : {90, 120, 144, 165, 240}) {
    for (const double work : {0.0005, 0.6 / fps, 0.95 / fps}) {
      const LimiterRun run = RunLimiter(fps, 2.0, work);
      EXPECT(std::abs(run.frames - 2 * fps) <= 2);
    }
    for (const double stall : {0.1, 0.25, 0.5}) {
      const LimiterRun run = RunLimiter(fps, 2.0, 0.001, 0.5, stall);
      EXPECT(run.unpaced_after_stall == 0);
      EXPECT(std::abs(run.longest_gap - stall - 0.001) < 0.002);
      EXPECT(std::abs(run.frames - int((2.0 - stall) * fps)) <= 3);
    }
  }
  EXPECT(RunLimiter(0, 0.1, 0.001).frames == 100);  // 30 and 60 are not held by the host limiter

  // A minute at each host-paced rate with frame times jittering near the period: the grid does not drift.
  for (const int fps : {90, 144, 165, 240}) {
    const LimiterRun run = RunLimiter(fps, 60.0, 0.7 / fps);
    EXPECT(std::abs(run.frames - 60 * fps) <= 2);
  }
  // Switching the rate re-arms the schedule at once (a new choice or a monitor change), with no catch-up burst.
  {
    FrameLimiter limiter;
    LimiterClock::time_point now{};
    const auto at = [](double s) {
      return std::chrono::duration_cast<LimiterClock::duration>(std::chrono::duration<double>(s));
    };
    int frames = 0;
    for (; now < LimiterClock::time_point{} + at(1.0); ++frames) {
      now += at(0.0005);
      if (const auto deadline = limiter.Next(240, now)) now = *deadline;
    }
    EXPECT(std::abs(frames - 240) <= 2);
    const auto switched = now;
    frames = 0;
    for (; now < switched + at(1.0); ++frames) {
      now += at(0.0005);
      if (const auto deadline = limiter.Next(90, now)) now = *deadline;
    }
    EXPECT(std::abs(frames - 90) <= 2);
  }

  // Development telemetry: steady frames, a dropped slot, Unlimited and scripted slow motion against a slow clock.
  {
    FramePacingStats stats;
    for (int i = 0; i < 600; ++i) stats.Add(1.0 / 60.0, 1.0 / 60.0, 1.0, 1.0 / 60.0);
    const FramePacingSummary steady = stats.Take();
    EXPECT(steady.frames == 600 && std::abs(steady.update_hz() - 60.0) < 1e-6);
    EXPECT(steady.late == 0 && steady.jitter_ms < 1e-6 && std::abs(steady.game_speed() - 1.0) < 1e-9);
    EXPECT(stats.Take().frames == 0);
    for (int i = 0; i < 100; ++i) stats.Add(i % 10 == 9 ? 3.0 / 144.0 : 1.0 / 144.0, 1.0 / 144.0, 1.0, 1.0 / 144.0);
    const FramePacingSummary dropped = stats.Take();
    EXPECT(dropped.late == 10 && dropped.max_ms > 20.0 && dropped.jitter_ms > 1.0);
    for (int i = 0; i < 100; ++i) stats.Add(0.002 + 0.001 * (i % 3), 0.002 + 0.001 * (i % 3), 1.0, 0.0);
    const FramePacingSummary unlimited = stats.Take();
    EXPECT(unlimited.late == 0 && std::abs(unlimited.game_speed() - 1.0) < 1e-9);
    // 120 FPS with a script time scale of 0.5 for a third of the frames: the clock keeps real time.
    for (int i = 0; i < 1200; ++i) stats.Add(1.0 / 120.0, 1.0 / 120.0, i < 400 ? 0.5 : 1.0, 1.0 / 120.0);
    const FramePacingSummary slow_motion = stats.Take();
    EXPECT(std::abs(slow_motion.clock_speed() - 1.0) < 1e-9 && std::abs(slow_motion.game_speed() - 5.0 / 6.0) < 1e-9);
    EXPECT(std::abs(slow_motion.average_time_scale() - 5.0 / 6.0) < 1e-9 && slow_motion.min_time_scale == 0.5);
    // A clock that advances less than real time is a slow game, whatever the time scale.
    for (int i = 0; i < 100; ++i) stats.Add(1.0 / 60.0, 1.0 / 120.0, 1.0, 1.0 / 60.0);
    const FramePacingSummary slow_clock = stats.Take();
    EXPECT(std::abs(slow_clock.clock_speed() - 0.5) < 1e-9 && slow_clock.average_time_scale() == 1.0);
    stats.Add(0.0, 1.0, 1.0, 1.0);
    stats.Add(-1.0, 1.0, 1.0, 1.0);
    EXPECT(stats.Take().frames == 0);
    // Log 036: about 1.86 swaps for every timer update. Counting the clock per swap read 1.856; per update it is 1.0.
    for (int i = 0; i < 2190; ++i) stats.Add(1.0 / 219.0, 1.0 / 219.0, 1.0, 0.0);
    const FramePacingSummary doubled = stats.Take(4066);
    EXPECT(std::abs(doubled.game_speed() - 1.0) < 1e-9 && std::abs(doubled.swaps_per_update() - 1.856) < 1e-3);
    EXPECT(std::abs(doubled.applied_ms() - 1000.0 / 219.0) < 1e-6 && std::abs(doubled.swap_hz() - 406.6) < 0.5);
    // Nearest-rank percentiles and lows: 989 frames of 10 ms, 9 of 20 ms and two of 50 ms, in any order.
    for (int i = 0; i < 1000; ++i) {
      stats.Add(i % 100 == 7 && i < 900 ? 0.020 : i == 950 || i == 960 ? 0.050 : 0.010, 0.01, 1.0, 0.0);
    }
    const FramePacingSummary tail = stats.Take();
    EXPECT(tail.frames == 1000 && std::abs(tail.p95_ms - 10.0) < 1e-4 && std::abs(tail.p99_ms - 20.0) < 1e-4);
    EXPECT(std::abs(tail.p999_ms - 50.0) < 1e-4 && std::abs(tail.low_1_fps() - 50.0) < 1e-3 &&
           std::abs(tail.low_01_fps() - 20.0) < 1e-3);
    const FramePacingSummary empty = stats.Take();
    EXPECT(empty.p95_ms == 0.0 && empty.p999_ms == 0.0 && empty.low_1_fps() == 0.0 && empty.low_01_fps() == 0.0);
    // A window longer than the sample bound keeps the percentiles of its first frames and counts every frame.
    for (size_t i = 0; i < FramePacingStats::kMaxSamples + 100; ++i) {
      stats.Add(i < FramePacingStats::kMaxSamples ? 0.004 : 0.5, 0.004, 1.0, 0.0);
    }
    const FramePacingSummary bounded = stats.Take();
    EXPECT(bounded.frames == FramePacingStats::kMaxSamples + 100 && std::abs(bounded.p999_ms - 4.0) < 1e-4 &&
           bounded.max_ms == 500.0);
  }

  const std::filesystem::path src = std::filesystem::path(IM2_REPO_ROOT) / "src";
  const std::string host = ReadText(src / "window_host.cpp");
  const size_t pace = host.find("iron_man_2::PaceGuestFrame();");
  EXPECT(pace != std::string::npos && pace < host.find("original(ctx, base);"));
  const std::string rate = ReadText(src / "frame_rate.cpp");
  EXPECT(Has(rate, "REX_HOOK_RAW(sub_8241E0A0)"));
  EXPECT(Has(ReadText(src / "app_settings.h"), "REX_SETTING(rex::i32, frame_rate, 60,"));
  EXPECT(Has(rate, "NormalizeFrameRate(Settings().frame_rate.Get())"));
  EXPECT(Has(ReadText(src / "settings.cpp"), "keys.emplace_back(kFrameRateSetting);"));
  const std::string pages = ReadText(src / "launcher_pages.cpp");
  const size_t gameplay = pages.find("void DrawGameplayPage(");
  const size_t display = pages.find("void DrawDisplayPage(");
  const size_t combo = pages.find("kFrameRateSetting.data(), std::to_string(kFrameRateDefault).c_str()");
  EXPECT(gameplay != std::string::npos && combo > gameplay);
  EXPECT(combo > pages.find("\"iron_man_2_subtitles\"", gameplay) && combo < pages.find("Skip intro", gameplay));
  EXPECT(pages.find("kFrameRateSetting", display) > gameplay);
  EXPECT(Count(pages, "kFrameRateSetting") == 1);
  const std::string host_text = ReadText(src / "window_host.cpp");
  EXPECT(Has(host_text, "constexpr double kFrameTelemetrySeconds = 10.0;"));
  const size_t timer_hook = host_text.find("REX_HOOK_RAW(sub_823B5318)");
  EXPECT(timer_hook != std::string::npos && host_text.rfind("#ifdef IM2_DEV_QOL_DIAGNOSTICS", timer_hook) != std::string::npos &&
         host_text.rfind("#endif", timer_hook) < host_text.rfind("#ifdef IM2_DEV_QOL_DIAGNOSTICS", timer_hook));
  EXPECT(Has(rate, "REX_HOOK_RAW(sub_82416DD8)") && Has(rate, "throw rex::ThreadStop{};"));
  EXPECT(!IsWindowSetting(WindowSettingKeys(), kFrameRateSetting));
  const std::string launcher_cmake = ReadText(std::filesystem::path(IM2_REPO_ROOT) / "cmake/Launcher.cmake");
  const std::string cmake = ReadText(std::filesystem::path(IM2_REPO_ROOT) / "CMakeLists.txt");
  EXPECT(Has(cmake, "add_library(iron_man_2_frame_rate STATIC src/frame_rate.cpp)"));
  // Log 039: the GPU hung (DEVICE_HUNG) with the D3D GPU waits blocking between polls, an optimization without a
  // measured gain that was removed. The poll hook only delivers the stop request.
  const size_t poll_hook = rate.find("REX_HOOK_RAW(sub_82416DD8) {");
  const std::string poll_body = rate.substr(poll_hook, rate.find("\n}", poll_hook) - poll_hook);
  EXPECT(poll_hook != std::string::npos && Count(poll_body, ";") == 2 && Has(poll_body, "__imp__sub_82416DD8(ctx, base);"));
  EXPECT(!std::filesystem::exists(src / "gpu_wait.cpp") && !Has(host_text, "GpuWait"));
  EXPECT(Has(host_text, "1% low {:.1f} FPS, 0.1% low {:.1f} FPS"));
  EXPECT(Has(launcher_cmake, "iron_man_2_common_core iron_man_2_frame_rate"));
  EXPECT(!Has(launcher_cmake, "src/frame_rate.cpp"));
  // launcher_host.cpp -> AttachWindowHost pulls window_host.o, whose VdSwap hook pulls frame_rate.o from the archive.
  EXPECT(Has(ReadText(src / "launcher_host.cpp"), "AttachWindowHost(ui, GetInput(),"));
  EXPECT(Has(ReadText(std::filesystem::path(IM2_REPO_ROOT) / "cmake/LauncherHost.cmake"),
             "target_link_libraries(iron_man_2 PRIVATE iron_man_2_host_source iron_man_2_launcher)"));
}

// DEBUG_SAULO: the flight telemetry hooks exist only in development builds, run the real step once and restore the
// step's registers after reading the physics entity.
void TestFlightTelemetryHooks() {
  const std::filesystem::path root(IM2_REPO_ROOT);
  const std::string hooks = ReadText(root / "src/flight_telemetry.cpp");
  const std::string cmake = ReadText(root / "CMakeLists.txt");
  for (const char* function : {"sub_823CE9F8", "sub_823D23C0"}) {
    const std::string hook = std::string("REX_HOOK_RAW(") + function + ") {";
    const size_t start = hooks.find(hook);
    const size_t end = hooks.find("\n}\n", start);
    EXPECT(Count(hooks, hook) == 1 && start != std::string::npos && end != std::string::npos);
    if (start != std::string::npos && end != std::string::npos) {
      EXPECT(Count(hooks.substr(start, end - start), std::string("__imp__") + function + "(ctx, base);") == 1);
      EXPECT(hooks.rfind("#ifdef IM2_DEV_QOL_DIAGNOSTICS", start) != std::string::npos &&
             (hooks.rfind("#endif", start) == std::string::npos ||
              hooks.rfind("#endif", start) < hooks.rfind("#ifdef IM2_DEV_QOL_DIAGNOSTICS", start)));
    }
  }
  EXPECT(Has(hooks, "const PPCContext saved = ctx;") && Has(hooks, "ctx = saved;"));
  EXPECT(!Has(hooks, "store_and_swap") && !Has(hooks, "StoreFloat") && !Has(hooks, "Store32"));
  EXPECT(Has(cmake, "add_library(iron_man_2_gameplay_qol STATIC src/gameplay_qol.cpp src/subtitles.cpp "
                    "src/flight_telemetry.cpp)"));
  EXPECT(Has(cmake, "target_compile_definitions(iron_man_2_gameplay_qol PRIVATE\n"
                    "    $<$<NOT:$<CONFIG:Release>>:IM2_DEV_QOL_DIAGNOSTICS=1>)"));
  EXPECT(Has(ReadText(root / "src/launcher_host.cpp"), "    LogFlightTelemetryState();\n    LogUltrawideDiagnosticsState();"));
  EXPECT(Has(cmake, "iron_man_2_guest_timing_fixture_tests iron_man_2_flight_fixture_tests"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"guest vblank cadence at 15-240 FPS, stalls and sleeping", TestGuestVblankCadence},
                          {"D3D12 frame latency policy", TestPresentLatencyPolicy},
                          {"VSync and Vulkan present modes", TestVsyncSettings},
                          {"independent display settings", TestSettingIndependence},
                          {"aspect ratios and window sizes", TestAspectRatios},
                          {"presenter letterbox and pillarbox fit", TestPresenterOutputFit},
                          {"runtime and GPU plugin configuration", TestRuntimeConfiguration},
                          {"render target ClearCache unreachable", TestClearCacheUnreachable},
                          {"patch series", TestPatchSeries},
                          {"overlay-only present pacing policy and rexgpu API", TestOverlayPacingPolicy},
                          {"frame rate selector, host limiter and pacing telemetry", TestFrameRatePolicy},
                          {"True Ultrawide diagnostics off by default and read-only", TestUltrawideDiagnostics},
                          {"flight telemetry hooks are development-only", TestFlightTelemetryHooks}};
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
