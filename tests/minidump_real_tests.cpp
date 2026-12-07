// The production minidump path, end to end: isolated headless child processes fault, and the parent
// inspects the log and dump they leave behind.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// clang-format off
#include <dbghelp.h>
// clang-format on

#include "settings_fixture.h"
#include <rex/logging/log_category.h>
#include <rex/logging/logger.h>

#include "log_filter.h"

#include "crash_dump.h"
#include "crash_report.h"
#include "session_lifecycle.h"
#include "session_log.h"
#include "test_isolation.h"
#include "test_process.h"

namespace {

namespace isolation = iron_man_2::test_isolation;
namespace process = iron_man_2::test_process;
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

constexpr ULONG_PTR kFaultAddress = 0x1234;

isolation::TestSandbox g_sandbox;

void RaiseAccessViolation() {
  REXLOG_WARN("Faulting worker: {}", GetCurrentThreadId());
  REX_LOGGER().Flush();
  const ULONG_PTR parameters[2] = {1, kFaultAddress};
  RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 2, parameters);
}

int Child(const std::string& mode, const std::filesystem::path& dir) {
  process::SilenceFaultDialogs();
  if (!isolation::ValidateIsolatedTestRoot(dir, isolation::RepoRoot())) {
    return 90;
  }
  const std::string log = isolation::Utf8(dir / "iron_man_2_001.log");
  iron_man_2::AttachSessionLog(std::filesystem::path(log));
  iron_man_2::InstallCrashReporting(log.c_str());
  iron_man_2::BeginSession();
  iron_man_2::EnterStartupPhase(StartupPhase::kRunning);
  if (mode == "worker-fault") {
    std::thread(RaiseAccessViolation).join();
    return 92;
  }
  if (mode == "two-faults") {
    std::atomic<bool> go{false};
    const auto fault = [&] {
      while (!go) {
      }
      RaiseAccessViolation();
    };
    std::thread first(fault);
    std::thread second(fault);
    go = true;
    first.join();
    second.join();
    return 92;
  }
  if (mode == "abort") {
    std::abort();
  }
  if (mode == "startup-failure") {
    iron_man_2::ReportStartupFailure(StartupPhase::kRuntimeSetup, "Runtime setup failed");
  }
  iron_man_2::EndSession();
  return 0;
}

std::vector<std::filesystem::path> Dumps(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> dumps;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() == ".dmp") {
      dumps.push_back(entry.path());
    }
  }
  return dumps;
}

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

size_t CountOf(const std::string& text, const std::string& needle) {
  size_t count = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
    ++count;
  }
  return count;
}

class Minidump {
 public:
  explicit Minidump(const std::filesystem::path& file) : bytes_(isolation::ReadText(file)) {}

  const MINIDUMP_DIRECTORY* Stream(ULONG type) const {
    const auto* header = At<MINIDUMP_HEADER>(0);
    if (!header || header->Signature != MINIDUMP_SIGNATURE) {
      return nullptr;
    }
    for (ULONG32 i = 0; i < header->NumberOfStreams; ++i) {
      const auto* entry = At<MINIDUMP_DIRECTORY>(header->StreamDirectoryRva + i * sizeof(MINIDUMP_DIRECTORY));
      if (entry && entry->StreamType == type) {
        return entry;
      }
    }
    return nullptr;
  }

  const MINIDUMP_EXCEPTION_STREAM* Exception() const {
    const auto* entry = Stream(ExceptionStream);
    return entry ? At<MINIDUMP_EXCEPTION_STREAM>(entry->Location.Rva) : nullptr;
  }

  std::string Comment() const {
    const auto* entry = Stream(CommentStreamA);
    if (!entry || size_t(entry->Location.Rva) + entry->Location.DataSize > bytes_.size()) {
      return {};
    }
    return bytes_.substr(entry->Location.Rva, entry->Location.DataSize);
  }

 private:
  template <typename T>
  const T* At(size_t offset) const {
    return offset + sizeof(T) <= bytes_.size() ? reinterpret_cast<const T*>(bytes_.data() + offset) : nullptr;
  }

  std::string bytes_;
};

struct Scenario {
  std::filesystem::path dir;
  process::ChildResult result;
  std::string log;
};

void RunIn(Scenario& scenario, const char* mode) {
  scenario.result = process::RunSelf({mode, scenario.dir});
  scenario.log = isolation::ReadText(scenario.dir / "iron_man_2_001.log");
}

Scenario Run(const char* mode) {
  Scenario scenario;
  scenario.dir = g_sandbox.NewDir("im2_dump_real");
  RunIn(scenario, mode);
  return scenario;
}

