#pragma once

// DEBUG_SAULO: temporary automatic GPU diagnostics in non-Release builds.

#include <filesystem>
#include <string>

#include <rex/settings_registry.h>

namespace iron_man_2 {

#if defined(IM2_DEV_GPU_DIAGNOSTICS) && IM2_DEV_GPU_DIAGNOSTICS
inline constexpr bool kAutoDevGpuDiagnostics = true;
#else
inline constexpr bool kAutoDevGpuDiagnostics = false;
#endif

inline bool ApplyDevGpuDiagnostics(rex::SettingsRegistry& registry, bool enable = kAutoDevGpuDiagnostics) {
  if (!enable) {
    return false;
  }
  const bool profile = registry.SetText(rex::SettingLayer::kTitle, "gpu.xenos.frame_profile", "true").has_value();
  const bool targets =
      registry.SetText(rex::SettingLayer::kTitle, "gpu.xenos.render_target_diagnostics", "true").has_value();
  return profile && targets;
}

// Frame captures go next to the session log, in <log name>_captures.
inline std::filesystem::path DevGpuCaptureDirectory(const std::filesystem::path& log_file) {
  if (log_file.empty() || !log_file.has_stem()) {
    return {};
  }
  std::filesystem::path name = log_file.stem();
  name += "_captures";
  return log_file.parent_path() / name;
}

inline bool ApplyDevGpuCaptureDirectory(rex::SettingsRegistry& registry, const std::filesystem::path& log_file,
                                        bool enable = kAutoDevGpuDiagnostics) {
  const std::filesystem::path directory = DevGpuCaptureDirectory(log_file);
  if (!enable || directory.empty()) {
    return false;
  }
  const std::u8string text = directory.u8string();
  return registry
      .SetText(rex::SettingLayer::kTitle, "gpu.xenos.frame_capture_directory",
               std::string(reinterpret_cast<const char*>(text.data()), text.size()))
      .has_value();
}

}  // namespace iron_man_2
