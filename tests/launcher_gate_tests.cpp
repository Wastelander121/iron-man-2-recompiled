#include <cstdio>
#include <string>

#include "launcher.h"
#include "launcher_quit.h"
#include "play_gate.h"

using namespace iron_man_2;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

void TestPlayGate() {
  const GameFiles::State states[] = {GameFiles::kReady, GameFiles::kMissing, GameFiles::kUnsupported,
                                     GameFiles::kIncomplete};
  for (GameFiles::State state : states) {
    for (bool installing : {false, true}) {
      for (bool guest : {false, true}) {
        const PlayBlock block = EvaluatePlayGate(installing, state, guest);
        const bool allowed = !installing && state == GameFiles::kReady && guest;
        Check((block == PlayBlock::kNone) == allowed, "Play opens only for ready files, no install and a guest");
      }
    }
  }
  Check(EvaluatePlayGate(true, GameFiles::kReady, true) == PlayBlock::kInstalling, "an install blocks Play first");
  Check(EvaluatePlayGate(false, GameFiles::kMissing, false) == PlayBlock::kFilesNotReady,
        "missing files are reported before the missing guest");
  Check(EvaluatePlayGate(false, GameFiles::kReady, false) == PlayBlock::kNoRuntime,
        "ready files without a guest never enable Play");
}

void TestLauncherVisibility() {
  Check(LauncherWanted(false, true, false, false), "files that are not ready always show the launcher");
  Check(LauncherWanted(false, false, false, false), "the player's off choice cannot hide an install");
  Check(!LauncherWanted(true, true, true, true), "the relaunch flag hides it when ready");
  Check(LauncherWanted(true, false, true, false), "Shift shows it");
  Check(LauncherWanted(true, false, false, true), "the setting shows it");
  Check(!LauncherWanted(true, false, false, false), "off hides it when ready");
}

void TestQuit() {
  Check(!LauncherQuitAllowed(true), "Escape alone does not quit");
  Check(LauncherQuitAllowed(false), "the Quit button quits");
}

}  // namespace

int main() {
  TestPlayGate();
  TestLauncherVisibility();
  TestQuit();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
