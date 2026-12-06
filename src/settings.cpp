#include "settings.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <toml++/toml.hpp>

#include <rex/logging.h>

#include "trg/settings.h"

#include "aspect_ratio.h"
#include "controller_glyphs.h"
#include "crash_report.h"
#include "diagnostics.h"
#include "dpi.h"
#include "frame_rate.h"
#include "game_files.h"
#include "game_manifest.h"
#include "graphics_adapters.h"
#include "graphics_detection.h"
#include "hdr_capability.h"
#include "input_summary.h"
#include "internal_render_scale.h"
#include "keybinds.h"
#include "language.h"
#include "localization/active_language.h"
#include "legacy_settings.h"
#include "multisampling.h"
#include "skip_intro.h"
#include "system_info.h"
#include "upscaling.h"
#include "window_settings.h"
#include "updater/sha256.h"

#include "platform.h"

REXCVAR_DEFINE_BOOL(iron_man_2_launcher, true, "Iron Man 2",
                    "Show the launcher before the game starts (hold Shift at start to force it)");
REXCVAR_DEFINE_BOOL(iron_man_2_skip_launcher, false, "Iron Man 2",
                    "Skip the launcher once (set when the launcher restarts the game)");
REXCVAR_DEFINE_BOOL(iron_man_2_show_fps, true, "Iron Man 2", "Show the frame rate in the window title");
REXCVAR_DEFINE_BOOL(iron_man_2_show_render_resolution, false, "Iron Man 2",
                    "Show the render resolution in the window title");
REXCVAR_DEFINE_BOOL(iron_man_2_show_frame_counter, false, "Iron Man 2",
                    "Show the frame counter in the corner (F2 toggles it)");
REXCVAR_DEFINE_BOOL(iron_man_2_achievement_notifications, true, "Iron Man 2",
                    "Show a notice when an achievement unlocks (F7 lists the achievements while playing)");
REXCVAR_DEFINE_STRING(iron_man_2_aspect_ratio, "16:9", "Iron Man 2",
                      "Aspect ratio: only 16:9 is available, any other value is read as 16:9");
REXCVAR_DEFINE_STRING(iron_man_2_language, "en", "Iron Man 2", "Game language, applied at startup");
REXCVAR_DEFINE_STRING(iron_man_2_ui_language, "en", "Iron Man 2", "Launcher language");
REXCVAR_DEFINE_STRING(iron_man_2_graphics_adapter, "auto", "Iron Man 2",
                      "Graphics card: auto, or the index d3d12_adapter (Windows) or vulkan_device (Linux) takes (applied at start)");
REXCVAR_DEFINE_STRING(iron_man_2_upscaler, "off", "Iron Man 2",
                      "Upscaling: off, fsr (AMD FSR 1), cas (AMD CAS) or nis (NVIDIA NIS, Direct3D 12 only); applied at start");
REXCVAR_DEFINE_INT32(iron_man_2_upscaler_sharpness, -1, "Iron Man 2",
                     "Upscaling sharpness 0 to 100, or -1 for the method's own default");
REXCVAR_DEFINE_INT32(iron_man_2_launcher_x, 0, "Iron Man 2", "Launcher window left edge, written by the launcher");
REXCVAR_DEFINE_INT32(iron_man_2_launcher_y, 0, "Iron Man 2", "Launcher window top edge, written by the launcher");
REXCVAR_DEFINE_INT32(iron_man_2_launcher_width, 0, "Iron Man 2", "Launcher window restored width, written by the launcher");
REXCVAR_DEFINE_INT32(iron_man_2_launcher_height, 0, "Iron Man 2",
                     "Launcher window restored height, written by the launcher");
REXCVAR_DEFINE_BOOL(iron_man_2_launcher_maximized, false, "Iron Man 2", "Launcher window was maximized when closed");
REXCVAR_DEFINE_BOOL(iron_man_2_launcher_fullscreen, false, "Iron Man 2",
                    "Launcher was left in its own F11 fullscreen, written by the launcher");
REXCVAR_DEFINE_STRING(iron_man_2_button_prompts, "auto", "Iron Man 2",
                      "Controller button names in the launcher and overlays: auto, xbox or playstation");

