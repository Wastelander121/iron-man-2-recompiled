// Frame pacing, presentation and display settings: the guest vblank schedule of the patched runtime, the D3D12 frame
// latency policy, the presenter's letterbox fit, the launcher's VSync and window keys, the real cvar registry of the
// loaded runtime and GPU plugin, and the patch series wiring. Headless: no device, window or audio.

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

#include <rex/cvar.h>
#include <rex/graphics/vblank_schedule.h>
#include <rex/platform/dynlib.h>
#include <rex/ui/d3d12/present_latency.h>
#include <rex/ui/presenter_output_fit.h>

#include "aspect_ratio.h"
#include "frame_rate.h"
#include "internal_render_scale.h"
#include "log_policy.h"
#include "presentation_setting.h"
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

// The vsync worker loop of graphics_system.cpp on a synthetic clock: fire at most one vblank, then sleep as told.
// host_late_us is how late the host wakes after each sleep; stall_at/stall_us inject one long stall.
VblankRun RunVsyncWorker(double guest_hz, double seconds, int64_t host_late_us, double time_scalar = 1.0,
                         double stall_at = -1.0, int64_t stall_us = 0) {
  const uint64_t interval = rex::graphics::VblankIntervalTicks(kGuestTicks, guest_hz);
  uint64_t now = 1'000'000;
  uint64_t last = now;
  const uint64_t end = now + uint64_t(seconds * double(kGuestTicks));
  bool stalled = false;
  VblankRun run;
  while (now < end) {
    const rex::graphics::VblankStep step = rex::graphics::AdvanceVblank(now, last, interval);
    last = step.last_frame_time;
    run.vblanks += step.fire ? 1 : 0;
    run.max_vblanks_per_wake = std::max(run.max_vblanks_per_wake, step.fire ? 1 : 0);
    ++run.wakes;
    const int64_t sleep_us = rex::graphics::VblankSleepMicros(now, last, interval, kGuestTicks, time_scalar);
    if (sleep_us) {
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
  static_assert(rex::graphics::VblankIntervalTicks(kGuestTicks, 60.0) == kGuestTicks / 60);
  static_assert(rex::graphics::VblankIntervalTicks(kGuestTicks, 0.0) == kGuestTicks);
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
  // is wake it late. Delays up to one 240 Hz period keep the cadence; longer ones (a starved CPU at 15-50 FPS worth of
  // delay) give at most one vblank per wake and never a burst.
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
  EXPECT(rex::graphics::VblankSleepMicros(0, 0, kGuestTicks / 60, kGuestTicks, 0.5) == 33333);
  EXPECT(rex::graphics::VblankSleepMicros(0, 0, kGuestTicks / 60, kGuestTicks, 1.0) == 16666);
  // Bounded: a due vblank sleeps 0, a near one at least 1 ms (no spin), a far one at most 100 ms (stop is noticed).
  EXPECT(rex::graphics::VblankSleepMicros(kGuestTicks, 0, kGuestTicks / 60, kGuestTicks, 1.0) == 0);
  EXPECT(rex::graphics::VblankSleepMicros(kGuestTicks / 60 - 1, 0, kGuestTicks / 60, kGuestTicks, 1.0) == 1000);
  EXPECT(rex::graphics::VblankSleepMicros(0, 0, kGuestTicks, kGuestTicks, 1.0) == 100000);
  EXPECT(rex::graphics::VblankSleepMicros(0, 0, kGuestTicks / 24, kGuestTicks, 1e-9) == 100000);
}

// D3D12 swap chain frame latency (patch 0176).
void TestPresentLatencyPolicy() {
  using namespace rex::ui::d3d12;
  EXPECT(SwapChainFlags(false, false) == 0);
  EXPECT(SwapChainFlags(true, false) == kSwapChainFlagAllowTearing);
  EXPECT(SwapChainFlags(false, true) == kSwapChainFlagFrameLatencyWaitable);
  EXPECT(SwapChainFlags(true, true) == (kSwapChainFlagAllowTearing | kSwapChainFlagFrameLatencyWaitable));
  EXPECT(kSwapChainFlagAllowTearing == 2048 && kSwapChainFlagFrameLatencyWaitable == 64);
  EXPECT(kMaxFrameLatency >= 1 && kMaxFrameLatency <= 2);
  EXPECT(kFrameLatencyWaitTimeoutMs > 0 && kFrameLatencyWaitTimeoutMs <= 100);

  const std::string presenter =
      ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) / "src/ui/d3d12/d3d12_presenter.cpp");
  EXPECT(!presenter.empty());
  // Created with the flag when enabled, resized with the creation flags, closed with the swap chain.
  EXPECT(Has(presenter, "swap_chain_desc.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;"));
  EXPECT(Has(presenter, "SwapChainFlags(paint_context_.swap_chain_allows_tearing,\n"
                        "                       paint_context_.frame_latency_waitable != nullptr)"));
  EXPECT(Has(presenter, "SetMaximumFrameLatency(kMaxFrameLatency)"));
  EXPECT(Has(presenter, "CloseHandle(frame_latency_waitable);"));
  EXPECT(Count(presenter, "ResizeBuffers(") == 1);
  // The wait comes before the paint takes a command allocator, and is the only wait on that object.
  const size_t paint = presenter.find("D3D12Presenter::PaintAndPresentImpl(bool execute_ui_drawers) {");
  const size_t wait = presenter.find("WaitForSingleObjectEx(paint_context_.frame_latency_waitable");
  const size_t allocator = presenter.find("paint_submission_tracker.GetCurrentSubmission()", paint);
  EXPECT(paint != std::string::npos && wait > paint && wait < allocator);
  EXPECT(Has(presenter, "kFrameLatencyWaitTimeoutMs, TRUE)"));
  EXPECT(Count(presenter, "frame_latency_waitable, ") == 1);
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

  // The Vulkan presenter's own order is the one SelectVulkanPresentMode mirrors.
  const std::string vulkan =
      ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) / "src/ui/vulkan/vulkan_presenter.cpp");
  const size_t immediate = vulkan.find("REXCVAR_GET(vulkan_allow_present_mode_immediate) &&");
  const size_t mailbox = vulkan.find("REXCVAR_GET(vulkan_allow_present_mode_mailbox) &&");
  const size_t relaxed = vulkan.find("REXCVAR_GET(vulkan_allow_present_mode_fifo_relaxed) &&");
  EXPECT(immediate != std::string::npos && immediate < mailbox && mailbox < relaxed);
  EXPECT(Has(vulkan, "swapchain_create_info.presentMode = VK_PRESENT_MODE_FIFO_KHR;"));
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
  for (const char* key : {"resolution_scale", kInternalRenderScaleSetting, "iron_man_2_aspect_ratio",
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
  // Internal render resolution is its own row between Render resolution and Anti-aliasing, saved with the others.
  EXPECT(Has(settings, "      \"resolution_scale\",\n      kInternalRenderScaleSetting,\n"));
  const size_t render = launcher.find("ui.Combo(\"Render resolution\"");
  const size_t internal = launcher.find("ui.Combo(\"Internal render resolution\"");
  const size_t anti_aliasing = launcher.find("ui.Choice(\"Anti-aliasing\"");
  EXPECT(render != std::string::npos && internal != std::string::npos && anti_aliasing != std::string::npos);
  EXPECT(render < internal && internal < anti_aliasing);
  EXPECT(Count(launcher, "kInternalRenderScaleSetting") == 1);
  EXPECT(Has(settings, "RequiredRenderTargetPath(percent, rex::cvar::GetFlagByName(\"render_target_path_d3d12\"))"));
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

// The presenter's fit of the 16:9 guest picture (patch 0177): pillarbox on wider screens, letterbox on taller,
// stretch when present_letterbox is off, and the overscan crop when allowed.
void TestPresenterOutputFit() {
  using rex::ui::FitGuestOutput;
  struct Case {
    uint32_t w, h, out_w, out_h;
    int32_t x, y;
  };
  const Case letterboxed[] = {{1280, 720, 1280, 720, 0, 0},     {1920, 1080, 1920, 1080, 0, 0},
                              {1024, 768, 1024, 576, 0, 96},    {1680, 1050, 1680, 945, 0, 52},
                              {2560, 1080, 1920, 1080, 320, 0}, {3440, 1440, 2560, 1440, 440, 0},
                              {5120, 1440, 2560, 1440, 1280, 0}, {1280, 1024, 1280, 720, 0, 152}};
  for (const Case& c : letterboxed) {
    const rex::ui::GuestOutputFit fit = FitGuestOutput(c.w, c.h, 16, 9, 100, 100, true);
    EXPECT(fit.width == c.out_w && fit.height == c.out_h && fit.x == c.x && fit.y == c.y);
    if (fit.width != c.out_w || fit.height != c.out_h || fit.x != c.x || fit.y != c.y) {
      std::printf("  %ux%u -> %ux%u at %d,%d\n", c.w, c.h, fit.width, fit.height, fit.x, fit.y);
    }
    const rex::ui::GuestOutputFit stretched = FitGuestOutput(c.w, c.h, 16, 9, 100, 100, false);
    EXPECT(stretched.width == c.w && stretched.height == c.h && stretched.x == 0 && stretched.y == 0);
  }
  // Odd and real-world sizes: inside the surface, centred within a pixel, the shape kept within a pixel.
  for (const auto& [w, h] : std::array<std::pair<uint32_t, uint32_t>, 6>{
           {{2561, 1081}, {3840, 1600}, {3840, 1080}, {1366, 768}, {800, 1280}, {7680, 2160}}}) {
    const rex::ui::GuestOutputFit fit = FitGuestOutput(w, h, 16, 9, 100, 100, true);
    EXPECT(fit.x >= 0 && fit.y >= 0 && fit.x + int32_t(fit.width) <= int32_t(w) &&
           fit.y + int32_t(fit.height) <= int32_t(h));
    EXPECT(std::abs(int32_t(w) - int32_t(fit.width) - 2 * fit.x) <= 1);
    EXPECT(std::abs(int32_t(h) - int32_t(fit.height) - 2 * fit.y) <= 1);
    EXPECT(std::fabs(double(fit.width) * 9.0 - double(fit.height) * 16.0) <= 16.0);
  }
  // The 90% overscan crop: a 21:9 surface crops up to 10% of the height before it pillarboxes.
  const rex::ui::GuestOutputFit cropped = FitGuestOutput(2520, 1080, 16, 9, 90, 90, true);
  EXPECT(cropped.height == 1200 && cropped.width == 2133 && cropped.y == -60 && cropped.x == 193);
  // Within the safe area the picture fills the width and crops instead of pillarboxing.
  const rex::ui::GuestOutputFit within = FitGuestOutput(2000, 1080, 16, 9, 90, 90, true);
  EXPECT(within.width == 2000 && within.height == 1125 && within.x == 0 && within.y == -22);
  // The presenter calls it with the safe areas, the guest's aspect and present_letterbox.
  const std::string presenter = ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) / "src/ui/presenter.cpp");
  EXPECT(Has(presenter, "const GuestOutputFit fit = FitGuestOutput("));
  EXPECT(Has(presenter, "safe_area(REXCVAR_GET(present_safe_area_y)), REXCVAR_GET(present_letterbox));"));
  EXPECT(!Has(presenter, "if (letterbox && REXCVAR_GET(present_letterbox)) {"));
}

