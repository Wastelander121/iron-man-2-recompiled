#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace iron_man_2 {

enum class ButtonPromptStyle : uint8_t {
  kXbox = 0,
  kPlayStation = 1,
};

enum class ControllerFamily : uint8_t {
  kUnknown = 0,
  kXbox = 1,
  kPlayStation = 2,
  kGeneric = 3,
};

// Mirrors SDL3 SDL_GamepadType enum values without requiring SDL headers in pure-logic tests.
inline constexpr int kSdlGamepadTypeUnknown = 0;
inline constexpr int kSdlGamepadTypeStandard = 1;
inline constexpr int kSdlGamepadTypeXbox360 = 2;
inline constexpr int kSdlGamepadTypeXboxOne = 3;
inline constexpr int kSdlGamepadTypePS3 = 4;
inline constexpr int kSdlGamepadTypePS4 = 5;
inline constexpr int kSdlGamepadTypePS5 = 6;
inline constexpr int kSdlGamepadTypeNintendoSwitchPro = 7;
inline constexpr int kSdlGamepadTypeNintendoSwitchJoyConLeft = 8;
inline constexpr int kSdlGamepadTypeNintendoSwitchJoyConRight = 9;
inline constexpr int kSdlGamepadTypeNintendoSwitchJoyConPair = 10;
inline constexpr int kSdlGamepadTypeGameCube = 11;

inline std::string LowerAscii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

inline ControllerFamily ControllerFamilyFromSdlType(int sdl_gamepad_type, std::string_view fallback_name = {}) {
  switch (sdl_gamepad_type) {
    case kSdlGamepadTypeXbox360:
    case kSdlGamepadTypeXboxOne:
      return ControllerFamily::kXbox;
    case kSdlGamepadTypePS3:
    case kSdlGamepadTypePS4:
    case kSdlGamepadTypePS5:
      return ControllerFamily::kPlayStation;
    case kSdlGamepadTypeNintendoSwitchPro:
    case kSdlGamepadTypeNintendoSwitchJoyConLeft:
    case kSdlGamepadTypeNintendoSwitchJoyConRight:
    case kSdlGamepadTypeNintendoSwitchJoyConPair:
    case kSdlGamepadTypeGameCube:
      return ControllerFamily::kGeneric;
    case kSdlGamepadTypeStandard:
    case kSdlGamepadTypeUnknown:
    default:
      break;
  }
  if (!fallback_name.empty()) {
    const std::string lower = LowerAscii(fallback_name);
    if (lower.find("dualsense") != std::string::npos || lower.find("dualshock") != std::string::npos ||
        lower.find("playstation") != std::string::npos || lower.find("ps4") != std::string::npos ||
        lower.find("ps5") != std::string::npos || lower.find("ps3") != std::string::npos) {
      return ControllerFamily::kPlayStation;
    }
    if (lower.find("xbox") != std::string::npos || lower.find("xinput") != std::string::npos) {
      return ControllerFamily::kXbox;
    }
  }
  return sdl_gamepad_type == kSdlGamepadTypeStandard ? ControllerFamily::kGeneric : ControllerFamily::kUnknown;
}

inline ButtonPromptStyle StyleForControllerFamily(ControllerFamily family) {
  return family == ControllerFamily::kPlayStation ? ButtonPromptStyle::kPlayStation : ButtonPromptStyle::kXbox;
}

enum class PromptButton {
  kA,
  kB,
  kX,
  kY,
  kLB,
  kRB,
  kLT,
  kRT,
  kLStick,
  kRStick,
  kDPad,
  kStart,
  kBack,
};

inline const char* PromptButtonLabel(PromptButton button, ButtonPromptStyle style) {
  if (style == ButtonPromptStyle::kPlayStation) {
    switch (button) {
      case PromptButton::kA:
        return "Cross";
      case PromptButton::kB:
        return "Circle";
      case PromptButton::kX:
        return "Square";
      case PromptButton::kY:
        return "Triangle";
      case PromptButton::kLB:
        return "L1";
      case PromptButton::kRB:
        return "R1";
      case PromptButton::kLT:
        return "L2";
      case PromptButton::kRT:
        return "R2";
      case PromptButton::kLStick:
        return "L3";
      case PromptButton::kRStick:
        return "R3";
      case PromptButton::kDPad:
        return "D-Pad";
      case PromptButton::kStart:
        return "Options";
      case PromptButton::kBack:
        return "Share";
    }
  }
  switch (button) {
    case PromptButton::kA:
      return "A";
    case PromptButton::kB:
      return "B";
    case PromptButton::kX:
      return "X";
    case PromptButton::kY:
      return "Y";
    case PromptButton::kLB:
      return "LB";
    case PromptButton::kRB:
      return "RB";
    case PromptButton::kLT:
      return "LT";
    case PromptButton::kRT:
      return "RT";
    case PromptButton::kLStick:
      return "LS";
    case PromptButton::kRStick:
      return "RS";
    case PromptButton::kDPad:
      return "D-Pad";
    case PromptButton::kStart:
      return "Start";
    case PromptButton::kBack:
      return "Back";
  }
  return "";
}

// Process-local state shared by the launcher and runtime overlays: prompts follow the controller used last.
namespace button_prompts_detail {

inline std::atomic<uint8_t>& GlobalActiveStyle() {
  static std::atomic<uint8_t> style{static_cast<uint8_t>(ButtonPromptStyle::kXbox)};
  return style;
}

}  // namespace button_prompts_detail

// Only meaningful controller activity should call this; idle drift or hotplug must not change the prompts.
inline void NoteActiveControllerFamily(ControllerFamily family) {
  if (family != ControllerFamily::kUnknown) {
    button_prompts_detail::GlobalActiveStyle().store(static_cast<uint8_t>(StyleForControllerFamily(family)),
                                                     std::memory_order_relaxed);
  }
}

inline ButtonPromptStyle CurrentButtonPromptStyle() {
  return static_cast<ButtonPromptStyle>(button_prompts_detail::GlobalActiveStyle().load(std::memory_order_relaxed));
}

}  // namespace iron_man_2