namespace iron_man_2 {
namespace {

// Every setting the launcher captures, saves, applies and resets. The keyboard bindings come from
// the launcher's own table so their names live in one place.
std::vector<std::string> GameSettingKeys() {
  std::vector<std::string> keys = {
      "iron_man_2_launcher",
      "fullscreen",
      "window_width",
      "window_height",
      "monitor",
      kTearingSetting,
      kGraphicsAdapterSetting,
      "iron_man_2_aspect_ratio",
      kLanguageSetting,
      kUiLanguageSetting,
      "resolution_scale",
      kInternalRenderScaleSetting,
      kUpscalerSetting,
      kUpscalerSharpnessSetting,
      "swap_post_effect",
      "native_2x_msaa",
      "anisotropic_override",
      "iron_man_2_show_fps",
      "iron_man_2_show_render_resolution",
      "iron_man_2_show_frame_counter",
      "iron_man_2_achievement_notifications",
      "detailed_logging",
      "mnk_mode",
      std::string(kButtonPromptsSetting),
  };
  for (std::string_view key : kVsyncOffSettings.subspan(1)) {
    keys.emplace_back(key);
  }
  keys.emplace_back(kLetterboxSetting);
  keys.emplace_back(kFrameRateSetting);
  keys.emplace_back(kSkipIntroSetting);
  for (const KeyboardAction& action : kKeyboardActions) {
    keys.emplace_back(action.key);
  }
  return keys;
}

const std::vector<std::string> kGameSettingKeys = GameSettingKeys();

const std::vector<std::string> kWindowKeys = WindowSettingKeys();

bool IsWindowKey(std::string_view key) {
  return IsWindowSetting(kWindowKeys, key);
}

// Monitor 0 (Default) is the primary display, as monitor 1 is.
std::string WindowValue(std::string_view key, const std::string& value) {
  if (key == "monitor") {
    return std::to_string(std::max(1, std::atoi(value.c_str())));
  }
  return value;
}

std::string TomlValue(std::string_view key, const std::string& value) {
  const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(key);
  if (!info || info->type != rex::cvar::FlagType::String) {
    return value;
  }
  return TomlString(value);
}

std::optional<std::string> ConfigValue(const toml::table& table, std::string_view key) {
  const toml::node* node = table.get(key);
  if (!node) {
    return std::nullopt;
  }
  if (auto v = node->value_exact<bool>()) {
    return *v ? "true" : "false";
  }
  if (auto v = node->value_exact<int64_t>()) {
    return std::to_string(*v);
  }
  if (auto v = node->value_exact<double>()) {
    return std::to_string(*v);
  }
  return node->value_exact<std::string>();
}

trg::TextFileSettings OpenPlayerFile(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (!std::filesystem::exists(path, ec)) {
    std::ofstream(path) << "# Iron Man 2 player settings, written by the launcher.\n"
                           "# Loaded after iron_man_2.toml. Remove a line to use the shipped value.\n";
  }
  return trg::TextFileSettings(Utf8(path));
}

std::string CvarText(std::string_view name, std::string_view fallback) {
  const std::string value = rex::cvar::GetFlagByName(name);
  return value.empty() ? std::string(fallback) : value;
}

std::string OnOff(bool value) {
  return value ? "On" : "Off";
}

std::string ChoiceLabel(std::initializer_list<std::pair<std::string_view, std::string_view>> choices,
                        std::string_view value, std::string_view fallback) {
  for (const auto& [key, label] : choices) {
    if (key == value) {
      return std::string(label);
    }
  }
  return std::string(fallback);
}

std::string SelectedGraphicsCardLabel(const GameSettings& settings) {
  const std::vector<GraphicsAdapter> adapters = CachedGraphicsAdapters();
  const auto choice = ResolveGraphicsAdapter(settings.Get(kGraphicsAdapterSetting, ""), adapters);
  if (!choice) {
    return "Unavailable";
  }
  const std::string label = GraphicsAdapterLabel(choice->adapter, adapters);
  return choice->saved_missing ? label + " (saved card unavailable)" : label;
}

std::string TextureFilteringName(std::string_view value) {
  if (value == "-1") {
    return "Game";
  }
  if (value == "0") {
    return "Off";
  }
  if (value == "2") {
    return "2x";
  }
  if (value == "3") {
    return "4x";
  }
  if (value == "4") {
    return "8x";
  }
  if (value == "5") {
    return "16x";
  }
  return std::string(value);
}

std::string GameStateName(GameFiles::State state) {
  switch (state) {
    case GameFiles::kReady:
      return "verified";
    case GameFiles::kUnsupported:
      return "unsupported version";
    case GameFiles::kIncomplete:
      return "incomplete";
    case GameFiles::kMissing:
      return "missing";
  }
  return "unknown";
}

// Rewrites a value the player file still holds in an older form; values from elsewhere are not written.
void ReplaceSavedValue(const std::filesystem::path& player_file, const char* key, const std::string& old_value,
                       const std::string& value) {
  std::error_code ec;
  if (!std::filesystem::exists(player_file, ec)) {
    return;
  }
  trg::TextFileSettings file = OpenPlayerFile(player_file);
  const std::string stored = file.Get(key, "");
  if (stored != TomlString(old_value) && stored != old_value) {
    return;
  }
  file.Set(key, TomlValue(key, value));
  if (!file.Save()) {
    REXLOG_WARN("Cannot write player settings to {}", Utf8(player_file.filename()));
  }
}

}  // namespace

void LoadPlayerSettings(const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    rex::cvar::LoadConfig(path);
    REXLOG_INFO("Player settings: {}", Utf8(path.filename()));
  }
  MatchVsyncOffSettings(
      kVsyncOffSettings, rex::cvar::GetFlagByName(kTearingSetting),
      [](std::string_view key) { return rex::cvar::GetFlagSource(key) != rex::cvar::Source::kDefault; },
      [](std::string_view key, std::string_view value) {
        if (rex::cvar::GetFlagInfo(key)) {
          rex::cvar::SetFlagByName(key, value);
        }
      });
  ApplyButtonPrompts();
}

