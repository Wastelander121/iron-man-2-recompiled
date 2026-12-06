#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "presentation_setting.h"
#include "upscaling.h"

namespace iron_man_2 {

// The settings the window and presenter take when they are created, so changing one needs a new process. Render
// resolution, aspect ratio and presentation are read when the game starts or while it runs, so they never do.
inline std::vector<std::string> WindowSettingKeys() {
  std::vector<std::string> keys = {
      "window_width",
      "window_height",
      "monitor",
      "iron_man_2_graphics_adapter",
      kUpscalerSetting,
      kUpscalerSharpnessSetting,
  };
  for (std::string_view key : kVsyncOffSettings) {
    keys.emplace_back(key);
  }
  return keys;
}

inline bool IsWindowSetting(const std::vector<std::string>& window_keys, std::string_view key) {
  return std::find(window_keys.begin(), window_keys.end(), key) != window_keys.end();
}

}  // namespace iron_man_2
