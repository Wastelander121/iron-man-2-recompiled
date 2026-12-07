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

#include <rex/logging/log_category.h>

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
#include "retired_settings.h"
#include "setting_migration.h"
#include "settings_file.h"
#include "window_size.h"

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
  SettingInfo info;
  if (!SettingInfoFor(key, info) || !info.text) {
    return value;
  }
  return TomlString(value);
}

std::string StoredName(std::string_view key) {
  const std::optional<std::string> current = CurrentSettingName(key);
  return current && !current->empty() ? *current : std::string(key);
}

const toml::node* FindNode(const toml::table& table, std::string_view name) {
  if (const toml::node* node = table.get(name)) {
    return node;
  }
  const size_t dot = name.find('.');
  if (dot == std::string_view::npos) {
    return nullptr;
  }
  const toml::table* child = table.get_as<toml::table>(name.substr(0, dot));
  return child ? FindNode(*child, name.substr(dot + 1)) : nullptr;
}

std::optional<std::string> ConfigValue(const toml::table& table, std::string_view key) {
  const toml::node* node = FindNode(table, StoredName(key));
  if (!node) {
    node = FindNode(table, key);
  }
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
  const std::string value = SettingText(name);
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
  const std::string name = StoredName(key);
  const std::string stored = file.Get(name, "");
  if (stored != TomlString(old_value) && stored != old_value) {
    return;
  }
  file.Set(name, TomlValue(key, value));
  if (!file.Save()) {
    REXLOG_WARN("Cannot write player settings to {}", Utf8(player_file.filename()));
  }
}

}  // namespace

namespace {

void LogSettingsCheck(const std::filesystem::path& path, const SettingsFileResult& result) {
  switch (result.state) {
    case SettingsFileState::kRepaired:
      REXLOG_WARN("Removed {} invalid line(s) from {}; the original is kept as {}", result.dropped.size(), Utf8(path),
                  Utf8(result.backup));
      for (const std::string& line : result.dropped) {
        REXLOG_WARN("  {}", line);
      }
      break;
    case SettingsFileState::kQuarantined:
      REXLOG_ERROR("{} could not be repaired and was moved to {}; the default settings apply", Utf8(path),
                   Utf8(result.backup));
      break;
    case SettingsFileState::kUnreadable:
      REXLOG_ERROR("Cannot use {}: {}", Utf8(path), result.detail);
      break;
    case SettingsFileState::kMissing:
    case SettingsFileState::kValid:
      break;
  }
}

// The registry refuses the whole file at the first value a setting rejects. The player's other lines still apply, one
// by one, and the refused ones are reported.
void ApplyPlayerSettingsFile(const std::filesystem::path& path) {
  rex::SettingsRegistry& registry = rex::GetSettingsRegistry();
  if (registry.Load(path, rex::SettingLayer::kFile)) {
    return;
  }
  toml::table table;
  try {
    table = toml::parse_file(Utf8(path));
  } catch (const toml::parse_error& error) {
    REXLOG_ERROR("Cannot read {}: {}", Utf8(path), error.what());
    return;
  }
  const auto apply = [&registry](const auto& self, const toml::table& level, const std::string& prefix) -> void {
    for (const auto& [key, node] : level) {
      const std::string name = prefix.empty() ? std::string(key.str()) : prefix + "." + std::string(key.str());
      if (const toml::table* child = node.as_table()) {
        self(self, *child, name);
        continue;
      }
      const std::optional<std::string> text = ConfigValue(level, key.str());
      if (!text) {
        continue;
      }
      if (!registry.SetText(rex::SettingLayer::kFile, name, *text)) {
        REXLOG_WARN("Player setting {} = {} was refused and is ignored", name, *text);
      }
    }
  };
  apply(apply, table, {});
}

// Needs the player's monitor setting, so it runs once the file is loaded. Before SDL starts only Windows reports the
// display's scaling; elsewhere the factor is 1 and the numbers stay what the window system took them as.
void MigrateWindowSizeSetting(const std::filesystem::path& path) {
  const MonitorInfo display = MonitorForSetting(SettingInt("monitor", 0));
  const double scale = display.width > 0 ? double(ValidDpiScale(display.scale)) : 1.0;
  const int width = SettingInt("window_width", 0);
  const int height = SettingInt("window_height", 0);
  if (!MigratePlayerSettings(path, [scale](const std::string& text) { return MigrateWindowSizeUnits(text, scale); })) {
    return;
  }
  ApplyPlayerSettingsFile(path);
  REXLOG_INFO("Player settings: Window size is now physical pixels ({}x{} at {}% scaling is {}x{}); the original "
              "file is kept as a .bak",
              width, height, int(std::lround(scale * 100.0)), SettingInt("window_width", 0),
              SettingInt("window_height", 0));
}

}  // namespace

