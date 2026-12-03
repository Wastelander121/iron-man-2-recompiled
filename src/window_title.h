#pragma once

#include <charconv>
#include <optional>
#include <string>

#include "aspect_ratio.h"
#include "window_host.h"

namespace iron_man_2 {

inline std::string RenderResolutionText(int scale, uint32_t guest_width, uint32_t guest_height) {
  return std::to_string(guest_width * scale) + "x" + std::to_string(guest_height * scale);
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

}  // namespace iron_man_2
