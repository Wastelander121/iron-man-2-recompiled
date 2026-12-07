#include "display_configuration.h"

#include <atomic>

#include <SDL3/SDL.h>

namespace iron_man_2 {
namespace {

std::atomic<uint64_t> g_generation{0};
std::atomic<bool> g_watching{false};

bool IsDisplayChange(uint32_t type) {
  return (type >= SDL_EVENT_DISPLAY_FIRST && type <= SDL_EVENT_DISPLAY_LAST) ||
         type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
}

bool SDLCALL OnEvent(void*, SDL_Event* event) {
  if (IsDisplayChange(event->type)) {
    g_generation.fetch_add(1, std::memory_order_relaxed);
  }
  return true;
}

}  // namespace

uint64_t DisplayConfigurationGeneration() { return g_generation.load(std::memory_order_relaxed); }

void StartDisplayConfigurationWatch() {
  if (!g_watching.exchange(true)) {
    SDL_AddEventWatch(OnEvent, nullptr);
  }
}

void StopDisplayConfigurationWatch() {
  if (g_watching.exchange(false)) {
    SDL_RemoveEventWatch(OnEvent, nullptr);
  }
}

}  // namespace iron_man_2