void ApplyButtonPrompts() {
  SetButtonPromptPreference(ParseButtonPromptPreference(REXCVAR_GET(iron_man_2_button_prompts)));
}

WindowPlacement SavedLauncherPlacement() {
  struct Cvars {
    int GetInt(const char* key, int) const { return std::atoi(rex::cvar::GetFlagByName(key).c_str()); }
    bool GetBool(const char* key, bool) const { return rex::cvar::GetFlagByName(key) == "true"; }
  };
  return ReadPlacement(Cvars{});
}

bool SavedLauncherFullscreen() {
  return REXCVAR_GET(iron_man_2_launcher_fullscreen);
}

void GameSettings::Capture(const std::filesystem::path& player_file, const std::filesystem::path& shipped_config) {
  player_file_ = player_file;
  shipped_config_ = shipped_config;
  saved_.clear();
  unregistered_.clear();
  for (const std::string& key : kGameSettingKeys) {
    saved_[key] = rex::cvar::GetFlagByName(key);
    if (!rex::cvar::GetFlagInfo(key)) {
      unregistered_.insert(key);
    }
  }
  pending_ = saved_;
}

void GameSettings::CaptureLateRegistered() {
  for (auto it = unregistered_.begin(); it != unregistered_.end();) {
    const std::string& key = *it;
    if (!rex::cvar::GetFlagInfo(key)) {
      ++it;
      continue;
    }
    if (pending_[key].empty()) {
      saved_[key] = pending_[key] = rex::cvar::GetFlagByName(key);
    }
    it = unregistered_.erase(it);
  }
}

std::string GameSettings::Get(std::string_view key, std::string_view def) const {
  const auto it = pending_.find(std::string(key));
  return it == pending_.end() || it->second.empty() ? std::string(def) : it->second;
}

void GameSettings::Set(std::string_view key, std::string value) {
  pending_[std::string(key)] = std::move(value);
}

bool GameSettings::Save() {
  std::vector<std::pair<std::string, std::string>> changes;
  for (const auto& [key, value] : pending_) {
    const auto saved = saved_.find(key);
    if (saved == saved_.end() || saved->second != value) {
      changes.emplace_back(key, value);
    }
  }
  if (changes.empty()) {
    return true;
  }
  for (const auto& [key, value] : changes) {
    if (!rex::cvar::GetFlagInfo(key)) {
      REXLOG_ERROR("Cannot save {}: the setting is not registered", key);
      return false;
    }
  }

  trg::TextFileSettings file = OpenPlayerFile(player_file_);
  for (const auto& [key, value] : changes) {
    file.Set(key, TomlValue(key, value));
  }
  if (!file.Save()) {
    REXLOG_ERROR("Cannot write player settings to {}", Utf8(player_file_.filename()));
    return false;
  }
  saved_ = pending_;
  return true;
}

