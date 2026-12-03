#pragma once

#include "game_files.h"

namespace iron_man_2 {

enum class PlayBlock {
  kNone,
  kInstalling,
  kFilesNotReady,
  kNoRuntime,  // no verified recompiled guest behind the launcher
};

inline PlayBlock EvaluatePlayGate(bool install_running, GameFiles::State files, bool guest_available) {
  if (install_running) {
    return PlayBlock::kInstalling;
  }
  if (files != GameFiles::kReady) {
    return PlayBlock::kFilesNotReady;
  }
  return guest_available ? PlayBlock::kNone : PlayBlock::kNoRuntime;
}

}  // namespace iron_man_2
