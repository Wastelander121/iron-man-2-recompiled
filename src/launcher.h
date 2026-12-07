#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "relaunch_command.h"
#include "user_data.h"

struct ImFont;
struct ImFontAtlas;

namespace rex::ui {
class IDialog;
class IUISystem;
}  // namespace rex::ui

namespace iron_man_2 {

class GameSettings;

struct LauncherPaths {
  std::filesystem::path game_dir;
  std::filesystem::path user_dir;
  std::filesystem::path settings_file;
  std::filesystem::path logs_dir;
  UserDataOutcome user_data_outcome = UserDataOutcome::kPortable;
  std::string runtime_fingerprint;
};

struct LauncherCallbacks {
  std::function<void()> play;               // starts the game in this window
  std::function<bool()> window_changed;     // the saved window size, monitor or VSync needs a new window
  std::function<bool()> restart;            // starts a new process with the saved settings; false if it could not
  std::function<void()> quit;
  std::function<void*()> window_handle;     // the native window the launcher is shown in
  std::function<bool()> window_fullscreen;
  std::function<void(bool)> set_window_fullscreen;  // the launcher's own temporary fullscreen
};

// `density` is the window's display scale, so text is rasterized for its real pixel size.
void LoadLauncherFonts(ImFontAtlas* atlas, float density);

// Re-rasterizes the launcher fonts in place when the window moves to a display with another scale.
void UpdateLauncherFonts(float density);

// The launcher's UI fonts, also used by the in-game overlays. Null when the system has none.
ImFont* LauncherRegularFont();
ImFont* LauncherSemiboldFont();

// Game files that are not ready always show the launcher: it is the only way to install them, so neither
// the player's "off" choice nor the relaunch flag can hide it.
inline bool LauncherWanted(bool game_ready, bool skip_once, bool shift_held, bool enabled) {
  if (!game_ready) {
    return true;
  }
  return !skip_once && (shift_held || enabled);
}

// Evaluates whether the launcher opens for the current settings and CLI overrides, resetting transient skip flags.
bool DecideShowLauncher(bool files_ready, const LauncherCliOverrides& cli, bool shift_held);

// Shown when the game files are not ready, when Shift is held, or unless the
// player turned it off. Not shown on the relaunch that follows a window change.
bool ShouldShowLauncher(const std::filesystem::path& game_dir, const LauncherCliOverrides& cli = {});

// Linux: SDL sees Shift only once the window has focus, so it is checked again then.
// Always false on Windows, where ShouldShowLauncher already saw it.
bool ShiftHeldAfterWindowOpened();

// Call before the window is created when the launcher is shown: the window
// is Windowed, at the launcher's size, on the primary display.
void PrepareLauncherWindow();

// Creates the launcher dialog. Add it with IUISystem::AddDialog(std::move(dialog)) on the UI thread: the UI system
// owns it and destroys it after its last frame. The window state comes from window_host.h, so AttachWindowHost must
// have run.
std::unique_ptr<rex::ui::IDialog> CreateLauncher(rex::ui::IUISystem& ui, LauncherPaths paths, GameSettings& settings,
                                                 LauncherCallbacks callbacks);

// Window state notifications from the host so the launcher can throttle minimized work, wake on input and classify
// resize stalls.
void NotifyLauncherWindowMinimized(bool minimized);
void NotifyLauncherWindowResized();
void NotifyLauncherInputActivity();

// Saves the launcher window's placement now, for a window closing before its last move has settled.
void FlushLauncherPlacement();

// A disc image or folder dropped on the window starts the install from it. No effect once the launcher is closed.
void LauncherFileDropped(const std::filesystem::path& path);

}  // namespace iron_man_2
