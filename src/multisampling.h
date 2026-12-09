#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace iron_man_2 {

enum class GraphicsBackend { kDirect3D12, kVulkan };

#if defined(_WIN32)
inline constexpr GraphicsBackend kHostBackend = GraphicsBackend::kDirect3D12;
#else
inline constexpr GraphicsBackend kHostBackend = GraphicsBackend::kVulkan;
#endif

// Host samples per pixel the render target caches give a guest render target with guest_samples samples. The guest's
// MSAA itself is the game's choice; native_2x_msaa only decides whether a 2x target stays 2x on the host.
inline uint32_t HostMsaaSamples(uint32_t guest_samples, bool native_2x_msaa, bool host_2x_supported) {
  if (guest_samples == 2 && !(native_2x_msaa && host_2x_supported)) {
    return 4;
  }
  return guest_samples;
}

// The render target path the renderer ends up with (D3D12RenderTargetCache and VulkanRenderTargetCache::Initialize):
// Direct3D 12 takes "rtv" or "rov" as set, and without one picks ROV on Intel and host render targets elsewhere;
// Vulkan uses fragment shader interlock only for "fsi". A pixel shader path the card cannot run becomes "rtv".
inline std::string EffectiveRenderTargetPath(GraphicsBackend backend, std::string_view configured,
                                             bool pixel_shader_edram_supported, bool intel_adapter) {
  std::string_view path = "rtv";
  if (backend == GraphicsBackend::kDirect3D12) {
    path = configured == "rtv" || configured == "rov" ? configured : intel_adapter ? "rov" : "rtv";
  } else if (configured == "fsi") {
    path = "fsi";
  }
  return path != "rtv" && !pixel_shader_edram_supported ? "rtv" : std::string(path);
}

// native_2x_msaa only reaches host render targets. With rasterizer-ordered views or
// fragment shader interlock the EDRAM is emulated in pixel shaders at a forced sample count.
inline bool HostRenderTargetsUsed(std::string_view effective_path) {
  return effective_path == "rtv";
}

inline std::string MsaaLauncherText(std::string_view effective_path, bool native_2x_msaa) {
  if (!HostRenderTargetsUsed(effective_path)) {
    return std::string(effective_path) + " (fixed)";
  }
  return native_2x_msaa ? "2x native" : "4x compatibility";
}

// What the renderer does with the game's 2x MSAA render targets.
inline std::string MsaaRuntimeText(std::string_view effective_path, bool native_2x_msaa) {
  if (!HostRenderTargetsUsed(effective_path)) {
    return "guest 2x as host 4x (" + std::string(effective_path) + ", fixed)";
  }
  return native_2x_msaa ? "guest 2x as host 2x (host render targets)"
                        : "guest 2x as host 4x (host render targets, compatibility)";
}

}  // namespace iron_man_2
