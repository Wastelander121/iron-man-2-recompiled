#include "sdl_pads.h"

#include <algorithm>

namespace iron_man_2 {
namespace {

constexpr int kStickDeadZone = 7849;

// SDL's Y axis points down.
struct StickDirection {
  SDL_GamepadAxis axis;
  int sign;
};
constexpr std::array<StickDirection, kNavStickCount> kSticks = {{
    {SDL_GAMEPAD_AXIS_LEFTX, -1},
    {SDL_GAMEPAD_AXIS_LEFTX, 1},
    {SDL_GAMEPAD_AXIS_LEFTY, -1},
    {SDL_GAMEPAD_AXIS_LEFTY, 1},
}};

bool IsDeviceEvent(Uint32 type) {
  return type == SDL_EVENT_JOYSTICK_ADDED || type == SDL_EVENT_JOYSTICK_REMOVED ||
         type == SDL_EVENT_GAMEPAD_ADDED || type == SDL_EVENT_GAMEPAD_REMOVED;
}

}  // namespace

float NavStickAmount(int value) {
  return std::clamp(float(value - kStickDeadZone) / float(32767 - kStickDeadZone), 0.0f, 1.0f);
}

bool SdlPadSet::Open() {
  if (!subsystem_) {
    subsystem_ = sdl_.InitSubSystem(SDL_INIT_GAMEPAD);
  }
  return subsystem_;
}

void SdlPadSet::Close() {
  for (const Pad& pad : pads_) {
    sdl_.CloseGamepad(pad.handle);
  }
  pads_.clear();
  if (subsystem_) {
    sdl_.QuitSubSystem(SDL_INIT_GAMEPAD);
    subsystem_ = false;
  }
}

bool SdlPadSet::Sync() {
  if (!subsystem_) {
    return false;
  }
  sdl_.UpdateGamepads();
  // Only the controllers' events: the window's stay queued for the window.
  bool changed = false;
  SDL_Event event;
  while (sdl_.PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_FINGER_DOWN - 1) > 0) {
    changed = changed || IsDeviceEvent(event.type);
  }
  // The connected set decides, not the queue: while the game runs its input driver flushes these events.
  int count = 0;
  SDL_JoystickID* ids = sdl_.GetGamepads(&count);
  const auto connected = [&](SDL_JoystickID id) { return ids && std::find(ids, ids + count, id) != ids + count; };
  for (auto it = pads_.begin(); it != pads_.end();) {
    if (connected(it->id)) {
      ++it;
      continue;
    }
    sdl_.CloseGamepad(it->handle);
    it = pads_.erase(it);
    changed = true;
  }
  for (int i = 0; ids && i < count; ++i) {
    const bool tracked =
        std::any_of(pads_.begin(), pads_.end(), [&](const Pad& pad) { return pad.id == ids[i]; });
    if (tracked) {
      continue;
    }
    if (SDL_Gamepad* handle = sdl_.OpenGamepad(ids[i])) {
      pads_.push_back({handle, ids[i], false});
      changed = true;
    }
  }
  sdl_.free(ids);
  return changed;
}

NavState SdlPadSet::Read(bool* took_over) {
  NavState state;
  if (took_over) {
    *took_over = false;
  }
  for (Pad& pad : pads_) {
    bool used = false;
    for (size_t i = 0; i < kNavButtons.size(); ++i) {
      const bool down = sdl_.GetGamepadButton(pad.handle, kNavButtons[i]);
      used = used || down;
      state.down[i] = state.down[i] || down;
    }
    for (size_t i = 0; i < kSticks.size(); ++i) {
      const float amount = NavStickAmount(kSticks[i].sign * int(sdl_.GetGamepadAxis(pad.handle, kSticks[i].axis)));
      used = used || amount > 0.0f;
      state.amount[i] = std::max(state.amount[i], amount);
    }
    // Only a pad that starts being used takes over, so two pads held at once do not alternate.
    if (used && !pad.used) {
      const char* name = sdl_.GetGamepadName(pad.handle);
      last_family_ = ControllerFamilyFromSdlType(int(sdl_.GetGamepadType(pad.handle)), name ? name : "");
      if (took_over) {
        *took_over = true;
      }
    }
    pad.used = used;
  }
  return state;
}

int LoadGamepadMappings(const RuntimeSdl& sdl, const char* utf8_path, std::string* error) {
  const int added = sdl.AddGamepadMappingsFromFile(utf8_path);
  if (added < 0 && error) {
    const char* text = sdl.GetError();
    *error = text ? text : "";
  }
  return added;
}

std::vector<UnmappedJoystick> ListUnmappedJoysticks(const RuntimeSdl& sdl) {
  std::vector<UnmappedJoystick> unmapped;
  int count = 0;
  SDL_JoystickID* ids = sdl.GetJoysticks(&count);
  for (int i = 0; ids && i < count; ++i) {
    const SDL_JoystickID id = ids[i];
    if (sdl.IsGamepad(id)) {
      continue;
    }
    char guid[33] = "";
    sdl.GUIDToString(sdl.GetJoystickGUIDForID(id), guid, int(sizeof(guid)));
    const char* name = sdl.GetJoystickNameForID(id);
    unmapped.push_back({name ? name : "", guid, sdl.GetJoystickVendorForID(id), sdl.GetJoystickProductForID(id)});
  }
  sdl.free(ids);
  return unmapped;
}

bool UnmappedJoystickTracker::FirstSight(std::string_view guid) {
  if (std::find(guids_.begin(), guids_.end(), guid) != guids_.end()) {
    return false;
  }
  if (guids_.size() == kMaxTracked) {
    guids_.erase(guids_.begin());
  }
  guids_.emplace_back(guid);
  return true;
}

}  // namespace iron_man_2