void TestWorkerThreadFault() {
  std::printf("a worker thread fault leaves a log and a matching dump\n");
  const Scenario run = Run("worker-fault");
  CHECK(run.result.finished && run.result.exit_code == EXCEPTION_ACCESS_VIOLATION);
  const size_t report = run.log.find("CRASH REPORT");
  CHECK(report != std::string::npos);
  if (report == std::string::npos) {
    return;
  }
  const std::string session = LineValue(run.log, "Session ID: ");
  const std::string thread = LineValue(run.log, "Faulting worker: ");
  CHECK(!session.empty() && LineValue(run.log, "Session ID: ", report) == session);
  CHECK(!thread.empty() && LineValue(run.log, "Thread ID: ", report) == thread);
  CHECK(LineValue(run.log, "Lifecycle phase: ", report) == "Running");
  CHECK(Has(run.log, "Minidump: iron_man_2_001.dmp (next to session log)"));

  const auto file = run.dir / "iron_man_2_001.dmp";
  CHECK(Dumps(run.dir).size() == 1);
  CHECK(iron_man_2::ValidateMinidumpHeader(file));
  const Minidump dump(file);
  const auto* exception = dump.Exception();
  CHECK(exception != nullptr);
  if (exception) {
    const MINIDUMP_EXCEPTION& record = exception->ExceptionRecord;
    CHECK(std::to_string(exception->ThreadId) == thread);
    CHECK(record.ExceptionCode == static_cast<ULONG32>(EXCEPTION_ACCESS_VIOLATION));
    CHECK(record.NumberParameters == 2);
    CHECK(record.ExceptionInformation[0] == 1);
    CHECK(record.ExceptionInformation[1] == kFaultAddress);
    char address[32];
    std::snprintf(address, sizeof(address), "0x%016llX",
                  static_cast<unsigned long long>(record.ExceptionAddress));
    CHECK(LineValue(run.log, "Exception address: ", report) == address);
    CHECK(exception->ThreadContext.DataSize >= sizeof(CONTEXT));
  }
  const std::string comment = dump.Comment();
  CHECK(Has(comment, "session=" + session));
  CHECK(Has(comment, "thread=" + thread));
  CHECK(Has(comment, "exception=0xC0000005"));
  CHECK(Has(comment, "log=iron_man_2_001.log"));
}

void TestExistingDumpIsNeverOverwritten() {
  std::printf("an existing dump is left untouched\n");
  Scenario run;
  run.dir = g_sandbox.NewDir("im2_dump_existing");
  CHECK(g_sandbox.Write(run.dir / "iron_man_2_001.dmp", "earlier dump"));
  RunIn(run, "worker-fault");
  CHECK(run.result.finished);
  CHECK(isolation::ReadText(run.dir / "iron_man_2_001.dmp") == "earlier dump");
  CHECK(iron_man_2::ValidateMinidumpHeader(run.dir / "iron_man_2_001_2.dmp"));
  CHECK(Has(run.log, "Minidump: iron_man_2_001_2.dmp (next to session log)"));
}

void TestUnwritableDumpKeepsLog() {
  std::printf("a dump that cannot be created keeps the crash report\n");
  Scenario run;
  run.dir = g_sandbox.NewDir("im2_dump_full");
  std::vector<std::filesystem::path> taken{run.dir / "iron_man_2_001.dmp"};
  for (int i = 2; i <= 16; ++i) {
    taken.push_back(run.dir / ("iron_man_2_001_" + std::to_string(i) + ".dmp"));
  }
  for (const auto& file : taken) {
    CHECK(g_sandbox.Write(file, "taken"));
  }
  RunIn(run, "worker-fault");
  CHECK(run.result.finished && run.result.exit_code == EXCEPTION_ACCESS_VIOLATION);
  CHECK(Has(run.log, "CRASH REPORT"));
  CHECK(Has(run.log, "Minidump: not written (could not create dump file)"));
  CHECK(Dumps(run.dir).size() == taken.size());
  for (const auto& file : taken) {
    CHECK(isolation::ReadText(file) == "taken");
  }
}

void TestConcurrentFaults() {
  std::printf("concurrent faults produce one complete report and one dump\n");
  const Scenario run = Run("two-faults");
  CHECK(run.result.finished && run.result.exit_code == EXCEPTION_ACCESS_VIOLATION);
  CHECK(CountOf(run.log, "CRASH REPORT") == 1);
  CHECK(CountOf(run.log, "Minidump: ") == 1);
  CHECK(Dumps(run.dir).size() == 1);
  CHECK(iron_man_2::ValidateMinidumpHeader(run.dir / "iron_man_2_001.dmp"));
}

void TestNoDumpWithoutException() {
  std::printf("clean exits, aborts and startup failures write no dump\n");
  const Scenario clean = Run("clean");
  CHECK(clean.result.finished && clean.result.exit_code == 0);
  CHECK(Dumps(clean.dir).empty());
  CHECK(!Has(clean.log, "CRASH REPORT"));

  const Scenario aborted = Run("abort");
  CHECK(aborted.result.finished && aborted.result.exit_code == process::AbortExitCode());
  CHECK(Has(aborted.log, "CRASH REPORT"));
  CHECK(Dumps(aborted.dir).empty());

  const Scenario failed = Run("startup-failure");
  CHECK(failed.result.finished && failed.result.exit_code == 0);
  CHECK(Has(failed.log, "STARTUP FAILURE (RuntimeSetup)"));
  CHECK(Dumps(failed.dir).empty());
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3) {
    return Child(argv[1], argv[2]);
  }
  isolation::ClearSessionLogEnvironment();
  TestWorkerThreadFault();
  TestExistingDumpIsNeverOverwritten();
  TestUnwritableDumpKeepsLog();
  TestConcurrentFaults();
  TestNoDumpWithoutException();

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}

#else

int main() {
  std::printf("minidumps are Windows only\n");
  return 77;
}

#endif
