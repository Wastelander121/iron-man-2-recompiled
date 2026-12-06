#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <rex/cvar.h>

#include "trg/settings.h"

#include "graphics_adapters.h"
#include "presentation_setting.h"
#include "upscaling.h"
#include "window_placement.h"

REXCVAR_DECLARE(bool, iron_man_2_launcher);
REXCVAR_DECLARE(bool, iron_man_2_skip_launcher);
REXCVAR_DECLARE(bool, iron_man_2_show_fps);
REXCVAR_DECLARE(bool, iron_man_2_show_render_resolution);
REXCVAR_DECLARE(bool, iron_man_2_show_frame_counter);
REXCVAR_DECLARE(bool, iron_man_2_achievement_notifications);
REXCVAR_DECLARE(bool, detailed_logging);
REXCVAR_DECLARE(std::string, iron_man_2_graphics_adapter);
REXCVAR_DECLARE(int32_t, iron_man_2_launcher_x);
REXCVAR_DECLARE(int32_t, iron_man_2_launcher_y);
REXCVAR_DECLARE(int32_t, iron_man_2_launcher_width);
REXCVAR_DECLARE(int32_t, iron_man_2_launcher_height);
REXCVAR_DECLARE(bool, iron_man_2_launcher_maximized);
REXCVAR_DECLARE(bool, iron_man_2_launcher_fullscreen);
REXCVAR_DECLARE(std::string, iron_man_2_button_prompts);

namespace iron_man_2 {

struct MonitorInfo;
class GameSettings;

// Allowing tearing is VSync Off. Each platform's presenter has its own setting for it.
#if defined(_WIN32)
inline constexpr char kTearingSetting[] = "d3d12_allow_variable_refresh_rate_and_tearing";
#else
inline constexpr char kTearingSetting[] = "vulkan_allow_present_mode_immediate";
#endif
static_assert(kVsyncOffSettings.front() == kTearingSetting);

// The player's settings file, loaded over the shipped iron_man_2.toml.
inline std::filesystem::path PlayerSettingsPath(const std::filesystem::path& user_data_root) {
  return user_data_root / "settings.toml";
}
void LoadPlayerSettings(const std::filesystem::path& path);

// Sets the game's system language and the launcher's display language.
void ApplyLanguage();

void ApplyButtonPrompts();

inline constexpr char kGraphicsAdapterSetting[] = "iron_man_2_graphics_adapter";

// Clears the saved Graphics card in the player file and nothing else. False when none was saved or it cannot be
// written.
bool ResetGraphicsCardChoice(const std::filesystem::path& player_file);

// Sets d3d12_adapter (Windows) or vulkan_device (Linux) from the saved Graphics card. Call once the player settings are
// loaded and before the graphics device is created.
void ApplyGraphicsAdapter(const std::filesystem::path& player_file,
                          const std::function<std::vector<GraphicsAdapter>()>& list = CachedGraphicsAdapters);

// Lowers a Render resolution the renderer or the Graphics card cannot draw. Call once the GPU plugin has registered
// its settings. A saved value above the renderer's own limit is rewritten.
void ApplyResolutionLimit(const std::filesystem::path& player_file,
                          const std::function<std::vector<GraphicsAdapter>()>& list = CachedGraphicsAdapters);

// Direct3D 12 draws a reduced Internal render resolution only on host render targets; picks them unless the player
// set a path. Call with the player settings applied, before the graphics device is created.
void ApplyInternalRenderPath();

// What the runtime can run, from the values its present_effect accepts.
UpscalerMask RuntimeUpscalers();

// The saved Upscaling choice against the runtime: requested, effective and the reason they differ. Never rewrites the
// saved value.
UpscalerChoice ActiveUpscaler();

// Sets present_effect and the method's sharpness for the Upscaling choice. Call with the player settings loaded, before
// the presenter is created; Upscaling and its sharpness take effect at the next start.
void ApplyUpscaler();

// The render target path the renderer will use: "rtv", "rov" or "fsi", after the card's support is taken into account.
std::string ActiveRenderTargetPath();
std::string ActiveRenderTargetPath(const std::vector<GraphicsAdapter>& adapters);

// Shrinks a windowed game's Window size that would not fit the display, without changing the saved choice.
void FitGameWindow(const MonitorInfo& display);

struct StartupWindowInfo {
  int selected_width = -1;
  int selected_height = -1;
  int configured_width = 0;
  int configured_height = 0;
  int output_width = 0;
  int output_height = 0;
  bool fullscreen = false;
  std::string controller;
};

// Logs the launcher's own selections separately from the effective runtime state, plus a crash-safe summary.
void LogStartupDiagnostics(const GameSettings& settings, const MonitorInfo& display, int monitor,
                           const std::filesystem::path& game_dir, const StartupWindowInfo& window);

// The launcher window placement loaded from the player file.
WindowPlacement SavedLauncherPlacement();
bool SavedLauncherFullscreen();

// Edits stay pending until Save() or Apply(), so nothing reaches the window while the launcher is open.
class GameSettings final : public trg::SettingsStore {
 public:
  // The settings file is TOML, so toggles are written as true and false.
  GameSettings() {
    true_value = "true";
    false_value = "false";
  }

  // Takes the settings in effect now as the saved state.
  void Capture(const std::filesystem::path& player_file, const std::filesystem::path& shipped_config);
  // Takes the settings that were not registered at Capture (the Xenos graphics cvars).
  // Call once after SetupPresentation and before the launcher is shown.
  void CaptureLateRegistered();

  std::string Get(std::string_view key, std::string_view def = {}) const override;
  void Set(std::string_view key, std::string value) override;
  bool Save() override;
  // Writes the given values at once. Pending edits stay pending, and Reset never touches them.
  bool SaveNow(const SettingValues& values);
  void ResetToDefaults() override;

  // Sets the running game's cvars that differ from the pending values.
  void Apply() const;

  // Records the window settings this process creates its window with.
  void MarkWindowCreated();
  // Whether the pending window size, monitor, VSync or graphics card needs a new process.
  bool WindowChanged() const;

 private:
  std::filesystem::path player_file_;
  std::filesystem::path shipped_config_;
  std::map<std::string, std::string> saved_;
  std::map<std::string, std::string> pending_;
  std::map<std::string, std::string> window_created_;
  std::set<std::string> unregistered_;
};

}  // namespace iron_man_2
