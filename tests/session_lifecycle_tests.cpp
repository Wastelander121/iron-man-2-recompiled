// Integration of the production session lifecycle: each scenario runs in its own headless child process.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>

#include "settings_fixture.h"
#include <rex/logging/log_category.h>
#include <rex/logging/logger.h>

#include "log_filter.h"

#include "crash_report.h"
#include "hang_report.h"
#include "hang_watchdog.h"
#include "log_filter.h"
#include "session_lifecycle.h"
#include "session_log.h"
#include "test_isolation.h"
#include "test_process.h"

namespace {

namespace isolation = iron_man_2::test_isolation;
namespace process = iron_man_2::test_process;
using iron_man_2::ExitClassification;
using iron_man_2::StartupPhase;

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

bool Has(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

std::string LineValue(const std::string& text, const std::string& key, size_t from = 0) {
  const size_t at = text.find(key, from);
  if (at == std::string::npos) {
    return {};
  }
  const size_t begin = at + key.size();
  return text.substr(begin, text.find_first_of("\r\n", begin) - begin);
}

// The same startup order as LauncherHost::OnPostInitLogging.
void StartSession(const std::filesystem::path& log, bool detailed, bool discard) {
  const std::string name = isolation::Utf8(log);
  iron_man_2::AttachSessionLog(std::filesystem::path(name));
  iron_man_2::InstallCrashReporting(name.c_str());
  iron_man_2::BeginSession();
  im2_test::SetFlag("detailed_logging", detailed ? "true" : "false");
  im2_test::SetFlag("iron_man_2_discard_normal_logs", discard ? "true" : "false");
  iron_man_2::ApplyDetailedLogging();
}

void Fault() {
  volatile int* volatile target = nullptr;
  *target = 1;
}

int Relaunched(const std::filesystem::path& dir) {
  const auto inherited = iron_man_2::TakeInheritedSessionLog({dir});
  if (!inherited) {
    return 2;
  }
  const bool kept_content = Has(isolation::ReadText(*inherited), "marker-parent");
  StartSession(*inherited, false, false);
  REXLOG_WARN("marker-child");
  const std::string session = iron_man_2::CurrentSessionId();
  iron_man_2::EndSession();
  {
    std::ofstream out(dir / "relaunched.tmp", std::ios::binary);
    out << process::ProcessId() << '\n' << (kept_content ? "kept" : "truncated") << "\nsession=" << session << '\n';
  }
  std::error_code ec;
  std::filesystem::rename(dir / "relaunched.tmp", dir / "relaunched.txt", ec);
  return ec ? 3 : 0;
}

int RunRelaunch(const std::filesystem::path& dir, bool fails) {
  REXLOG_WARN("marker-parent");
  const bool started = iron_man_2::RelaunchSession([&] {
    iron_man_2::BeginSessionLogHandoff();
    const bool ok = !fails && process::StartSelf({"relaunched", dir, "0", "0"});
    if (!ok) {
      iron_man_2::CancelSessionLogHandoff();
    }
    return ok;
  });
  if (fails) {
    iron_man_2::RequestExit(ExitClassification::kLauncherQuit);
  }
  iron_man_2::EndSession();
  return started != fails ? 0 : 4;
}

int RunUpdate(const std::filesystem::path& dir) {
  const bool restarted = iron_man_2::RestartForUpdate([&] {
    const auto child = process::RunSelf({"updated", dir, "1", "0"});
    return child.finished && child.exit_code == 0;
  });
  iron_man_2::EndSession();
  return restarted ? 0 : 5;
}

int RunFailedUpdate() {
  bool exported = false;
  const bool restarted = iron_man_2::RestartForUpdate([&] {
    exported = isolation::GetEnvironment("IM2_PARENT_SESSION_ID") == iron_man_2::CurrentSessionId();
    return false;
  });
  const bool cleared = isolation::GetEnvironment("IM2_PARENT_SESSION_ID").empty();
  iron_man_2::RequestExit(ExitClassification::kLauncherQuit);
  iron_man_2::EndSession();
  return !restarted && exported && cleared ? 0 : 6;
}

[[noreturn]] void CloseWindowWhileGuestLogs() {
  iron_man_2::EnterStartupPhase(StartupPhase::kRunning);
  std::atomic<bool> stop{false};
  std::thread guest([&] {
    while (!stop) {
      REXLOG_INFO("guest thread still logging");
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  iron_man_2::CloseSessionForWindowClose();
  stop = true;
  guest.join();
  std::_Exit(0);
}

int RunHang(const std::filesystem::path& log) {
  iron_man_2::EnterStartupPhase(StartupPhase::kRunning);
  std::atomic<bool> stop{false};
  std::thread worker([&] {
    while (!stop) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  });
  const bool written = iron_man_2::WriteHangReport(log, "test stall", {"state-line"}, "fingerprint-test");
  stop = true;
  worker.join();
  iron_man_2::RequestExit(ExitClassification::kNormalGuestExit);
  iron_man_2::EndSession();
#if defined(_WIN32)
  return written ? 0 : 7;
#else
  return written ? 7 : 0;
#endif
}

int Child(const std::string& mode, const std::filesystem::path& dir, bool detailed, bool discard) {
  process::SilenceFaultDialogs();
  if (!isolation::ValidateIsolatedTestRoot(dir, isolation::RepoRoot())) {
    return 90;
  }
  if (mode == "relaunched") {
    return Relaunched(dir);
  }
  const char* name = mode == "updated"     ? "iron_man_2_002.log"
                     : mode == "retention" ? "iron_man_2_200.log"
                                           : "iron_man_2_001.log";
  StartSession(dir / name, detailed, discard);

  if (mode == "retention" || mode == "unclassified") {
    return 0;
  }
  if (mode == "normal" || mode == "updated") {
    iron_man_2::EnterStartupPhase(StartupPhase::kRunning);
    iron_man_2::RequestExit(ExitClassification::kNormalGuestExit);
    iron_man_2::EndSession();
    return 0;
  }
  if (mode == "quit") {
    iron_man_2::EnterStartupPhase(StartupPhase::kLauncherUi);
    iron_man_2::RequestExit(ExitClassification::kLauncherQuit);
    iron_man_2::EndSession();
    return 0;
  }
  if (mode == "startup-failure") {
    iron_man_2::ReportStartupFailure(StartupPhase::kGraphicsInit, "Graphics unavailable");
    iron_man_2::EndSession();
    return 0;
  }
  if (mode == "launch-failed") {
    iron_man_2::EnterStartupPhase(StartupPhase::kGuestExecution);
    iron_man_2::EndSession();
    return 0;
  }
  if (mode == "quit-then-failure") {
    iron_man_2::RequestExit(ExitClassification::kLauncherQuit);
    iron_man_2::ReportStartupFailure(StartupPhase::kShutdown, "Teardown failed");
    iron_man_2::EndSession();
    return 0;
  }
  if (mode == "window-close") {
    CloseWindowWhileGuestLogs();
  }
  if (mode == "abort") {
    iron_man_2::EnterStartupPhase(StartupPhase::kRunning);
    iron_man_2::RequestExit(ExitClassification::kLauncherQuit);
    std::abort();
  }
  if (mode == "fault") {
    iron_man_2::EnterStartupPhase(StartupPhase::kRunning);
    Fault();
  }
  if (mode == "shutdown-fault") {
    iron_man_2::RequestExit(ExitClassification::kNormalGuestExit);
    iron_man_2::EndSession();
    Fault();
  }
  if (mode == "relaunch" || mode == "relaunch-fails") {
    return RunRelaunch(dir, mode == "relaunch-fails");
  }
  if (mode == "update") {
    return RunUpdate(dir);
  }
  if (mode == "update-fails") {
    return RunFailedUpdate();
  }
  if (mode == "hang") {
    return RunHang(dir / name);
  }
  return 91;
}

struct Scenario {
  std::filesystem::path dir;
  std::filesystem::path log;
  process::ChildResult result;

  bool succeeded() const { return result.finished && result.exit_code == 0; }
};

Scenario Run(const char* mode, bool detailed, bool discard) {
  Scenario scenario;
  scenario.dir = g_sandbox.NewDir("im2_lifecycle");
  scenario.log = scenario.dir / "iron_man_2_001.log";
  scenario.result = process::RunSelf({mode, scenario.dir, detailed ? "1" : "0", discard ? "1" : "0"});
  return scenario;
}

void TestNormalExits() {
  std::printf("normal exits follow the discard setting\n");
  for (const char* mode : {"normal", "quit", "window-close"}) {
    for (const bool detailed : {true, false}) {
      for (const bool discard : {false, true}) {
        const Scenario run = Run(mode, detailed, discard);
        CHECK(run.succeeded());
        const bool removed = discard && !detailed;
        CHECK(std::filesystem::exists(run.log) == !removed);
        if (!removed) {
          const std::string text = isolation::ReadText(run.log);
          CHECK(Has(text, "Session ID: "));
          CHECK(Has(text, "Session exit: "));
          CHECK(!Has(text, "CRASH REPORT"));
        }
      }
    }
  }
  const Scenario run = Run("window-close", true, false);
  CHECK(Has(isolation::ReadText(run.log), "Session exit: WindowClose"));
}

void TestFailuresAreKept() {
  std::printf("startup failures and unclassified ends keep the log\n");
  const Scenario unclassified = Run("unclassified", false, true);
  CHECK(unclassified.succeeded() && std::filesystem::exists(unclassified.log));

  for (const char* mode : {"startup-failure", "launch-failed", "quit-then-failure"}) {
    const Scenario run = Run(mode, false, true);
    CHECK(run.succeeded());
    const std::string text = isolation::ReadText(run.log);
    CHECK(Has(text, "STARTUP FAILURE ("));
    CHECK(Has(text, "Session exit: HandledStartupFailure"));
    CHECK(!std::filesystem::exists(run.dir / "iron_man_2_001.dmp"));
  }
}

void TestFatalEnds() {
  std::printf("fatal ends keep the log and its crash report\n");
  struct Case {
    const char* mode;
    uint32_t exit_code;
    const char* phase;
  };
  for (const Case& test : {Case{"abort", process::AbortExitCode(), "Running"},
                           Case{"fault", process::AccessViolationExitCode(), "Running"},
                           Case{"shutdown-fault", process::AccessViolationExitCode(), "Shutdown"}}) {
    const Scenario run = Run(test.mode, false, true);
    CHECK(run.result.finished && run.result.exit_code == test.exit_code);
    const std::string text = isolation::ReadText(run.log);
    const size_t report = text.find("CRASH REPORT");
    CHECK(report != std::string::npos);
    const std::string id = LineValue(text, "Session ID: ");
    CHECK(!id.empty() && report != std::string::npos && LineValue(text, "Session ID: ", report) == id);
    CHECK(report != std::string::npos && LineValue(text, "Lifecycle phase: ", report) == test.phase);
  }
}

void TestRelaunch() {
  std::printf("relaunch hands the same log and session to the next process\n");
  const Scenario run = Run("relaunch", false, true);
  CHECK(run.succeeded());
  const auto done = run.dir / "relaunched.txt";
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
  while (!std::filesystem::exists(done) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  const std::string result = isolation::ReadText(done);
  CHECK(Has(result, "\nkept\n"));
  const unsigned long pid = std::strtoul(result.c_str(), nullptr, 10);
  CHECK(pid != 0 && process::WaitForProcessEnd(pid, std::chrono::seconds(30)));
  const std::string text = isolation::ReadText(run.log);
  const std::string id = LineValue(text, "Session ID: ");
  CHECK(Has(text, "marker-parent"));
  CHECK(Has(text, "marker-child"));
  CHECK(Has(text, "Session exit: SettingsRelaunch"));
  CHECK(!id.empty() && LineValue(result, "session=") == id);

  const Scenario failed = Run("relaunch-fails", false, true);
  CHECK(failed.succeeded());
  CHECK(!std::filesystem::exists(failed.log));
}

void TestUpdaterRestart() {
  std::printf("updater restart links the two sessions\n");
  const Scenario run = Run("update", true, false);
  CHECK(run.succeeded());
  const std::string parent = isolation::ReadText(run.log);
  const std::string child = isolation::ReadText(run.dir / "iron_man_2_002.log");
  const std::string id = LineValue(parent, "Session ID: ");
  CHECK(Has(parent, "Session exit: UpdaterRestart"));
  CHECK(!id.empty() && LineValue(child, "Session parent: ") == id);

  const Scenario failed = Run("update-fails", false, true);
  CHECK(failed.succeeded());
  CHECK(!std::filesystem::exists(failed.log));
}

void TestRetentionAtSessionStart() {
  std::printf("session start applies retention\n");
  const auto dir = g_sandbox.NewDir("im2_lifecycle_retention");
  for (int i = 100; i < 115; ++i) {
    CHECK(g_sandbox.Write(dir / ("iron_man_2_" + std::to_string(i) + ".log"), "old session\n"));
  }
  CHECK(g_sandbox.Write(dir / "iron_man_2_050.log", "CRASH REPORT\n"));
  CHECK(g_sandbox.Write(dir / "keep.txt", "unrelated\n"));
  const auto result = process::RunSelf({"retention", dir, "1", "0"});
  CHECK(result.finished && result.exit_code == 0);
  size_t logs = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    logs += entry.path().extension() == ".log" ? 1 : 0;
  }
  CHECK(logs == 11);
  CHECK(std::filesystem::exists(dir / "iron_man_2_050.log"));
  CHECK(std::filesystem::exists(dir / "iron_man_2_200.log"));
  CHECK(std::filesystem::exists(dir / "keep.txt"));
}

void TestHangReport() {
  std::printf("hang report is appended and keeps the log\n");
  const Scenario run = Run("hang", false, true);
  CHECK(run.succeeded());
#if defined(_WIN32)
  const std::string text = isolation::ReadText(run.log);
  CHECK(Has(text, iron_man_2::kHangReportBegin));
  CHECK(Has(text, iron_man_2::kHangReportEnd));
  CHECK(Has(text, "Reason: test stall"));
  CHECK(Has(text, "Runtime fingerprint: fingerprint-test"));
  CHECK(Has(text, "Startup phase: Running"));
  CHECK(Has(text, "state-line"));
  CHECK(Has(text, "Threads ("));
#endif
}

void TestHangMonitor() {
  std::printf("hang monitor thresholds\n");
  using std::chrono::seconds;
  const std::chrono::steady_clock::time_point start{seconds(1000)};
  iron_man_2::HangMonitor monitor;
  iron_man_2::HangSample sample;
  sample.guest_frames = 5;
  CHECK(!monitor.Update(sample, start).frames_stalled);
  CHECK(!monitor.Update(sample, start + seconds(9)).frames_stalled);
  CHECK(monitor.Update(sample, start + seconds(10)).frames_stalled);
  CHECK(!monitor.Update(sample, start + seconds(30)).frames_stalled);
  sample.guest_frames = 6;
  CHECK(!monitor.Update(sample, start + seconds(31)).frames_stalled);
  sample.foreground = false;
  CHECK(!monitor.Update(sample, start + seconds(80)).frames_stalled);
  sample.window_answers = false;
  CHECK(monitor.Update(sample, start + seconds(81)).window_hung);
  CHECK(!monitor.Update(sample, start + seconds(82)).window_hung);
  const uint64_t frames = iron_man_2::GuestFrameCount();
  iron_man_2::NoteGuestFrame();
  CHECK(iron_man_2::GuestFrameCount() == frames + 1);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 5) {
    return Child(argv[1], argv[2], std::string(argv[3]) == "1", std::string(argv[4]) == "1");
  }
  isolation::ClearSessionLogEnvironment();
  TestHangMonitor();
  TestNormalExits();
  TestFailuresAreKept();
  TestFatalEnds();
  TestRelaunch();
  TestUpdaterRestart();
  TestRetentionAtSessionStart();
  TestHangReport();

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
