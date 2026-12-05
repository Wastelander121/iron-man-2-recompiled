#include "runtime_sdl.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace iron_man_2 {
namespace {

#define IM2_RUNTIME_SDL_NAME(name) "SDL_" #name,
constexpr const char* kNames[] = {IM2_RUNTIME_SDL_FUNCTIONS(IM2_RUNTIME_SDL_NAME)};
#undef IM2_RUNTIME_SDL_NAME

#if defined(_WIN32)

bool Resolve(RuntimeSdl& sdl) {
  const HMODULE runtime = GetModuleHandleA(IM2_RUNTIME_FILE);
  if (!runtime) {
    return false;
  }
  bool complete = true;
#define IM2_RUNTIME_SDL_RESOLVE(name)                                                       \
  sdl.name = reinterpret_cast<decltype(&SDL_##name)>(                                       \
      reinterpret_cast<void*>(GetProcAddress(runtime, "SDL_" #name)));                      \
  complete = complete && sdl.name != nullptr;
  IM2_RUNTIME_SDL_FUNCTIONS(IM2_RUNTIME_SDL_RESOLVE)
#undef IM2_RUNTIME_SDL_RESOLVE
  return complete;
}

#else

bool Resolve(RuntimeSdl& sdl) {
  sdl = BindLinkedSdl();
  return true;
}

#endif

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
