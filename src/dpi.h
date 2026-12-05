#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace iron_man_2 {

inline constexpr int kBaseDpi = 96;

// Unusable DPI and scale values fall back to 1 so callers never divide by zero.
inline float DpiScaleFromDpi(std::uint32_t dpi) {
  return dpi ? float(dpi) / float(kBaseDpi) : 1.0f;
}

inline float ValidDpiScale(float scale) {
  return scale > 0.0f ? scale : 1.0f;
}

inline int ScaleLogicalToPhysical(int logical, float scale) {
  return int(std::lround(double(logical) * double(ValidDpiScale(scale))));
}

inline int ScalePhysicalToLogical(int physical, float scale) {
  return int(std::lround(double(physical) / double(ValidDpiScale(scale))));
}

struct DpiWindowSize {
  int width = 0;
  int height = 0;

  bool operator==(const DpiWindowSize&) const = default;
};

// The window size is logical; the work area is in physical screen pixels.
inline DpiWindowSize FitWindowToWorkArea(int width, int height, int work_width, int work_height, float scale,
                                         double max_share) {
  const float valid_scale = ValidDpiScale(scale);
  const int max_width = int(double(work_width) * max_share / double(valid_scale));
  const int max_height = int(double(work_height) * max_share / double(valid_scale));
  return {std::min(width, max_width), std::min(height, max_height)};
}

// Title bar height at 100% scaling, which a work area does not account for.
inline constexpr int kTitleBarHeight = 40;

// Shrinks both sides by one factor until the window fits; never enlarges.
inline DpiWindowSize FitGameWindowToWorkArea(DpiWindowSize size, int work_width, int work_height, float scale) {
  const double valid_scale = ValidDpiScale(scale);
  const double room_width = double(work_width) / valid_scale;
  const double room_height = double(work_height) / valid_scale - kTitleBarHeight;
  if (size.width <= 0 || size.height <= 0 || room_width < 1.0 || room_height < 1.0) {
    return size;
  }
  const double factor = std::min(room_width / size.width, room_height / size.height);
  if (factor >= 1.0) {
    return size;
  }
  return {std::max(1, int(size.width * factor + 1e-6)), std::max(1, int(size.height * factor + 1e-6))};
}

}  // namespace iron_man_2
