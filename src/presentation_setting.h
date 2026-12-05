#pragma once

#include <array>
#include <span>
#include <string_view>

namespace iron_man_2 {

// The launcher's Letterbox / Stretch choice, stored as the ReXGlue cvar present_letterbox.
inline constexpr char kLetterboxSetting[] = "present_letterbox";

// Segment 0 is Letterbox and segment 1 is Stretch.
constexpr int LetterboxSegment(bool letterbox) {
  return letterbox ? 0 : 1;
}

constexpr bool LetterboxFromSegment(int segment) {
  return segment == 0;
}

// VSync Off allows every present mode that does not wait for the display. The Vulkan presenter takes the first allowed
// of immediate, mailbox and FIFO relaxed, so VSync On must disallow all three to leave FIFO.
inline constexpr std::array<std::string_view, 1> kWindowsVsyncOffSettings = {
    "d3d12_allow_variable_refresh_rate_and_tearing",
};

inline constexpr std::array<std::string_view, 3> kLinuxVsyncOffSettings = {
    "vulkan_allow_present_mode_immediate",
    "vulkan_allow_present_mode_mailbox",
    "vulkan_allow_present_mode_fifo_relaxed",
};

constexpr std::span<const std::string_view> VsyncOffSettingsForPlatform(bool is_windows) {
  return is_windows ? std::span<const std::string_view>(kWindowsVsyncOffSettings)
                    : std::span<const std::string_view>(kLinuxVsyncOffSettings);
}

#if defined(_WIN32)
inline constexpr std::span<const std::string_view> kVsyncOffSettings = VsyncOffSettingsForPlatform(true);
#else
inline constexpr std::span<const std::string_view> kVsyncOffSettings = VsyncOffSettingsForPlatform(false);
#endif

// Player files written before the other keys were saved hold only the first; the rest follow it unless the file sets
// them itself.
template <typename HasKey, typename SetKey>
void MatchVsyncOffSettings(std::span<const std::string_view> keys, std::string_view first_value, HasKey has_key,
                           SetKey set_key) {
  for (size_t i = 1; i < keys.size(); ++i) {
    if (!has_key(keys[i])) {
      set_key(keys[i], first_value);
    }
  }
}

enum class VulkanPresentMode { kImmediate, kMailbox, kFifoRelaxed, kFifo };

// The ReXGlue Vulkan presenter's priority (vulkan_presenter.cpp); FIFO is always available.
constexpr VulkanPresentMode SelectVulkanPresentMode(bool allow_immediate, bool allow_mailbox, bool allow_fifo_relaxed,
                                                    bool supports_immediate, bool supports_mailbox,
                                                    bool supports_fifo_relaxed) {
  if (allow_immediate && supports_immediate) {
    return VulkanPresentMode::kImmediate;
  }
  if (allow_mailbox && supports_mailbox) {
    return VulkanPresentMode::kMailbox;
  }
  if (allow_fifo_relaxed && supports_fifo_relaxed) {
    return VulkanPresentMode::kFifoRelaxed;
  }
  return VulkanPresentMode::kFifo;
}

}  // namespace iron_man_2
