#pragma once

#include "game_files.h"

namespace iron_man_2 {

enum class PlayBlock {
  kNone,
  kInstalling,
  kFilesNotReady,
  kNoRuntime,          // no verified recompiled guest behind the launcher
  kDetectingGraphics,  // the graphics card list is being found, or found again after a hardware change
};

inline PlayBlock EvaluatePlayGate(bool install_running, GameFiles::State files, bool guest_available,
                                  bool graphics_detecting = false) {
  if (install_running) {
    return PlayBlock::kInstalling;
  }
  if (files != GameFiles::kReady) {
    return PlayBlock::kFilesNotReady;
  }
  if (!guest_available) {
    return PlayBlock::kNoRuntime;
  }
  return graphics_detecting ? PlayBlock::kDetectingGraphics : PlayBlock::kNone;
}

}  // namespace iron_man_2
