#pragma once

#include <string>

#include <rex/setting.h>

namespace iron_man_2 {

// The port's own settings. Player files keep the names ReXGlue v0.10 stored (iron_man_2_launcher and so on);
// setting_access.cpp maps them to these.
class IronMan2Settings : public rex::SettingOwner {
 public:
  IronMan2Settings() : SettingOwner("iron_man_2") {}

  REX_SETTING(bool, launcher, true, "Show the launcher before the game starts (hold Shift at start to force it)");
  REX_SETTING(bool, skip_launcher, false, "Skip the launcher once (set when the launcher restarts the game)",
              rex::kNoSave);
  REX_SETTING(rex::i32, relaunch_attempt, 0, "Bounded relaunch attempt count (transient)", rex::Range{0, 16},
              rex::kNoSave);
  REX_SETTING(bool, skip_intro, false, "Start directly at the title screen");
  REX_SETTING(bool, show_fps, true, "Show the frame rate in the window title");
  REX_SETTING(bool, show_render_resolution, false, "Show the render resolution in the window title");
  REX_SETTING(bool, show_frame_counter, false, "Show the frame counter in the corner (F2 toggles it)");
  REX_SETTING(bool, achievement_notifications, true,
              "Show a notice when an achievement unlocks (F7 lists the achievements while playing)");
  REX_SETTING(bool, detailed_logging, true, "Write diagnostics to the log; off keeps startup, status, warnings and errors");
  REX_SETTING(std::string, aspect_ratio, "16:9", "Aspect ratio: only 16:9 is available, any other value is read as 16:9");
  REX_SETTING(std::string, language, "en", "Game language, applied at startup");
  REX_SETTING(std::string, ui_language, "en", "Launcher language");
  REX_SETTING(std::string, graphics_adapter, "auto",
              "Graphics card: auto, or the index gpu.d3d12.adapter (Windows) or gpu.vulkan.device (Linux) takes");
  REX_SETTING(std::string, upscaler, "off",
              "Upscaling: off, fsr (AMD FSR 1), cas (AMD CAS) or nis (NVIDIA NIS, Direct3D 12 only); applied at start");
  REX_SETTING(rex::i32, upscaler_sharpness, -1, "Upscaling sharpness 0 to 100, or -1 for the method's own default");
  REX_SETTING(rex::i32, resolution_scale, 1, "Render resolution multiplier applied to both gpu.resolution_scale axes",
              rex::Range{1, 8}, rex::kRequiresRestart);
  REX_SETTING(rex::i32, frame_rate, 30, "Experimental frame-rate target: 30 (original), 60, 90, 120, 144, 165 or 240");
  REX_SETTING(bool, ultrawide_diagnostics, false, "Log the guest's back buffer, render target objects, projections and 2D canvas once per distinct call, for the "
              "True Ultrawide investigation; rendering is unchanged");
  REX_SETTING(bool, discard_normal_logs, false, "With Detailed logging off, delete a session's log after a normal exit (crash logs are kept)");
  REX_SETTING(rex::i32, launcher_x, 0, "Launcher window left edge, written by the launcher");
  REX_SETTING(rex::i32, launcher_y, 0, "Launcher window top edge, written by the launcher");
  REX_SETTING(rex::i32, launcher_width, 0, "Launcher window restored width, written by the launcher");
  REX_SETTING(rex::i32, launcher_height, 0, "Launcher window restored height, written by the launcher");
  REX_SETTING(bool, launcher_maximized, false, "Launcher window was maximized when closed");
  REX_SETTING(bool, launcher_fullscreen, false, "Launcher was left in its own F11 fullscreen, written by the launcher");
  REX_SETTING(std::string, window_size_units, "",
              "Units of ui.window_width and ui.window_height: physical, or empty for the old logical pixels that the "
              "next start converts");
  REX_SETTING(std::string, button_prompts, "auto", "Controller button names in the launcher and overlays",
              rex::Allowed("auto", "xbox", "playstation"));
};

// The one instance. The app registers it with the registry in OnConfigure and unregisters it on release.
IronMan2Settings& Settings();

}  // namespace iron_man_2