void MigrateSettingNamesInFile(const std::filesystem::path& file) {
  if (MigratePlayerSettings(file, [](const std::string& text) { return MigrateSettingNames(text); })) {
    REXLOG_INFO("{} used setting names from before ReXGlue v0.13; they now use the current names and the original is "
                "kept as a .bak",
                Utf8(file));
  }
}

void LoadPlayerSettings(const std::filesystem::path& path) {
  MigrateSettingNamesInFile(path);
  const SettingsFileResult result = CheckPlayerSettings(path);
  LogSettingsCheck(path, result);
  if (result.state == SettingsFileState::kRepaired || result.state == SettingsFileState::kValid) {
    ApplyPlayerSettingsFile(path);
    REXLOG_INFO("Player settings: {}", Utf8(path.filename()));
    MigrateWindowSizeSetting(path);
  }
  MatchVsyncOffSettings(
      kVsyncOffSettings, SettingText(kTearingSetting), [](std::string_view key) { return SettingIsSet(key); },
      [](std::string_view key, std::string_view value) { SetSettingText(key, value); });
  ApplyButtonPrompts();
}

void ApplyButtonPrompts() {
  SetButtonPromptPreference(ParseButtonPromptPreference(Settings().button_prompts.Get()));
}

WindowPlacement SavedLauncherPlacement() {
  struct Cvars {
    int GetInt(const char* key, int) const { return std::atoi(SettingText(key).c_str()); }
    bool GetBool(const char* key, bool) const { return SettingText(key) == "true"; }
  };
  return ReadPlacement(Cvars{});
}

bool SavedLauncherFullscreen() {
  return Settings().launcher_fullscreen.Get();
}

namespace {

constexpr const char* kPlayerWindowKeys[] = {"fullscreen", "window_width", "window_height", "monitor"};
std::map<std::string, std::string, std::less<>> g_player_window;

}  // namespace

void RememberPlayerWindow() {
  g_player_window.clear();
  for (const char* key : kPlayerWindowKeys) {
    g_player_window[key] = SettingText(key);
  }
}

void ClearRememberedPlayerWindow() {
  g_player_window.clear();
}

std::string PlayerSettingText(std::string_view key) {
  const auto found = g_player_window.find(key);
  return found == g_player_window.end() ? SettingText(key) : found->second;
}

void GameSettings::Capture(const std::filesystem::path& player_file, const std::filesystem::path& shipped_config) {
  player_file_ = player_file;
  shipped_config_ = shipped_config;
  saved_.clear();
  unregistered_.clear();
  for (const std::string& key : kGameSettingKeys) {
    saved_[key] = PlayerSettingText(key);
    if (!FindSetting(key)) {
      unregistered_.insert(key);
    }
  }
  pending_ = saved_;
}

