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
#include <vector>

#if defined(__linux__)
#include <csignal>
#include <sys/syscall.h>
#include <unistd.h>
#endif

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
#if defined(_WIN32) || defined(__linux__)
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
#if defined(_WIN32) || defined(__linux__)
  const std::string text = isolation::ReadText(run.log);
  CHECK(Has(text, iron_man_2::kHangReportBegin));
  CHECK(Has(text, iron_man_2::kHangReportEnd));
  CHECK(Has(text, "Reason: test stall"));
  CHECK(Has(text, "Runtime fingerprint: fingerprint-test"));
  CHECK(Has(text, "Startup phase: Running"));
  CHECK(Has(text, "state-line"));
  CHECK(Has(text, "Threads ("));
  CHECK(!Has(text, "Threads (0)"));
#endif
#if defined(__linux__)
  CHECK(Has(text, "    state "));
  CHECK(Has(text, "native stacks are not captured on Linux"));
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

void TestHangWindowStates() {
  std::printf("hang monitor window states and report limit\n");
  using std::chrono::seconds;
  const std::chrono::steady_clock::time_point start{seconds(5000)};
  iron_man_2::HangMonitor minimized;
  const iron_man_2::HangSample hidden = iron_man_2::SampleFromWindowState({true, true}, 7);
  CHECK(hidden.iconic && hidden.foreground);
  CHECK(!minimized.Update(hidden, start).frames_stalled);
  CHECK(!minimized.Update(hidden, start + seconds(120)).frames_stalled);

  iron_man_2::HangMonitor unfocused;
  const iron_man_2::HangSample background = iron_man_2::SampleFromWindowState({false, false}, 7);
  CHECK(!background.foreground && !background.iconic);
  CHECK(!unfocused.Update(background, start).frames_stalled);
  CHECK(!unfocused.Update(background, start + seconds(120)).frames_stalled);
  const iron_man_2::HangSample visible = iron_man_2::SampleFromWindowState({true, false}, 7);
  CHECK(!unfocused.Update(visible, start + seconds(121)).frames_stalled);
  CHECK(!unfocused.Update(visible, start + seconds(129)).frames_stalled);
  CHECK(unfocused.Update(visible, start + seconds(130)).frames_stalled);

  iron_man_2::HangMonitor limited;
  int reports = 0;
  seconds now{0};
  for (int round = 0; round < 8; ++round) {
    iron_man_2::HangSample moving = iron_man_2::SampleFromWindowState({true, false}, uint64_t(100 + round));
    limited.Update(moving, start + now);
    now += seconds(1);
    for (int tick = 0; tick < 30; ++tick, now += seconds(1)) {
      reports += limited.Update(moving, start + now).frames_stalled ? 1 : 0;
    }
  }
  CHECK(reports == iron_man_2::HangMonitor::kMaxReports);

  iron_man_2::HangMonitor not_started;
  const iron_man_2::HangSample no_frames = iron_man_2::SampleFromWindowState({true, false}, 0);
  CHECK(!not_started.Update(no_frames, start).frames_stalled);
  CHECK(!not_started.Update(no_frames, start + seconds(600)).frames_stalled);
}

void TestHangTaskDirectory() {
  std::printf("hang report reads a task folder safely\n");
  const std::filesystem::path tasks = g_sandbox.NewDir("hang-tasks") / "task";
  const auto thread = [&](uint32_t id, const std::string& comm, const std::string& stat, const std::string& wchan) {
    const std::filesystem::path dir = tasks / std::to_string(id);
    CHECK(g_sandbox.Write(dir / "comm", comm));
    if (!stat.empty()) {
      CHECK(g_sandbox.Write(dir / "stat", stat));
    }
    if (!wchan.empty()) {
      CHECK(g_sandbox.Write(dir / "wchan", wchan));
    }
  };
  thread(4001, "main\n", "4001 (main) S 1 2 3\n", "futex_wait_queue");
  thread(4002, "odd) R name\n", "4002 (odd) R name) D 1 2 3\n", "0");
  thread(4003, "exited\n", "", "");
  thread(4004, "gpu\n", "4004 (gpu) R 1\n", std::string(500, 'w'));
  thread(4005, "ctl\x01\x02\n", "4005 (ctl) T\n", "");
  CHECK(g_sandbox.Write(tasks / "notes" / "comm", "ignored"));
  CHECK(g_sandbox.Write(tasks / "12x" / "comm", "ignored"));

  const auto listed = iron_man_2::DescribeTaskDirectory(tasks, 4001);
  CHECK(listed.size() == 4);
  if (listed.size() == 4) {
    CHECK(listed[0].id == 4002 && listed[1].id == 4003 && listed[2].id == 4004 && listed[3].id == 4005);
    CHECK(listed[0].frames.at(0) == "state D");
    CHECK(listed[1].frames.at(0) == "state ?");
    CHECK(listed[1].name == "exited");
    CHECK(listed[2].frames.at(0) == "state R, waiting in " + std::string(iron_man_2::kMaxHangWaitText, 'w'));
    CHECK(listed[3].name == "ctl??");
  }
  const auto with_main = iron_man_2::DescribeTaskDirectory(tasks, 0);
  CHECK(with_main.size() == 5 && with_main.front().frames.at(0) == "state S, waiting in futex_wait_queue");

  const auto capped = iron_man_2::DescribeTaskDirectory(tasks, 4001, 2);
  CHECK(capped.size() == 3 && capped.back().truncated && capped.back().frames.at(0) == "2 more threads");
  CHECK(iron_man_2::DescribeTaskDirectory(tasks / "missing", 1).empty());

  const std::string block = iron_man_2::FormatHangReport([&] {
    iron_man_2::HangReport report;
    report.threads = capped;
    return report;
  }());
  CHECK(Has(block, "Threads (3)") && Has(block, "[truncated]"));
}

#if defined(__linux__)
void TestHangProcessThreads() {
  std::printf("hang report describes this process without touching signal handlers\n");
  const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
  struct sigaction before[5];
  for (int i = 0; i < 5; ++i) {
    CHECK(sigaction(signals[i], nullptr, &before[i]) == 0);
  }
  std::atomic<bool> stop{false};
  std::thread blocked([&] {
    while (!stop.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  });
  const auto self = static_cast<uint32_t>(syscall(SYS_gettid));
  bool found_other = false;
  for (int round = 0; round < 100; ++round) {
    std::thread brief([] {});
    const auto threads = iron_man_2::DescribeTaskDirectory("/proc/self/task", self);
    brief.join();
    for (const auto& thread : threads) {
      CHECK(thread.id != self);
      CHECK(thread.frames.size() == 1 && thread.frames[0].rfind("state ", 0) == 0);
      CHECK(thread.frames[0].size() <= 6 + 1 + 15 + iron_man_2::kMaxHangWaitText);
    }
    found_other = found_other || !threads.empty();
  }
  stop.store(true);
  blocked.join();
  CHECK(found_other);
  for (int i = 0; i < 5; ++i) {
    struct sigaction after;
    CHECK(sigaction(signals[i], nullptr, &after) == 0);
    CHECK(after.sa_handler == before[i].sa_handler && after.sa_flags == before[i].sa_flags);
  }
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc == 5) {
    return Child(argv[1], argv[2], std::string(argv[3]) == "1", std::string(argv[4]) == "1");
  }
  isolation::ClearSessionLogEnvironment();
  TestHangMonitor();
  TestHangWindowStates();
  TestHangTaskDirectory();
#if defined(__linux__)
  TestHangProcessThreads();
#endif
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
