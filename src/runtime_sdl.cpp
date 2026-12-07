#include "runtime_sdl.h"

namespace iron_man_2 {
namespace {

#define IM2_RUNTIME_SDL_NAME(name) "SDL_" #name,
constexpr const char* kNames[] = {IM2_RUNTIME_SDL_FUNCTIONS(IM2_RUNTIME_SDL_NAME)};
#undef IM2_RUNTIME_SDL_NAME

bool Resolve(RuntimeSdl& sdl) {
  sdl = BindLinkedSdl();
  return true;
}

}  // namespace

RuntimeSdl BindLinkedSdl() {
  RuntimeSdl sdl;
#define IM2_RUNTIME_SDL_BIND(name) sdl.name = &SDL_##name;
  IM2_RUNTIME_SDL_FUNCTIONS(IM2_RUNTIME_SDL_BIND)
#undef IM2_RUNTIME_SDL_BIND
  return sdl;
}

const RuntimeSdl* GetRuntimeSdl() {
  static const RuntimeSdl* const resolved = [] {
    static RuntimeSdl sdl;
    return Resolve(sdl) ? &sdl : nullptr;
  }();
  return resolved;
}

std::span<const char* const> RuntimeSdlFunctionNames() {
  return kNames;
}

}  // namespace iron_man_2
