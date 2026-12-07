#pragma once

#include <SDL3/SDL.h>

#include <span>

namespace iron_man_2 {

#define IM2_RUNTIME_SDL_FUNCTIONS(X)                                                                              \
  X(InitSubSystem) X(QuitSubSystem) X(GetError) X(free) X(UpdateGamepads) X(PeepEvents) X(GetGamepads)            \
  X(OpenGamepad) X(CloseGamepad) X(GetGamepadID) X(GetGamepadButton) X(GetGamepadAxis) X(GetGamepadName)          \
  X(GetGamepadType) X(AddGamepadMappingsFromFile) X(GetJoysticks) X(IsGamepad) X(GetJoystickGUIDForID)            \
  X(GUIDToString) X(GetJoystickNameForID) X(GetJoystickVendorForID) X(GetJoystickProductForID)

// The SDL instance the runtime runs on: the program links the shared SDL3 library that the runtime's input driver
// loads, so one SDL owns the controllers.
struct RuntimeSdl {
#define IM2_RUNTIME_SDL_MEMBER(name) decltype(&SDL_##name) name = nullptr;
  IM2_RUNTIME_SDL_FUNCTIONS(IM2_RUNTIME_SDL_MEMBER)
#undef IM2_RUNTIME_SDL_MEMBER
};

// The runtime's SDL, which is the linked one.
const RuntimeSdl* GetRuntimeSdl();

// The SDL linked into this program.
RuntimeSdl BindLinkedSdl();

std::span<const char* const> RuntimeSdlFunctionNames();

}  // namespace iron_man_2