bool GameSettings::SaveNow(const SettingValues& values) {
  trg::TextFileSettings file = OpenPlayerFile(player_file_);
  for (const auto& [key, value] : values) {
    file.Set(key, TomlValue(key, value));
  }
  if (!file.Save()) {
    REXLOG_ERROR("Cannot write player settings to {}", Utf8(player_file_.filename()));
    return false;
  }
  for (const auto& [key, value] : values) {
    if (const auto saved = saved_.find(key); saved != saved_.end()) {
      saved->second = value;
    }
  }
  return true;
}

void GameSettings::ResetToDefaults() {
  toml::table shipped;
  try {
    shipped = toml::parse_file(Utf8(shipped_config_));
  } catch (const toml::parse_error& e) {
    REXLOG_WARN("Cannot read {}: {}", Utf8(shipped_config_.filename()), e.what());
  }
  for (const std::string& key : kGameSettingKeys) {
    const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(key);
    pending_[key] = ConfigValue(shipped, key).value_or(info ? info->default_value : std::string());
  }
}

void GameSettings::Apply() const {
  // The adapters found so far: a Play pressed while the detection is running must not wait for it.
  const bool host_render_targets =
      HostRenderTargetsUsed(ActiveRenderTargetPath(GraphicsAdapters().Poll().adapters));
  for (const auto& [key, value] : pending_) {
    if (IsWindowKey(key) || rex::cvar::GetFlagByName(key) == value) {
      continue;
    }
    if (key == "native_2x_msaa" && !host_render_targets) {
      continue;
    }
    rex::cvar::SetFlagByName(key, value);
  }
  ApplyInternalRenderPath();
  ApplyLanguage();
  ApplyButtonPrompts();
}

void ApplyLanguage() {
  const LanguageSetting& language = LanguageFor(rex::cvar::GetFlagByName(kLanguageSetting));
  rex::cvar::SetFlagByName("user_language", std::to_string(language.xbox_language));
  localization::SetActiveLanguage(rex::cvar::GetFlagByName(kUiLanguageSetting));
  REXLOG_INFO("Language: {} (user_language {})", language.label, language.xbox_language);
}

UpscalerMask RuntimeUpscalers() {
  std::vector<std::string_view> allowed;
  if (const rex::cvar::FlagEntry* effect = rex::cvar::GetFlagInfo("present_effect")) {
    allowed.assign(effect->constraints.allowed_values.begin(), effect->constraints.allowed_values.end());
  }
  return AvailableUpscalers(kHostBackend, allowed);
}

UpscalerChoice ActiveUpscaler() {
  return ResolveUpscaler(rex::cvar::GetFlagByName(kUpscalerSetting), RuntimeUpscalers());
}

namespace {

void SetFlagIfDifferent(const char* name, const std::string& value) {
  if (rex::cvar::GetFlagInfo(name) && rex::cvar::GetFlagByName(name) != value) {
    rex::cvar::SetFlagByName(name, value);
  }
}

std::string SharpnessValue(double value) {
  char text[32];
  std::snprintf(text, sizeof(text), "%.3f", value);
  return text;
}

}  // namespace

void ApplyUpscaler() {
  const UpscalerChoice choice = ActiveUpscaler();
  if (choice.effective == Upscaler::kOff) {
    return;
  }
  SetFlagIfDifferent("present_effect", UpscalerInfoFor(choice.effective).present_effect);
  const int sharpness = ParseSharpness(rex::cvar::GetFlagByName(kUpscalerSharpnessSetting));
  if (sharpness == kSharpnessUnset) {
    return;
  }
  const PresentSharpness values = PresentSharpnessFor(choice.effective, sharpness);
  switch (choice.effective) {
    case Upscaler::kFsr1:
      SetFlagIfDifferent("present_fsr_sharpness_reduction", SharpnessValue(values.fsr_reduction_stops));
      break;
    case Upscaler::kCas:
      SetFlagIfDifferent("present_cas_additional_sharpness", SharpnessValue(values.cas_additional));
      break;
    default:
      SetFlagIfDifferent("present_nis_sharpness", SharpnessValue(values.nis));
      break;
  }
}