std::filesystem::path ExecutableFolder() {
#if defined(_WIN32)
  wchar_t path[32768];
  DWORD length = GetModuleFileNameW(nullptr, path, 32768);
  return std::filesystem::path(std::wstring(path, length)).parent_path();
#else
  return std::filesystem::canonical("/proc/self/exe").parent_path();
#endif
}

struct CvarDefault {
  const char* name;
  const char* value;
};

// The real cvars of the loaded runtime and GPU plugin keep the display and timing defaults, and an older Linux
// player file with only the first VSync key gets FIFO through the real registry.
void TestRuntimeConfiguration() {
  std::string plugin_file = IM2_RUNTIME_FILE;
  const size_t runtime_name = plugin_file.find("rexruntime");
  EXPECT(runtime_name != std::string::npos);
  if (runtime_name == std::string::npos) {
    return;
  }
  plugin_file.replace(runtime_name, std::strlen("rexruntime"), "rexgpu-xenos");
  rex::platform::DynamicLibrary plugin;
  const bool loaded = plugin.Load(ExecutableFolder() / plugin_file, rex::platform::SymbolResolution::kImmediate);
  EXPECT(loaded);
  if (!loaded) {
    std::printf("  cannot load %s\n", plugin_file.c_str());
    return;
  }
  const CvarDefault defaults[] = {{"vsync", "true"},
                                  {"video_mode_refresh_rate", nullptr},
                                  {"video_mode_width", "1280"},
                                  {"video_mode_height", "720"},
                                  {"resolution_scale", "1"},
                                  {"internal_render_scale", "100"},
                                  {"render_target_diagnostics", "false"},
                                  {"draw_resolution_scale_x", "1"},
                                  {"draw_resolution_scale_y", "1"},
                                  {"present_letterbox", "true"},
                                  {"present_safe_area_x", "90"},
                                  {"present_safe_area_y", "90"},
                                  {"execute_unclipped_draw_vs_on_cpu", "true"},
                                  {"clear_memory_page_state", "false"},
                                  {"gpu_draw_state_memo", "true"},
                                  {"resolve_copy_into_textures", "true"},
#if defined(_WIN32)
                                  {"d3d12_present_latency_wait", "true"},
                                  {"d3d12_allow_variable_refresh_rate_and_tearing", "true"},
                                  {"d3d12_async_submission", "true"},
#else
                                  {"vulkan_allow_present_mode_immediate", "true"},
                                  {"vulkan_allow_present_mode_mailbox", "true"},
                                  {"vulkan_allow_present_mode_fifo_relaxed", "true"},
#endif
  };
  // Each platform's VSync keys are the presenter cvars its runtime registers: the Windows runtime is built with
  // D3D12 only, the Linux one with Vulkan only.
  for (std::string_view key : kVsyncOffSettings) {
    EXPECT(rex::cvar::GetFlagInfo(key) != nullptr);
  }
#if defined(_WIN32)
  EXPECT(rex::cvar::GetFlagInfo("vulkan_allow_present_mode_mailbox") == nullptr);
#else
  EXPECT(rex::cvar::GetFlagInfo("d3d12_allow_variable_refresh_rate_and_tearing") == nullptr);
#endif
  for (const CvarDefault& cvar : defaults) {
    const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(cvar.name);
    EXPECT(info != nullptr);
    if (!info) {
      std::printf("  missing cvar %s\n", cvar.name);
      continue;
    }
    if (cvar.value) {
      EXPECT(info->default_value == cvar.value);
      EXPECT(rex::cvar::GetFlagByName(cvar.name) == cvar.value);
    }
  }
  EXPECT(rex::cvar::Query<double>("video_mode_refresh_rate") == 60.0);
  // Render resolution and the guest refresh need a restart; nothing resizes resources while the game runs.
  for (const char* name : {"resolution_scale", "internal_render_scale", "video_mode_refresh_rate"}) {
    const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(name);
    EXPECT(info && info->lifecycle == rex::cvar::Lifecycle::kRequiresRestart);
  }
  const rex::cvar::FlagEntry* scale = rex::cvar::GetFlagInfo("resolution_scale");
  EXPECT(scale && scale->constraints.min == 1.0 && scale->constraints.max == 8.0);
  EXPECT(!rex::cvar::SetFlagByName("resolution_scale", "0"));
  EXPECT(!rex::cvar::SetFlagByName("resolution_scale", "9"));
  for (const char* value : {"1", "2", "3", "4"}) {
    EXPECT(rex::cvar::SetFlagByName("resolution_scale", value));
    EXPECT(rex::cvar::GetFlagByName("resolution_scale") == value);
  }
  rex::cvar::ResetToDefault("resolution_scale");
  EXPECT(rex::cvar::GetFlagByName("resolution_scale") == "1");
  const rex::cvar::FlagEntry* internal = rex::cvar::GetFlagInfo(kInternalRenderScaleSetting);
  EXPECT(internal && internal->constraints.min == 50.0 && internal->constraints.max == 100.0);
  EXPECT(!rex::cvar::SetFlagByName(kInternalRenderScaleSetting, "25"));
  EXPECT(!rex::cvar::SetFlagByName(kInternalRenderScaleSetting, "101"));
  for (const char* value : {"75", "50", "100"}) {
    EXPECT(rex::cvar::SetFlagByName(kInternalRenderScaleSetting, value));
    EXPECT(rex::cvar::GetFlagByName("resolution_scale") == "1");
  }
  rex::cvar::ResetToDefault(kInternalRenderScaleSetting);

  isolation::IsolatedTempDir temp("im2-display-timing");
  EXPECT(temp.ok());
  if (!temp.ok()) {
    return;
  }
  const std::filesystem::path config = temp.path() / "settings.toml";
  // A file from an older launcher with VSync On: only the first VSync key was stored.
  const std::string first(kVsyncOffSettings.front());
  {
    std::ofstream out(config);
    out << "# written by an older launcher\n"
        << first << " = false\n"
        << "present_letterbox = false\n"
           "resolution_scale = 2\n";
  }
  rex::cvar::LoadConfig(config);
  MatchVsyncOffSettings(
      kVsyncOffSettings, rex::cvar::GetFlagByName(first),
      [](std::string_view key) { return rex::cvar::GetFlagSource(key) != rex::cvar::Source::kDefault; },
      [](std::string_view key, std::string_view value) { rex::cvar::SetFlagByName(key, value); });
  for (std::string_view key : kVsyncOffSettings) {
    EXPECT(rex::cvar::GetFlagByName(key) == "false");
  }
#if !defined(_WIN32)
  EXPECT(SelectVulkanPresentMode(rex::cvar::Query<bool>("vulkan_allow_present_mode_immediate"),
                                 rex::cvar::Query<bool>("vulkan_allow_present_mode_mailbox"),
                                 rex::cvar::Query<bool>("vulkan_allow_present_mode_fifo_relaxed"), true, true,
                                 true) == VulkanPresentMode::kFifo);
#endif
  EXPECT(!rex::cvar::Query<bool>("present_letterbox"));
  EXPECT(rex::cvar::Query<int32_t>("resolution_scale") == 2);
  // Settings saved before Internal render resolution existed keep drawing at 100%.
  EXPECT(rex::cvar::GetFlagByName(kInternalRenderScaleSetting) == "100");
  EXPECT(rex::cvar::GetFlagSource(kInternalRenderScaleSetting) == rex::cvar::Source::kDefault);
  // None of them is a window or video-mode option, so loading them changed nothing else.
  EXPECT(rex::cvar::GetFlagByName("video_mode_width") == "1280");
  EXPECT(rex::cvar::GetFlagSource("vsync") == rex::cvar::Source::kDefault);
  for (std::string_view key : kVsyncOffSettings) {
    rex::cvar::ResetToDefault(key);
  }
  for (const char* name : {"present_letterbox", "resolution_scale"}) {
    rex::cvar::ResetToDefault(name);
  }

  // Internal render resolution saves and loads beside Render resolution without touching it or the window.
  const std::filesystem::path reduced = temp.path() / "reduced.toml";
  {
    std::ofstream out(reduced);
    out << "resolution_scale = 3\ninternal_render_scale = 75\n";
  }
  rex::cvar::LoadConfig(reduced);
  EXPECT(rex::cvar::Query<int32_t>("resolution_scale") == 3);
  EXPECT(rex::cvar::Query<int32_t>(kInternalRenderScaleSetting) == 75);
  EXPECT(rex::cvar::GetFlagByName("video_mode_width") == "1280");
  EXPECT(rex::cvar::Query<bool>("present_letterbox"));
  EXPECT(DescribeInternalRenderResolution(3, 75) == "Internal render resolution: 75% 2880x1620 -> 3840x2160");
  for (const char* name : {"resolution_scale", "internal_render_scale"}) {
    rex::cvar::ResetToDefault(name);
  }
}

