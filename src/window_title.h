#pragma once

#include <charconv>
#include <optional>
#include <string>

#include "aspect_ratio.h"
#include "render_resolution.h"
#include "window_host.h"

namespace iron_man_2 {

// The launcher's Render resolution: 2560x1440 at 2x.
inline std::string RenderResolutionText(int resolution_scale) {
  const int scale = SupportedResolutionScale(resolution_scale);
  return std::to_string(kPresentedWidth * scale) + "x" + std::to_string(kPresentedHeight * scale);
}

// The game title, then the render resolution and the frame rate when they are shown, separated by " | ".
inline std::string WindowTitleText(std::optional<std::string> resolution, std::optional<double> fps) {
  std::string title = kWindowTitle;
  if (resolution) {
    title += " | " + *resolution;
  }
  if (fps) {
    char text[32];
    const auto end = std::to_chars(text, text + sizeof(text), *fps, std::chars_format::fixed, 2).ptr;
    title += " | FPS: " + std::string(text, end);
  }
  return title;
}

struct WindowTitleParts {
  bool show_frame_rate = false;
  std::optional<double> measured_fps;
  bool show_resolution = false;
  int resolution_scale = 1;
};

inline std::string ComposeWindowTitle(const WindowTitleParts& parts) {
  std::optional<std::string> resolution;
  if (parts.show_resolution) {
    resolution = RenderResolutionText(parts.resolution_scale);
  }
  return WindowTitleText(resolution, parts.show_frame_rate ? parts.measured_fps : std::nullopt);
}

}  // namespace iron_man_2
