#pragma once

#include <functional>
#include <string_view>

#include "lifecycle.h"

namespace iron_man_2 {

// Session identity, exit reasons, retention and handoff as the host drives them. Logging must be initialized.
void BeginSession();
void EnterStartupPhase(StartupPhase phase);
void ReportStartupFailure(StartupPhase phase, std::string_view reason);
void RequestExit(ExitClassification classification);

// `relaunch` starts the next process on this log; the exit is recorded only when it started.
bool RelaunchSession(const std::function<bool()>& relaunch);

// `install` starts the updater, so the parent session ID must be exported before it runs.
bool RestartForUpdate(const std::function<bool()>& install);

// For a window close with a running guest, before std::_Exit skips the atexit finalizer.
void CloseSessionForWindowClose();

// Normal shutdown. A module launch that never reached the running phase is a startup failure.
void EndSession();

}  // namespace iron_man_2