// GraphicsSystem::ClearCaches has no caller, so the render target cache's ClearCache (which drops pending resolve
// writebacks) cannot run on resize or a render resolution change: those recreate the window or need a restart.
void TestClearCacheUnreachable() {
  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::filesystem::path repo(IM2_REPO_ROOT);
  int callers = 0;
  for (const std::filesystem::path& root : {sdk / "src", sdk / "include", repo / "src"}) {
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
  for (const char* backend : {"src/graphics/d3d12/command_processor.cpp", "src/graphics/vulkan/command_processor.cpp"}) {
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
  EXPECT(Has(inventory, "0176-d3d12-present-latency-wait.windows.patch         windows "));
  EXPECT(Has(inventory, "0177-presenter-output-fit-helper.patch                 windows,linux "));
  EXPECT(Has(latency, "Copyright (c) 2026, Jerrod (Unowa001). BSD 3-Clause License"));
  EXPECT(Has(latency, "+++ b/include/rex/ui/d3d12/present_latency.h"));
  EXPECT(Has(latency, "+    WaitForSingleObjectEx(paint_context_.frame_latency_waitable, kFrameLatencyWaitTimeoutMs, TRUE);"));
  EXPECT(Has(fit, "+++ b/include/rex/ui/presenter_output_fit.h"));
  EXPECT(Has(fit, "+  const GuestOutputFit fit = FitGuestOutput("));
  // 0147 and 0169 (one vblank per wake) and 0148 (bounded UI tick wait) are unchanged and still in the series.
  for (const char* name : {"0147-vsync-worker-one-vblank-per-wake.patch", "0169-wait-reg-mem-and-vblank-helpers.patch",
                           "0148-presenter-bounded-ui-tick-wait.windows.patch", "0044-d3d12-async-submission.windows.patch"}) {
    EXPECT(Has(inventory, name));
    EXPECT(std::filesystem::exists(patches / name));
  }
  // Internal render resolution: one shared patch and one per renderer, paired in the inventory.
  EXPECT(Has(inventory, "0178-internal-render-scale.patch                       windows,linux  rexgpu-xenos             hard-corps pair:0179,0180"));
  EXPECT(Has(inventory, "0179-d3d12-internal-render-scale.windows.patch         windows        rexgpu-xenos             hard-corps pair:0178"));
  EXPECT(Has(inventory, "0180-vulkan-internal-render-scale.linux.patch          linux          rexgpu-xenos             hard-corps pair:0178"));
  const std::string scale = ReadText(patches / "0178-internal-render-scale.patch");
  const std::string scale_d3d12 = ReadText(patches / "0179-d3d12-internal-render-scale.windows.patch");
  const std::string scale_vulkan = ReadText(patches / "0180-vulkan-internal-render-scale.linux.patch");
  EXPECT(Has(scale, "+++ b/include/rex/graphics/render_scale.h"));
  EXPECT(Has(scale, "+REXCVAR_DEFINE_INT32(internal_render_scale, 100, \"GPU\","));
  EXPECT(!Has(scale, "hcu_internal_render_scale"));
  EXPECT(Has(scale_d3d12, "+  shader_translator_->SetHostScaleQuarters(render_target_cache_.host_scale_quarters_x(),"));
  EXPECT(Has(scale_d3d12, "+  uint32_t edram_buffer_size = EdramBufferBytes(draw_resolution_scale_x(), draw_resolution_scale_y());"));
  EXPECT(Has(scale_vulkan, "VkDeviceSize(EdramBufferBytes(draw_resolution_scale_x(), draw_resolution_scale_y())),"));
  const std::string licenses = ReadText(std::filesystem::path(IM2_REPO_ROOT) / "packaging/licenses/THIRD-PARTY-LICENSES.txt");
  EXPECT(Has(licenses, "patches/rexglue-sdk/0176 is adapted from 0027"));
  const std::string graphics_system =
      ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) / "src/graphics/graphics_system.cpp");
  EXPECT(Has(graphics_system, "VblankIntervalTicks(guest_tick_frequency, double(float(video_mode.refresh_rate)));"));
  EXPECT(Has(graphics_system, "AdvanceVblank(chrono::Clock::QueryGuestTickCount(), last_frame_time, interval_ticks);"));
  EXPECT(!Has(graphics_system, "GetDisplayRefreshRate"));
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
  EXPECT(Has(hooks, "REXCVAR_DEFINE_BOOL(iron_man_2_ultrawide_diagnostics, false, \"Iron Man 2\","));
  EXPECT(Has(hooks, "  if (!REXCVAR_GET(iron_man_2_ultrawide_diagnostics)) {\n    return false;\n  }"));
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
  EXPECT(Has(inventory, "0181-render-target-diagnostics.patch                   windows,linux  rexgpu-xenos             iron-man-2 pair:0182,0183"));
  EXPECT(Has(inventory, "0182-d3d12-render-target-diagnostics.windows.patch     windows        rexgpu-xenos             iron-man-2 pair:0181"));
  EXPECT(Has(inventory, "0183-vulkan-render-target-diagnostics.linux.patch      linux          rexgpu-xenos             iron-man-2 pair:0181"));
  const std::string shared = ReadText(patches / "0181-render-target-diagnostics.patch");
  EXPECT(Has(shared, "+REXCVAR_DEFINE_BOOL(render_target_diagnostics, false, \"GPU\","));
  for (const char* renderer : {"0182-d3d12-render-target-diagnostics.windows.patch",
                               "0183-vulkan-render-target-diagnostics.linux.patch"}) {
    EXPECT(Has(ReadText(patches / renderer), "+  if (RenderTargetDiagnosticsEnabled()) {\n+    LogResolveDiagnostics(resolve_info);\n+  }"));
  }
  const std::string cache =
      ReadText(std::filesystem::path(IM2_SDK_SOURCE_DIR) / "src/graphics/pipeline/render_target/cache.cpp");
  EXPECT(Count(cache, "if (REXCVAR_GET(render_target_diagnostics)") == 3);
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
  EXPECT(FrameRateOrOriginal(0) == kFrameRateOriginal && FrameRateOrOriginal(75) == kFrameRateOriginal);
  EXPECT(FrameRateOrOriginal(-60) == kFrameRateOriginal);
  for (const int fps : kFrameRates) {
    EXPECT(FrameRateOrOriginal(fps) == fps);
  }
  EXPECT(FrameRateChoices().front() == std::make_pair(std::string("30"), std::string("30 (Original)")));
  EXPECT(FrameRateChoices().size() == std::size(kFrameRates));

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
  EXPECT(RunLimiter(0, 0.1, 0.001).frames == 100);  // 30 and 60 leave pacing to the guest vblank

  const std::filesystem::path src = std::filesystem::path(IM2_REPO_ROOT) / "src";
  const std::string host = ReadText(src / "window_host.cpp");
  const size_t pace = host.find("iron_man_2::PaceGuestFrame();");
  EXPECT(pace != std::string::npos && pace < host.find("rex::kernel::xboxkrnl::VdSwap_entry(buffer"));
  const std::string rate = ReadText(src / "frame_rate.cpp");
  EXPECT(Has(rate, "REX_HOOK_RAW(sub_8241E0A0)"));
  EXPECT(Has(rate, "REXCVAR_DEFINE_INT32(iron_man_2_frame_rate, iron_man_2::kFrameRateOriginal"));
  EXPECT(Has(ReadText(src / "settings.cpp"), "keys.emplace_back(kFrameRateSetting);"));
  EXPECT(Has(ReadText(src / "launcher_pages.cpp"), "kFrameRateSetting.data(), std::to_string(kFrameRateOriginal).c_str()"));
  EXPECT(!IsWindowSetting(WindowSettingKeys(), kFrameRateSetting));
  const std::string launcher_cmake = ReadText(std::filesystem::path(IM2_REPO_ROOT) / "cmake/Launcher.cmake");
  const std::string cmake = ReadText(std::filesystem::path(IM2_REPO_ROOT) / "CMakeLists.txt");
  EXPECT(Has(cmake, "add_library(iron_man_2_frame_rate STATIC src/frame_rate.cpp)"));
  EXPECT(Has(launcher_cmake, "iron_man_2_common_core iron_man_2_frame_rate"));
  EXPECT(!Has(launcher_cmake, "src/frame_rate.cpp"));
  // launcher_host.cpp -> AttachWindowHost pulls window_host.o, whose VdSwap hook pulls frame_rate.o from the archive.
  EXPECT(Has(ReadText(src / "launcher_host.cpp"), "AttachWindowHost(window(), app_context()"));
  EXPECT(Has(ReadText(std::filesystem::path(IM2_REPO_ROOT) / "cmake/LauncherHost.cmake"),
             "target_link_libraries(iron_man_2 PRIVATE iron_man_2_host_source iron_man_2_launcher)"));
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
                          {"experimental frame rate policy and host limiter", TestFrameRatePolicy},
                          {"True Ultrawide diagnostics off by default and read-only", TestUltrawideDiagnostics}};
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
