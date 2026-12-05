#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "controller_glyphs.h"
#include "runtime_sdl.h"

namespace iron_man_2 {

// Start, Back, the four face buttons by position and the d-pad; SDL names face buttons by position, so a
// PlayStation pad's cross is south like an Xbox pad's A.
inline constexpr std::array<SDL_GamepadButton, 10> kNavButtons = {
    SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,       SDL_GAMEPAD_BUTTON_SOUTH,
    SDL_GAMEPAD_BUTTON_EAST,      SDL_GAMEPAD_BUTTON_WEST,       SDL_GAMEPAD_BUTTON_NORTH,
    SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_UP,
    SDL_GAMEPAD_BUTTON_DPAD_DOWN,
};

// Left stick left, right, up and down.
inline constexpr size_t kNavStickCount = 4;

struct NavState {
  std::array<bool, kNavButtons.size()> down{};
  std::array<float, kNavStickCount> amount{};
};

// The launcher's stick dead zone (XInput's) mapped to a 0..1 amount.
float NavStickAmount(int value);

// Every controller the runtime's SDL reports as a gamepad, each opened once and kept in step with hotplug.
class SdlPadSet {
 public:
  explicit SdlPadSet(const RuntimeSdl& sdl) : sdl_(sdl) {}
  ~SdlPadSet() { Close(); }
  SdlPadSet(const SdlPadSet&) = delete;
  SdlPadSet& operator=(const SdlPadSet&) = delete;

  bool Open();
  void Close();
  bool is_open() const { return subsystem_; }
  size_t size() const { return pads_.size(); }

  // Refreshes the pads' state and their set; true when a controller arrived or left.
  bool Sync();

  // The union of every pad, so any of them navigates and one held by two backends counts once. took_over is set
  // when a pad started producing input, which makes it the last used.
  NavState Read(bool* took_over = nullptr);

  // The family of the pad that most recently started producing input; kUnknown before any.
  ControllerFamily last_family() const { return last_family_; }

 private:
  struct Pad {
    SDL_Gamepad* handle = nullptr;
    SDL_JoystickID id = 0;
    bool used = false;
  };

  const RuntimeSdl& sdl_;
  std::vector<Pad> pads_;
  ControllerFamily last_family_ = ControllerFamily::kUnknown;
  bool subsystem_ = false;
};

// SDL_AddGamepadMappingsFromFile on the given instance: the mappings added, or -1 with the error.
int LoadGamepadMappings(const RuntimeSdl& sdl, const char* utf8_path, std::string* error);

struct UnmappedJoystick {
  std::string name;
  std::string guid;
  uint16_t vendor = 0;
  uint16_t product = 0;
};

// Joysticks SDL sees but cannot use as a gamepad for lack of a mapping.
std::vector<UnmappedJoystick> ListUnmappedJoysticks(const RuntimeSdl& sdl);

// Bounded; keyed by GUID so reconnecting the same model does not log again.
class UnmappedJoystickTracker {
 public:
  static constexpr size_t kMaxTracked = 32;

  bool FirstSight(std::string_view guid);
  size_t count() const { return guids_.size(); }

 private:
  std::vector<std::string> guids_;
};

}  // namespace iron_man_2