std::string ActiveRenderTargetPath() {
  return ActiveRenderTargetPath(CachedGraphicsAdapters());
}

std::string ActiveRenderTargetPath(const std::vector<GraphicsAdapter>& adapters) {
  const int index = std::atoi(rex::cvar::GetFlagByName(kBackendAdapterCvar).c_str());
  bool intel = false;
  for (const GraphicsAdapter& adapter : adapters) {
    if (index < 0 || adapter.index == index) {
      intel = adapter.vendor_id == 0x8086;
      break;
    }
  }
#if defined(_WIN32)
  const char* path_cvar = "render_target_path_d3d12";
#else
  const char* path_cvar = "render_target_path_vulkan";
#endif
  return EffectiveRenderTargetPath(kHostBackend, rex::cvar::GetFlagByName(path_cvar),
                                   PixelShaderEdramSupported(adapters, index), intel);
}

void ApplyInternalRenderPath() {
  const int saved = std::atoi(rex::cvar::GetFlagByName(kInternalRenderScaleSetting).c_str());
  const int percent = EffectiveInternalRenderScale(ActiveUpscaler().effective, saved);
  if (percent != NormalizeInternalRenderScale(saved)) {
    rex::cvar::SetFlagByName(kInternalRenderScaleSetting, std::to_string(percent));
    static bool logged = false;
    if (!std::exchange(logged, true)) {
      REXLOG_INFO("Internal render resolution: {}% is not used while an upscaler is active", saved);
    }
  }
#if defined(_WIN32)
  const std::optional<std::string_view> path =
      RequiredRenderTargetPath(percent, rex::cvar::GetFlagByName("render_target_path_d3d12"));
  if (path && rex::cvar::SetFlagByName("render_target_path_d3d12", *path)) {
    REXLOG_INFO("Internal render resolution: using D3D12 host render targets");
  }
#endif
}

void FitGameWindow(const MonitorInfo& display) {
  if (rex::cvar::GetFlagByName("fullscreen") == "true") {
    return;
  }
  const DpiWindowSize saved{std::atoi(rex::cvar::GetFlagByName("window_width").c_str()),
                            std::atoi(rex::cvar::GetFlagByName("window_height").c_str())};
  const DpiWindowSize fit = FitGameWindowToWorkArea(saved, display.work_width, display.work_height, display.scale);
  if (fit == saved) {
    return;
  }
  rex::cvar::SetFlagByName("window_width", std::to_string(fit.width));
  rex::cvar::SetFlagByName("window_height", std::to_string(fit.height));
  REXLOG_INFO("Window reduced from {}x{} to {}x{} to fit the display", saved.width, saved.height, fit.width,
              fit.height);
}

bool ResetGraphicsCardChoice(const std::filesystem::path& player_file) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(player_file, ec)) {
    return false;
  }
  trg::TextFileSettings file = OpenPlayerFile(player_file);
  const std::string stored = file.Get(kGraphicsAdapterSetting, "");
  if (stored.empty() || stored == TomlString("")) {
    return false;
  }
  file.Set(kGraphicsAdapterSetting, TomlString(""));
  if (!file.Save()) {
    REXLOG_ERROR("Cannot reset the Graphics card choice in {}", Utf8(player_file.filename()));
    return false;
  }
  REXLOG_WARN("Graphics card choice reset in {} at the player's request", Utf8(player_file.filename()));
  return true;
}

