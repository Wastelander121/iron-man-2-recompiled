#include "session_lifecycle.h"

#include <string>

#include <rex/logging/logger.h>
#include <rex/logging/log_category.h>

#include "crash_report.h"
#include "log_path.h"
#include "session_log.h"

namespace iron_man_2 {
namespace {

void LogExitSummary() {
  REXLOG_INFO("Session exit: {}", ExitClassificationName(GlobalLifecycle().exit_classification()));
}

}  // namespace

void BeginSession() {
  EnterStartupPhase(StartupPhase::kLoggingInit);
  ConsumeParentSessionFromEnvironment();
  if (CurrentSessionId().empty()) {
    SetCurrentSessionId(GenerateSessionId());
  }
  const std::string id = CurrentSessionId();
  SetCrashSessionId(id.c_str());
  InstallSessionLogCleanup();
  RemoveDiscardedSessionLogs();
  REXLOG_INFO("Session ID: {}", id);
  if (const std::string parent = ParentSessionId(); !parent.empty()) {
    REXLOG_INFO("Session parent: {}", parent);
  }
  const RetentionResult retention = EnforceSessionLogRetention();
  if (retention.rejected_unsafe_dir) {
    REXLOG_WARN("Session log retention skipped: the log folder is not safe to prune");
  } else if (retention.removed_files != 0 || retention.failed_removals != 0) {
    REXLOG_INFO("Session log retention: {} files removed, {} could not be removed", retention.removed_files,
                retention.failed_removals);
  }
}

void EnterStartupPhase(StartupPhase phase) {
  GlobalLifecycle().SetStartupPhase(phase);
  GlobalLifecycle().RecordSubsystemTransition(StartupPhaseName(phase));
}

void ReportStartupFailure(StartupPhase phase, std::string_view reason) {
  GlobalLifecycle().RecordStartupFailure(phase, reason);
  REXLOG_ERROR("STARTUP FAILURE ({}): {}", StartupPhaseName(phase), reason);
  REX_LOGGER().Flush();
}

void RequestExit(ExitClassification classification) {
  if (GlobalLifecycle().RecordExit(classification)) {
    REXLOG_INFO("Session exit requested: {}", ExitClassificationName(classification));
  }
}

bool RelaunchSession(const std::function<bool()>& relaunch) {
  if (!relaunch()) {
    return false;
  }
  RequestExit(ExitClassification::kSettingsRelaunch);
  return true;
}

bool RestartForUpdate(const std::function<bool()>& install) {
  ExportParentSessionForUpdater();
  if (!install()) {
    ClearParentSessionExport();
    return false;
  }
  RequestExit(ExitClassification::kUpdaterRestart);
  return true;
}

void CloseSessionForWindowClose() {
  RequestExit(ExitClassification::kWindowClose);
  REXLOG_INFO("Window closing with an active guest, exiting process.");
  LogExitSummary();
  DiscardSessionLogBeforeHardExit();
  PrepareHardExit();
}

void EndSession() {
  if (GlobalLifecycle().startup_phase() == StartupPhase::kGuestExecution) {
    ReportStartupFailure(StartupPhase::kGuestExecution, "The game module did not launch");
  }
  RequestExit(ExitClassification::kNormalGuestExit);
  EnterStartupPhase(StartupPhase::kShutdown);
  LogExitSummary();
}

}  // namespace iron_man_2
