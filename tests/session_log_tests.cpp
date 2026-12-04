// Session log tests: naming, handoff, inheritance and the discard policy.

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include <rex/cvar.h>

#include "hang_report.h"
#include "lifecycle.h"
#include "log_filter.h"
#include "log_path.h"
#include "session_log.h"
#include "test_isolation.h"

namespace {

namespace isolation = iron_man_2::test_isolation;
using iron_man_2::ExitClassification;

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

isolation::TestSandbox g_sandbox;

void WriteText(const std::filesystem::path& file, const std::string& text) {
  CHECK(g_sandbox.Write(file, text));
}

void UseSettings(bool detailed, bool discard) {
  CHECK(rex::cvar::SetFlagByName("detailed_logging", detailed ? "true" : "false"));
  CHECK(rex::cvar::SetFlagByName("iron_man_2_discard_normal_logs", discard ? "true" : "false"));
}

std::filesystem::path ActiveSession(const char* tag, const std::string& text = "session log\n") {
  iron_man_2::CancelSessionLogHandoff();
  iron_man_2::GlobalLifecycle().Reset();
  const std::filesystem::path log = g_sandbox.NewDir(tag) / "iron_man_2_001.log";
  WriteText(log, text);
  CHECK(rex::cvar::SetFlagByName("log_file", isolation::Utf8(log)));
  return log;
}

bool SurvivesHardExit(const std::filesystem::path& log) {
  iron_man_2::DiscardSessionLogBeforeHardExit();
  return std::filesystem::exists(log);
}

// The inherited path is then taken at once instead of waiting for this very process to end.
void ForgetHandoffParent() {
  isolation::SetEnvironment("IM2_SESSION_PARENT", "0");
}

void TestNextLogFile() {
  std::printf("sequential log file naming\n");
  const std::filesystem::path dir = g_sandbox.NewDir("im2_session_numbering");
  const auto first = iron_man_2::NextLogFile(dir, "iron_man_2");
  CHECK(first == dir / "iron_man_2_001.log");
  WriteText(first, "one");
  CHECK(iron_man_2::NextLogFile(dir, "iron_man_2") == dir / "iron_man_2_002.log");
  WriteText(dir / "iron_man_2_005.log", "five");
  WriteText(dir / "iron_man_2_note.log", "note");
  CHECK(iron_man_2::NextLogFile(dir, "iron_man_2") == dir / "iron_man_2_006.log");
}

void TestSessionIds() {
  std::printf("session identifiers\n");
  const std::string first = iron_man_2::GenerateSessionId();
  CHECK(first.size() >= 20);
  CHECK(first.find("-p") != std::string::npos);
}

void TestLogsFolder() {
  std::printf("logs folder selection\n");
  const std::filesystem::path base = g_sandbox.NewDir("im2_logs_folder");
  const std::filesystem::path active = base / "active" / "iron_man_2_001.log";
  CHECK(iron_man_2::LogsFolder(base / "port", base / "user", active, true) == active.parent_path());
  CHECK(!std::filesystem::exists(base / "port" / "logs"));
  CHECK(iron_man_2::LogsFolder(base / "port2", base / "user2", {}, false) == base / "port2" / "logs");
  CHECK(iron_man_2::LogsFolder(base / "port3", base / "user3", {}, true) == base / "port3" / "logs");
  CHECK(std::filesystem::is_directory(base / "port3" / "logs"));
  WriteText(base / "port4" / "logs", "not a directory");
  CHECK(iron_man_2::LogsFolder(base / "port4", base / "user4", {}, true) == base / "user4" / "logs");
}

void TestDefaults() {
  std::printf("logging defaults\n");
  CHECK(iron_man_2::DetailedLoggingEnabled());
  CHECK(!iron_man_2::DiscardNormalLogs());
  CHECK(!iron_man_2::MinimalLogFilterInstalled());
}

void TestSettingCombinations() {
  std::printf("detailed logging and discard setting combinations\n");
  for (const bool detailed : {true, false}) {
    for (const bool discard : {false, true}) {
      const auto log = ActiveSession("im2_session_settings");
      UseSettings(detailed, discard);
      iron_man_2::GlobalLifecycle().RecordExit(ExitClassification::kNormalGuestExit);
      CHECK(SurvivesHardExit(log) == !(discard && !detailed));
    }
  }
}

void TestExitClassifications() {
  std::printf("discard only follows a normal exit\n");
  UseSettings(false, true);
  for (const auto normal : {ExitClassification::kLauncherQuit, ExitClassification::kInGameQuit,
                            ExitClassification::kWindowClose, ExitClassification::kNormalGuestExit,
                            ExitClassification::kUpdaterRestart}) {
    const auto log = ActiveSession("im2_session_normal");
    iron_man_2::GlobalLifecycle().RecordExit(normal);
    CHECK(!SurvivesHardExit(log));
  }
  for (const auto kept : {ExitClassification::kUnknown, ExitClassification::kHandledStartupFailure,
                          ExitClassification::kTerminalRuntimeFailure, ExitClassification::kTerminalGpuFailure,
                          ExitClassification::kUnhandledNativeException,
                          ExitClassification::kUnexpectedTermination}) {
    const auto log = ActiveSession("im2_session_failure");
    iron_man_2::GlobalLifecycle().RecordExit(kept);
    CHECK(SurvivesHardExit(log));
  }
  const auto log = ActiveSession("im2_session_quit_then_failure");
  iron_man_2::GlobalLifecycle().RecordExit(ExitClassification::kLauncherQuit);
  iron_man_2::GlobalLifecycle().RecordExit(ExitClassification::kTerminalRuntimeFailure);
  CHECK(SurvivesHardExit(log));
}

void TestDiagnosticsAlwaysKept() {
  std::printf("diagnostics and paired dumps are never discarded\n");
  UseSettings(false, true);
  for (const char* marker : {"CRASH REPORT", "STARTUP FAILURE (GraphicsInit)", "GPU DEVICE LOST",
                             iron_man_2::kHangReportBegin}) {
    const auto log = ActiveSession("im2_session_marker", std::string("start\n") + marker + "\n");
    iron_man_2::GlobalLifecycle().RecordExit(ExitClassification::kNormalGuestExit);
    CHECK(SurvivesHardExit(log));
  }
  const auto log = ActiveSession("im2_session_paired_dump");
  WriteText(log.parent_path() / "iron_man_2_001.dmp", "MDMP");
  iron_man_2::GlobalLifecycle().RecordExit(ExitClassification::kNormalGuestExit);
  CHECK(SurvivesHardExit(log));
}

void TestHandedOffLogSurvives() {
  std::printf("a log handed to the next process is never discarded\n");
  const auto log = ActiveSession("im2_session_handoff_guard");
  UseSettings(false, true);
  iron_man_2::GlobalLifecycle().RecordExit(ExitClassification::kSettingsRelaunch);
  iron_man_2::BeginSessionLogHandoff();
  CHECK(SurvivesHardExit(log));
  iron_man_2::CancelSessionLogHandoff();
  CHECK(!SurvivesHardExit(log));
}

void TestHandoffInheritance() {
  std::printf("session log handoff inheritance\n");
  const auto log = ActiveSession("im2_session_inherit");
  iron_man_2::SetCurrentSessionId("test-session-123");
  iron_man_2::BeginSessionLogHandoff();
  CHECK(isolation::GetEnvironment("IM2_SESSION_LOG") == isolation::Utf8(log));
  ForgetHandoffParent();
  iron_man_2::SetCurrentSessionId("");
  const auto inherited = iron_man_2::TakeInheritedSessionLog({log.parent_path()});
  CHECK(inherited.has_value() && *inherited == log);
  CHECK(iron_man_2::CurrentSessionId() == "test-session-123");
  CHECK(isolation::GetEnvironment("IM2_SESSION_LOG").empty());
  CHECK(isolation::ReadText(log) == "session log\n");

  iron_man_2::BeginSessionLogHandoff();
  iron_man_2::CancelSessionLogHandoff();
  CHECK(!iron_man_2::TakeInheritedSessionLog({log.parent_path()}).has_value());

  iron_man_2::BeginSessionLogHandoff();
  ForgetHandoffParent();
  const auto other = g_sandbox.NewDir("im2_session_inherit_other");
  CHECK(!iron_man_2::TakeInheritedSessionLog({other}).has_value());
  iron_man_2::CancelSessionLogHandoff();
}

void TestDiscardMarkers() {
  std::printf("discard markers left by a locked log\n");
  const auto active = ActiveSession("im2_session_markers");
  const auto dir = active.parent_path();
  WriteText(dir / "iron_man_2_002.log", "normal\n");
  WriteText(dir / "iron_man_2_002.log.discard", "");
  WriteText(dir / "iron_man_2_003.log", "CRASH REPORT\n");
  WriteText(dir / "iron_man_2_003.log.discard", "");
  WriteText(dir / "iron_man_2_001.log.discard", "");
  WriteText(dir / "notes.txt", "unrelated\n");
  iron_man_2::RemoveDiscardedSessionLogs();
  CHECK(std::filesystem::exists(active));
  CHECK(!std::filesystem::exists(dir / "iron_man_2_002.log"));
  CHECK(std::filesystem::exists(dir / "iron_man_2_003.log"));
  CHECK(!std::filesystem::exists(dir / "iron_man_2_003.log.discard"));
  CHECK(std::filesystem::exists(dir / "notes.txt"));
}

void TestParentSessionExport() {
  std::printf("parent session export for updater\n");
  iron_man_2::SetCurrentSessionId("parent-session-abc");
  iron_man_2::ExportParentSessionForUpdater();
  iron_man_2::ClearParentSessionExport();
  CHECK(isolation::GetEnvironment("IM2_PARENT_SESSION_ID").empty());
  iron_man_2::ExportParentSessionForUpdater();
  iron_man_2::ConsumeParentSessionFromEnvironment();
  CHECK(iron_man_2::ParentSessionId() == "parent-session-abc");
  CHECK(isolation::GetEnvironment("IM2_PARENT_SESSION_ID").empty());
}

}  // namespace

int main() {
  isolation::ClearSessionLogEnvironment();
  TestNextLogFile();
  TestSessionIds();
  TestLogsFolder();
  TestDefaults();
  TestSettingCombinations();
  TestExitClassifications();
  TestDiagnosticsAlwaysKept();
  TestHandedOffLogSurvives();
  TestHandoffInheritance();
  TestDiscardMarkers();
  TestParentSessionExport();

  UseSettings(true, false);
  CHECK(rex::cvar::SetFlagByName("log_file", ""));
  isolation::ClearSessionLogEnvironment();
  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
