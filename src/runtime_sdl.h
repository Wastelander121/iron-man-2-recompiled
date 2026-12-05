#pragma once

#include <SDL3/SDL.h>

#include <span>

namespace iron_man_2 {

#define IM2_RUNTIME_SDL_FUNCTIONS(X)                                                                              \
  X(InitSubSystem) X(QuitSubSystem) X(GetError) X(free) X(UpdateGamepads) X(PeepEvents) X(GetGamepads)            \
  X(OpenGamepad) X(CloseGamepad) X(GetGamepadID) X(GetGamepadButton) X(GetGamepadAxis) X(GetGamepadName)          \
  X(GetGamepadType) X(AddGamepadMappingsFromFile) X(GetJoysticks) X(IsGamepad) X(GetJoystickGUIDForID)            \
  X(GUIDToString) X(GetJoystickNameForID) X(GetJoystickVendorForID) X(GetJoystickProductForID)

// The SDL instance the runtime runs on. On Windows rexruntime.dll and this program each link SDL statically, so
// calling SDL directly here would start a second instance with its own controllers; patch 0186 exports these from
// the DLL instead. Elsewhere the program and the runtime already share one SDL.
struct RuntimeSdl {
#define IM2_RUNTIME_SDL_MEMBER(name) decltype(&SDL_##name) name = nullptr;
  IM2_RUNTIME_SDL_FUNCTIONS(IM2_RUNTIME_SDL_MEMBER)
#undef IM2_RUNTIME_SDL_MEMBER
};

// Null when the loaded runtime lacks an export, so callers fall back instead of starting a second SDL.
const RuntimeSdl* GetRuntimeSdl();

// The SDL linked into this program, which is the runtime's own everywhere but Windows.
RuntimeSdl BindLinkedSdl();

std::span<const char* const> RuntimeSdlFunctionNames();

}  // namespace iron_man_2