void ApplyGraphicsAdapter(const std::filesystem::path& player_file,
                          const std::function<std::vector<GraphicsAdapter>()>& list) {
  const std::string setting = REXCVAR_GET(iron_man_2_graphics_adapter);
  const bool saved = ParseGraphicsAdapter(setting) || ParseGraphicsAdapterKey(setting);
#if !defined(_WIN32)
  // Until a card is chosen in the launcher the loader's and Mesa's own device selection stands.
  if (!saved) {
    return;
  }
#endif
  const std::vector<GraphicsAdapter> adapters = list();
  const auto choice = ResolveGraphicsAdapter(setting, adapters);
  if (!choice) {
    REXLOG_WARN("No usable {} graphics card found", GraphicsBackendName());
    return;
  }
  const int index = choice->adapter.index;
  rex::cvar::SetFlagByName(kBackendAdapterCvar, std::to_string(index));
  if (choice->saved_missing) {
    REXLOG_WARN("Saved graphics card {} is not available; using {} (adapter {}) and keeping the saved choice",
                setting, choice->adapter.name, index);
    return;
  }
  const std::string& location = choice->adapter.location;
  REXLOG_INFO("Graphics card: {} (adapter {}{})", choice->adapter.name, index,
              location.empty() ? std::string() : ", " + location);
  const auto previous = ParseGraphicsAdapterKey(setting);
  if (location.empty() && previous && !previous->location.empty()) {
    return;  // a failed location query must not erase the saved one
  }
  const std::string key = GraphicsAdapterKey(choice->adapter, adapters);
  rex::cvar::SetFlagByName(kGraphicsAdapterSetting, key);
  if (saved && key != setting) {
    ReplaceSavedValue(player_file, kGraphicsAdapterSetting, setting, key);
  }
}

void ApplyResolutionLimit(const std::filesystem::path& player_file,
                          const std::function<std::vector<GraphicsAdapter>()>& list) {
  constexpr const char* kKeys[] = {"resolution_scale", "draw_resolution_scale_x", "draw_resolution_scale_y"};
  const auto scale_of = [](const char* key) { return std::atoi(rex::cvar::GetFlagByName(key).c_str()); };
  if (std::none_of(std::begin(kKeys), std::end(kKeys), [&](const char* key) { return scale_of(key) > 1; })) {
    return;
  }
  const auto choice = ResolveGraphicsAdapter(REXCVAR_GET(iron_man_2_graphics_adapter), list());
  const int card_limit = choice ? choice->adapter.max_resolution_scale : kMaxResolutionScale;
  for (const char* key : kKeys) {
    const int scale = scale_of(key);
    const int drawn = SupportedResolutionScale(scale, card_limit);
    if (scale <= drawn) {
      continue;
    }
    rex::cvar::SetFlagByName(key, std::to_string(drawn));
    REXLOG_WARN("{} {}x is not supported; using {}x", key, scale, drawn);
    if (scale > kMaxResolutionScale) {
      const bool temporary_card = choice && choice->saved_missing;
      ReplaceSavedValue(player_file, key, std::to_string(scale),
                        std::to_string(temporary_card ? kMaxResolutionScale : drawn));
    }
  }
}