void GameSettings::CaptureLateRegistered() {
  for (auto it = unregistered_.begin(); it != unregistered_.end();) {
    const std::string& key = *it;
    if (!FindSetting(key)) {
      ++it;
      continue;
    }
    if (pending_[key].empty()) {
      saved_[key] = pending_[key] = SettingText(key);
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
    if (!FindSetting(key)) {
      REXLOG_ERROR("Cannot save {}: the setting is not registered", key);
      return false;
    }
  }

  trg::TextFileSettings file = OpenPlayerFile(player_file_);
  bool window_size = false;
  for (const auto& [key, value] : changes) {
    file.Set(StoredName(key), TomlValue(key, value));
    window_size |= key == "window_width" || key == "window_height";
  }
  if (window_size) {
    file.Set(StoredName(kWindowSizeUnitsKey), TomlString(kPhysicalWindowUnits));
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
    file.Set(StoredName(key), TomlValue(key, value));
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
    SettingInfo info;
    const bool known = SettingInfoFor(key, info);
    pending_[key] = ConfigValue(shipped, key).value_or(known ? info.default_text : std::string());
  }
}

void GameSettings::Apply() const {
  // The adapters found so far: a Play pressed while the detection is running must not wait for it.
  const bool host_render_targets =
      HostRenderTargetsUsed(ActiveRenderTargetPath(GraphicsAdapters().Poll().adapters));
  for (const auto& [key, value] : pending_) {
    if (IsWindowKey(key) || SettingText(key) == value) {
      continue;
    }
    if (key == "native_2x_msaa" && !host_render_targets) {
      continue;
    }
    SetSettingText(key, value);
  }
  ApplyResolutionScale();
  ApplyInternalRenderPath();
  ApplyLanguage();
  ApplyButtonPrompts();
}

void ApplyLanguage() {
  const LanguageSetting& language = LanguageFor(SettingText(kLanguageSetting));
  SetSettingText("kernel.user_language", std::to_string(language.xbox_language));
  localization::SetActiveLanguage(SettingText(kUiLanguageSetting));
  REXLOG_INFO("Language: {} (user_language {})", language.label, language.xbox_language);
}

UpscalerMask RuntimeUpscalers() {
  std::vector<std::string_view> allowed;
  SettingInfo effect;
  if (SettingInfoFor("present_effect", effect)) {
    allowed.assign(effect.allowed.begin(), effect.allowed.end());
  }
  return AvailableUpscalers(kHostBackend, allowed);
}

UpscalerChoice ActiveUpscaler() {
  return ResolveUpscaler(SettingText(kUpscalerSetting), RuntimeUpscalers());
}

namespace {

void SetFlagIfDifferent(const char* name, const std::string& value) {
  if (FindSetting(name) && SettingText(name) != value) {
    SetSettingText(name, value);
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
  const int sharpness = ParseSharpness(SettingText(kUpscalerSharpnessSetting));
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
  const int index = std::atoi(SettingText(kBackendAdapterCvar).c_str());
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
  return EffectiveRenderTargetPath(kHostBackend, SettingText(path_cvar),
                                   PixelShaderEdramSupported(adapters, index), intel);
}

void ApplyInternalRenderPath() {
  const int saved = std::atoi(SettingText(kInternalRenderScaleSetting).c_str());
  const int percent = EffectiveInternalRenderScale(ActiveUpscaler().effective, saved);
  if (percent != NormalizeInternalRenderScale(saved)) {
    SetSettingText(kInternalRenderScaleSetting, std::to_string(percent));
    static bool logged = false;
    if (!std::exchange(logged, true)) {
      REXLOG_INFO("Internal render resolution: {}% is not used while an upscaler is active", saved);
    }
  }
#if defined(_WIN32)
  const std::optional<std::string_view> path =
      RequiredRenderTargetPath(percent, SettingText("render_target_path_d3d12"));
  if (path && SetSettingText("render_target_path_d3d12", *path)) {
    REXLOG_INFO("Internal render resolution: using D3D12 host render targets");
  }
#endif
}

void FitGameWindow(const MonitorInfo& display) {
  if (SettingText("fullscreen") == "true") {
    return;
  }
  const DpiWindowSize saved{std::atoi(SettingText("window_width").c_str()), std::atoi(SettingText("window_height").c_str())};
  const DpiWindowSize logical{ScalePhysicalToLogical(saved.width, display.scale),
                              ScalePhysicalToLogical(saved.height, display.scale)};
  const DpiWindowSize fitted = FitGameWindowToWorkArea(logical, display.work_width, display.work_height, display.scale);
  if (fitted == logical) {
    return;
  }
  const DpiWindowSize fit{ScaleLogicalToPhysical(fitted.width, display.scale),
                          ScaleLogicalToPhysical(fitted.height, display.scale)};
  SetSettingText("window_width", std::to_string(fit.width));
  SetSettingText("window_height", std::to_string(fit.height));
  REXLOG_INFO("Window reduced from {}x{} to {}x{} to fit the display", saved.width, saved.height, fit.width, fit.height);
}

void ApplyResolutionScale() {
  const std::string scale = std::to_string(std::max(1, Settings().resolution_scale.Get()));
  SetSettingText("gpu.resolution_scale_x", scale);
  SetSettingText("gpu.resolution_scale_y", scale);
}

bool ResetGraphicsCardChoice(const std::filesystem::path& player_file) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(player_file, ec)) {
    return false;
  }
  trg::TextFileSettings file = OpenPlayerFile(player_file);
  const std::string stored = file.Get(StoredName(kGraphicsAdapterSetting), "");
  if (stored.empty() || stored == TomlString("")) {
    return false;
  }
  file.Set(StoredName(kGraphicsAdapterSetting), TomlString(""));
  if (!file.Save()) {
    REXLOG_ERROR("Cannot reset the Graphics card choice in {}", Utf8(player_file.filename()));
    return false;
  }
  REXLOG_WARN("Graphics card choice reset in {} at the player's request", Utf8(player_file.filename()));
  return true;
}

void ApplyGraphicsAdapter(const std::filesystem::path& player_file,
                          const std::function<std::vector<GraphicsAdapter>()>& list) {
  const std::string setting = Settings().graphics_adapter.Get();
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
  SetSettingText(kBackendAdapterCvar, std::to_string(index));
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
  SetSettingText(kGraphicsAdapterSetting, key);
  if (saved && key != setting) {
    ReplaceSavedValue(player_file, kGraphicsAdapterSetting, setting, key);
  }
}

void ApplyResolutionLimit(const std::filesystem::path& player_file,
                          const std::function<std::vector<GraphicsAdapter>()>& list) {
  constexpr const char* kKeys[] = {"resolution_scale", "draw_resolution_scale_x", "draw_resolution_scale_y"};
  const auto scale_of = [](const char* key) { return std::atoi(SettingText(key).c_str()); };
  if (std::none_of(std::begin(kKeys), std::end(kKeys), [&](const char* key) { return scale_of(key) > 1; })) {
    return;
  }
  const auto choice = ResolveGraphicsAdapter(Settings().graphics_adapter.Get(), list());
  const int card_limit = choice ? choice->adapter.max_resolution_scale : kMaxResolutionScale;
  for (const char* key : kKeys) {
    const int scale = scale_of(key);
    const int drawn = SupportedResolutionScale(scale, card_limit);
    if (scale <= drawn) {
      continue;
    }
    SetSettingText(key, std::to_string(drawn));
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
  const int scale = std::max(1, std::atoi(SettingText("resolution_scale").c_str()));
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
      InternalRenderLabel(std::atoi(SettingText(kInternalRenderScaleSetting).c_str()));
  diagnostics.launcher_graphics.anti_aliasing =
      ChoiceLabel({{"none", "Off"}, {"fxaa", "FXAA"}, {"fxaa_extreme", "FXAA Extreme"}},
                  settings.Get("swap_post_effect", "none"), "Off");
  const std::string render_target_path = ActiveRenderTargetPath();
  const bool native_2x_msaa = settings.GetBool("native_2x_msaa", true);
  const UpscalerMask upscalers = RuntimeUpscalers();
  const UpscalerChoice saved_upscaling = ResolveUpscaler(settings.Get(kUpscalerSetting, "off"), upscalers);
  const UpscalerChoice upscaling = ActiveUpscaler();
  const int saved_sharpness = ParseSharpness(settings.Get(kUpscalerSharpnessSetting, "-1"));
  const int internal_scale = std::atoi(SettingText(kInternalRenderScaleSetting).c_str());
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
          : std::to_string(SharpnessPercentFor(upscaling.effective, ParseSharpness(SettingText(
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
    window_created_[key] = SettingText(key);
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
