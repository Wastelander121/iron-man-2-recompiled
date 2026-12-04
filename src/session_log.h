#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "log_retention.h"

namespace iron_man_2 {

// Registers the exit finalizer once. Call after logging is initialized.
void InstallSessionLogCleanup();

// A normal exit discards this session's log only with iron_man_2_discard_normal_logs on and Detailed logging
// off. Logs with diagnostics, a paired dump, a handoff or an unclassified or failed exit are always kept.
void FinalizeSessionLog();

void PrepareHardExit();
void DiscardSessionLogBeforeHardExit();
void RemoveDiscardedSessionLogs();

// A relaunch hands the active log to the next process. Cancel when the relaunch fails.
void BeginSessionLogHandoff();
void CancelSessionLogHandoff();

// Takes the inherited path only when it is a session log inside one of `allowed_folders`.
std::optional<std::filesystem::path> TakeInheritedSessionLog(
    const std::vector<std::filesystem::path>& allowed_folders);

void SetCurrentSessionId(std::string session_id);
std::string CurrentSessionId();
std::string ParentSessionId();

void ExportParentSessionForUpdater();
void ClearParentSessionExport();
void ConsumeParentSessionFromEnvironment();

RetentionResult EnforceSessionLogRetention();

}  // namespace iron_man_2