void LogStartupDiagnostics(const GameSettings& settings, const MonitorInfo& display, int monitor,
                           const std::filesystem::path& game_dir, const StartupWindowInfo& window) {
  const AspectRatio aspect = EffectiveAspectRatio(settings.Get("iron_man_2_aspect_ratio", "16:9"));
  const int scale = std::max(1, std::atoi(rex::cvar::GetFlagByName("resolution_scale").c_str()));
  const std::string selected_card = SelectedGraphicsCardLabel(settings);
  const bool selected_fullscreen = settings.GetBool("fullscreen", false);
  const bool selected_tearing = settings.GetBool(kTearingSetting, true);
  const bool runtime_tearing = CvarText(kTearingSetting, "true") == "true";

  StartupDiagnostics diagnostics;
  diagnostics.launcher_display.mode = selected_fullscreen ? "Borderless Fullscreen" : "Windowed";
  const int selected_width = window.selected_width >= 0 ? window.selected_width : window.configured_width;
  const int selected_height = window.selected_height >= 0 ? window.selected_height : window.configured_height;
  diagnostics.launcher_display.window_size =
      selected_width > 0 && selected_height > 0
          ? std::to_string(selected_width) + "x" + std::to_string(selected_height)
          : "Default";
  diagnostics.launcher_display.monitor =
      monitor > 0 ? "Display " + std::to_string(monitor) : "Default (primary)";
  diagnostics.launcher_display.aspect_ratio = InfoFor(aspect).label;
  diagnostics.launcher_display.vsync = selected_tearing ? "Off" : "On";

  diagnostics.launcher_gameplay.language = LanguageFor(settings.Get("iron_man_2_language", kLanguageDefault)).label;
  diagnostics.launcher_gameplay.frame_rate_in_title = OnOff(settings.GetBool("iron_man_2_show_fps", true));
  diagnostics.launcher_gameplay.render_resolution_in_title =
      OnOff(settings.GetBool("iron_man_2_show_render_resolution", false));
  diagnostics.launcher_gameplay.frame_counter =
      settings.GetBool("iron_man_2_show_frame_counter", false) ? "Shown" : "Hidden";
  diagnostics.launcher_gameplay.skip_intro = OnOff(settings.GetBool(kSkipIntroSetting, false));

  diagnostics.launcher_graphics.graphics_card = selected_card;
  diagnostics.launcher_graphics.render_resolution = scale == 1 ? "Original" : std::to_string(scale) + "x";
  diagnostics.launcher_graphics.internal_render_resolution =
      InternalRenderLabel(std::atoi(rex::cvar::GetFlagByName(kInternalRenderScaleSetting).c_str()));
  diagnostics.launcher_graphics.anti_aliasing =
      ChoiceLabel({{"none", "Off"}, {"fxaa", "FXAA"}, {"fxaa_extreme", "FXAA Extreme"}},
                  settings.Get("swap_post_effect", "none"), "Off");
  const std::string render_target_path = ActiveRenderTargetPath();
  const bool native_2x_msaa = settings.GetBool("native_2x_msaa", true);
  const UpscalerMask upscalers = RuntimeUpscalers();
  const UpscalerChoice saved_upscaling = ResolveUpscaler(settings.Get(kUpscalerSetting, "off"), upscalers);
  const UpscalerChoice upscaling = ActiveUpscaler();
  const int saved_sharpness = ParseSharpness(settings.Get(kUpscalerSharpnessSetting, "-1"));
  const int internal_scale = std::atoi(rex::cvar::GetFlagByName(kInternalRenderScaleSetting).c_str());
  const GraphicsSizes sizes = ComputeGraphicsSizes(
      scale, internal_scale, upscaling.effective,
      FitGuestOutputSize({uint32_t(std::max(0, window.output_width)), uint32_t(std::max(0, window.output_height))}));
  diagnostics.launcher_graphics.multisampling = MsaaLauncherText(render_target_path, native_2x_msaa);
  diagnostics.launcher_graphics.upscaling = UpscalingText(saved_upscaling);
  diagnostics.launcher_graphics.sharpness =
      saved_sharpness == kSharpnessUnset ? "default" : std::to_string(saved_sharpness);
  diagnostics.launcher_graphics.texture_filtering =
      TextureFilteringName(settings.Get("anisotropic_override", "-1"));

  diagnostics.system.os = OsDescription();
  diagnostics.system.cpu = CpuDescription();
  diagnostics.system.cpu_features = CpuFeatureDescription();
  diagnostics.system.logical_processors = LogicalProcessorCount();

  diagnostics.gpu.selected = selected_card;
  const GraphicsAdapterDetails adapter =
      EffectiveGraphicsAdapter(std::atoi(CvarText(kBackendAdapterCvar, "-1").c_str()));
  diagnostics.gpu.resolved = adapter.name;
  diagnostics.gpu.adapter = adapter.index;
  diagnostics.gpu.vendor_id = adapter.vendor_id;
  diagnostics.gpu.device_id = adapter.device_id;
  diagnostics.gpu.resolved_known = adapter.known;

  diagnostics.display.monitor = monitor;
  diagnostics.display.width = display.width;
  diagnostics.display.height = display.height;
  diagnostics.display.refresh_hz = display.refresh_hz;
  diagnostics.display.scale_percent = int(std::lround(display.scale * 100.0f));
  diagnostics.display.fullscreen = window.fullscreen;
  diagnostics.display.configured_width = window.configured_width;
  diagnostics.display.configured_height = window.configured_height;
  diagnostics.display.output_width = window.output_width;
  diagnostics.display.output_height = window.output_height;
  diagnostics.display.aspect = InfoFor(aspect).key;

  const GameFiles game = CheckGameFiles(game_dir);
  diagnostics.game.title_id = manifest::kTitleId;
  diagnostics.game.media_id = manifest::kMediaId;
  diagnostics.game.executable = "default.xex";
  std::error_code size_ec;
  const std::uintmax_t file_size = std::filesystem::file_size(game_dir / "default.xex", size_ec);
  diagnostics.game.size = size_ec ? 0 : file_size;
  diagnostics.game.status = GameStateName(game.state);
  std::string hash_error;
  if (game.state == GameFiles::kReady) {
    diagnostics.game.sha256 = trg::update::Sha256FileHex(game_dir / "default.xex", hash_error);
  }

  diagnostics.gameplay.present = PresentationText(runtime_tearing);

  const HdrDecision hdr = DecideHdr({}, false);
  diagnostics.graphics.render_width = int(sizes.render.width);
  diagnostics.graphics.render_height = int(sizes.render.height);
  diagnostics.graphics.guest_width = int(sizes.guest.width);
  diagnostics.graphics.guest_height = int(sizes.guest.height);
  diagnostics.graphics.internal_width = int(sizes.host_internal.width);
  diagnostics.graphics.internal_height = int(sizes.host_internal.height);
  diagnostics.graphics.upscaler_output_width = int(sizes.upscaler_output.width);
  diagnostics.graphics.upscaler_output_height = int(sizes.upscaler_output.height);
  diagnostics.graphics.msaa = diagnostics.launcher_graphics.multisampling;
  diagnostics.graphics.anti_aliasing = diagnostics.launcher_graphics.anti_aliasing;
  diagnostics.graphics.texture_filtering = diagnostics.launcher_graphics.texture_filtering;
  diagnostics.graphics.render_target_path = render_target_path;
  diagnostics.graphics.upscaler_requested = UpscalerInfoFor(upscaling.requested).key;
  diagnostics.graphics.upscaler_effective = UpscalerInfoFor(upscaling.effective).key;
  diagnostics.graphics.upscaler_fallback = UpscalerFallbackText(upscaling.fallback);
  diagnostics.graphics.sharpness =
      upscaling.effective == Upscaler::kOff
          ? std::string()
          : std::to_string(SharpnessPercentFor(upscaling.effective, ParseSharpness(rex::cvar::GetFlagByName(
                                                                      kUpscalerSharpnessSetting)))) + "%";
  diagnostics.graphics.hdr = hdr.enabled ? "hdr10" : "sdr";
  diagnostics.graphics.color_space = "srgb";

  diagnostics.input.keyboard_mode = settings.GetBool("mnk_mode", true) ? "On" : "Off";
  diagnostics.input.controller = window.controller;

  for (const std::string& line : FormatStartupDiagnostics(diagnostics)) {
    REXLOG_INFO("{}", line);
  }
  REXLOG_INFO("Graphics pipeline: backend={} | guest {} | render {} | host internal {} | upscaler {} | output {} | "
              "{} | render target path {} | HDR {}",
              kHostBackend == GraphicsBackend::kDirect3D12 ? "Direct3D 12" : "Vulkan", SizeText(sizes.guest),
              SizeText(sizes.render), SizeText(sizes.host_internal), UpscalingText(upscaling),
              SizeText(sizes.upscaler_output), MsaaRuntimeText(render_target_path, native_2x_msaa),
              render_target_path, HdrLogText(hdr));
  SetCrashRuntimeState(diagnostics.gpu.resolved_known ? diagnostics.gpu.resolved.c_str() : "unknown",
                       (std::to_string(display.width) + "x" + std::to_string(display.height) + " | window=" +
                        std::to_string(window.configured_width) + "x" + std::to_string(window.configured_height) +
                        " | output=" + std::to_string(window.output_width) + "x" +
                        std::to_string(window.output_height))
                           .c_str(),
                       diagnostics.gameplay.present.c_str(),
                       ("render=" + SizeText(sizes.render) + " | internal=" + SizeText(sizes.host_internal) +
                        " | msaa=" + diagnostics.graphics.msaa + " | upscaler=" + diagnostics.graphics.upscaler_effective +
                        " | target=" + render_target_path + " | hdr=" + diagnostics.graphics.hdr)
                           .c_str());
}

void GameSettings::MarkWindowCreated() {
  window_created_.clear();
  for (const std::string& key : kWindowKeys) {
    window_created_[key] = rex::cvar::GetFlagByName(key);
  }
}

bool GameSettings::WindowChanged() const {
  for (const std::string& key : kWindowKeys) {
    const auto created = window_created_.find(key);
    const std::string created_value = created == window_created_.end() ? std::string() : created->second;
    if (WindowValue(key, Get(key)) != WindowValue(key, created_value)) {
      return true;
    }
  }
  return false;
}

}  // namespace iron_man_2
