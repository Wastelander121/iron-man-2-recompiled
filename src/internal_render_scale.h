#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace iron_man_2 {

// The SDK's own setting (patches/rexglue-sdk/0178); it splits the scale in rex/graphics/render_scale.h.
inline constexpr char kInternalRenderScaleSetting[] = "internal_render_scale";

constexpr int kPresentedWidth = 1280;
constexpr int kPresentedHeight = 720;

constexpr int kInternalRenderScaleNative = 100;
constexpr int kInternalRenderScalePerformance = 75;
constexpr int kInternalRenderScaleLowEnd = 50;

// Anything but the two reduced choices draws at 100%, as the SDK does.
inline int NormalizeInternalRenderScale(int percent) {
  return percent == kInternalRenderScalePerformance || percent == kInternalRenderScaleLowEnd
             ? percent
             : kInternalRenderScaleNative;
}

// Direct3D 12 can only draw reduced host render targets on the RTV path; a path the player chose is kept.
inline std::optional<std::string_view> RequiredRenderTargetPath(int percent, std::string_view configured) {
  if (NormalizeInternalRenderScale(percent) == kInternalRenderScaleNative || !configured.empty()) {
    return std::nullopt;
  }
  return "rtv";
}

inline int InternalRenderWidth(int resolution_scale, int percent) {
  return kPresentedWidth * resolution_scale * NormalizeInternalRenderScale(percent) / 100;
}

inline int InternalRenderHeight(int resolution_scale, int percent) {
  return kPresentedHeight * resolution_scale * NormalizeInternalRenderScale(percent) / 100;
}

inline std::string InternalRenderLabel(int percent) {
  switch (NormalizeInternalRenderScale(percent)) {
    case kInternalRenderScalePerformance:
      return "75% Performance";
    case kInternalRenderScaleLowEnd:
      return "50% Low-end";
    default:
      return "100% Native";
  }
}

inline std::string DescribeInternalRenderResolution(int resolution_scale, int percent) {
  percent = NormalizeInternalRenderScale(percent);
  return "Internal render resolution: " + std::to_string(percent) + "% " +
         std::to_string(InternalRenderWidth(resolution_scale, percent)) + "x" +
         std::to_string(InternalRenderHeight(resolution_scale, percent)) + " -> " +
         std::to_string(kPresentedWidth * resolution_scale) + "x" + std::to_string(kPresentedHeight * resolution_scale);
}

}  // namespace iron_man_2
