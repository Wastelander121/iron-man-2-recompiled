#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

namespace iron_man_2 {

constexpr int kPresentedWidth = 1280;
constexpr int kPresentedHeight = 720;

// The largest Render resolution the launcher offers; the renderer's own limit is higher.
constexpr int kMaxResolutionScale = 4;
// A scaled resolve buffer holds scale_x * scale_y copies of the guest memory (SharedMemory::kBufferSize).
constexpr uint64_t kScaledResolveSourceBytes = uint64_t(512) << 20;

inline int SupportedResolutionScale(int scale, int max_scale = kMaxResolutionScale) {
  return std::clamp(scale, 1, std::clamp(max_scale, 1, kMaxResolutionScale));
}

// The largest scale of both axes whose resolve buffer fits in `bytes`.
inline int MaxResolutionScaleFor(uint64_t bytes) {
  int scale = 1;
  while (scale < kMaxResolutionScale && kScaledResolveSourceBytes * uint64_t((scale + 1) * (scale + 1)) <= bytes) {
    ++scale;
  }
  return scale;
}

// Mirrors D3D12TextureCache::ClampDrawResolutionScaleToMaxSupported.
inline int MaxD3D12ResolutionScale(bool tiled_resources, uint32_t address_bits_per_resource) {
  if (!tiled_resources) {
    return 1;
  }
  return MaxResolutionScaleFor(address_bits_per_resource < 64 ? uint64_t(1) << address_bits_per_resource : ~uint64_t(0));
}

// The Render resolution dropdown entry; `original` and `recommended` arrive translated.
inline std::string ResolutionScaleLabel(int scale, std::string_view original, std::string_view recommended) {
  std::string label = scale == 1 ? std::string(original) : std::to_string(scale) + "x";
  label += " \xE2\x80\x94 " + std::to_string(kPresentedWidth * scale) + "x" + std::to_string(kPresentedHeight * scale);
  if (scale == 2) {
    label += recommended;
  }
  return label;
}

}  // namespace iron_man_2
