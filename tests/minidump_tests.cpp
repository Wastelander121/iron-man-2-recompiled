// Minidump support tests: dump naming, header validation and, on Windows, the production dump thread
// driven by an injected writer for fault cases.

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "crash_dump.h"
#include "test_isolation.h"

namespace {

namespace isolation = iron_man_2::test_isolation;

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

void TestCrashDumpPath() {
  std::printf("crash dump path generation\n");
  char out[1024];
  CHECK(iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 1, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs/iron_man_2_001.dmp") == 0);
  CHECK(iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 2, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs/iron_man_2_001_2.dmp") == 0);
  CHECK(iron_man_2::CrashDumpPath("logs\\iron_man_2_001.log", 10, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs\\iron_man_2_001_10.dmp") == 0);
  CHECK(iron_man_2::CrashDumpPath("logs/iron_man_2_001.backup.log", 1, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs/iron_man_2_001.backup.dmp") == 0);
  CHECK(iron_man_2::CrashDumpPath("iron_man_2_001.log", 1, out, sizeof(out)));
  CHECK(std::strcmp(out, "iron_man_2_001.dmp") == 0);
  CHECK(!iron_man_2::CrashDumpPath("", 1, out, sizeof(out)));
  CHECK(!iron_man_2::CrashDumpPath("no_extension", 1, out, sizeof(out)));
  CHECK(!iron_man_2::CrashDumpPath("logs.d/no_extension", 1, out, sizeof(out)));
  CHECK(!iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 0, out, sizeof(out)));
  CHECK(!iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 1, out, 10));
}

void TestValidateMinidumpHeader() {
  std::printf("minidump header validation\n");
  const auto dir = g_sandbox.NewDir("im2_minidump_header");
  CHECK(g_sandbox.Write(dir / "valid.dmp", "MDMP" + std::string(28, '\0')));
  CHECK(iron_man_2::ValidateMinidumpHeader(dir / "valid.dmp"));
  CHECK(g_sandbox.Write(dir / "magic.dmp", "WRNG" + std::string(28, '\0')));
  CHECK(!iron_man_2::ValidateMinidumpHeader(dir / "magic.dmp"));
  CHECK(g_sandbox.Write(dir / "small.dmp", "MDMP"));
  CHECK(!iron_man_2::ValidateMinidumpHeader(dir / "small.dmp"));
  CHECK(!iron_man_2::ValidateMinidumpHeader(dir / "missing.dmp"));
}

void TestDbgHelpLock() {
  std::printf("dbghelp lock serialization\n");
  iron_man_2::AcquireDbgHelpLock();
  CHECK(!iron_man_2::TryAcquireDbgHelpLock(10));
  iron_man_2::ReleaseDbgHelpLock();
  CHECK(iron_man_2::TryAcquireDbgHelpLock(10));
  iron_man_2::ReleaseDbgHelpLock();
}

#if defined(_WIN32)

std::atomic<int> g_writer_calls{0};
std::atomic<int> g_writer_refusals{0};
std::atomic<bool> g_writer_done{false};
std::atomic<DWORD> g_writer_thread{0};
std::atomic<uint32_t> g_writer_faulting_thread{0};
std::atomic<void*> g_writer_context{nullptr};
std::atomic<uint32_t> g_writer_error{0};
std::atomic<DWORD> g_writer_delay_ms{0};

// Fault injection on the production dump thread. It writes only inside this test's directories.
bool InjectedWriter(const char* dump_path, uint32_t faulting_thread_id, void* exception_pointers,
                    uint32_t* out_error) {
  ++g_writer_calls;
  g_writer_thread = GetCurrentThreadId();
  g_writer_faulting_thread = faulting_thread_id;
  g_writer_context = exception_pointers;
  const std::filesystem::path file(dump_path);
  bool written = false;
  if (!g_sandbox.Owns(file)) {
    ++g_writer_refusals;
    *out_error = ERROR_ACCESS_DENIED;
  } else if (g_writer_error != 0) {
    *out_error = g_writer_error;
  } else {
    Sleep(g_writer_delay_ms);
    written = g_sandbox.Write(file, "MDMPTEST");
  }
  g_writer_done = true;
  return written;
}

void ArmWriter(uint32_t error = 0, DWORD delay_ms = 0) {
  iron_man_2::crash_dump_detail::ResetCrashDumpStateForTest();
  g_writer_calls = 0;
  g_writer_refusals = 0;
  g_writer_done = false;
  g_writer_thread = 0;
  g_writer_error = error;
  g_writer_delay_ms = delay_ms;
  iron_man_2::crash_dump_detail::SetMinidumpWriterForTest(InjectedWriter);
}

struct Request {
  bool written = false;
  std::string status;
};

Request Write(const std::filesystem::path& log, void* context, uint32_t timeout_ms = 5000) {
  char status[512] = {};
  Request request;
  request.written = iron_man_2::WriteCrashMinidump(isolation::Utf8(log).c_str(), "test-session", context, 1234, status,
                                                   sizeof(status), timeout_ms);
  request.status = status;
  return request;
}

bool Contains(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

void TestDumpThread() {
  std::printf("dump requests run on the dedicated thread\n");
  const auto dir = g_sandbox.NewDir("im2_minidump_thread");
  const auto log = dir / "iron_man_2_001.log";
  int context = 0;
  ArmWriter();
  const Request first = Write(log, &context);
  CHECK(first.written);
  CHECK(Contains(first.status, "iron_man_2_001.dmp (next to session log)"));
  CHECK(g_writer_calls == 1);
  CHECK(g_writer_thread != 0 && g_writer_thread != GetCurrentThreadId());
  CHECK(g_writer_faulting_thread == 1234);
  CHECK(g_writer_context == &context);

  const Request second = Write(log, &context);
  CHECK(!second.written);
  CHECK(Contains(second.status, "duplicate crash dump prevented"));
  CHECK(g_writer_calls == 1);
}

void TestWriterFailureKeepsLog() {
  std::printf("a failing writer reports its error and keeps the log\n");
  const auto dir = g_sandbox.NewDir("im2_minidump_failure");
  const auto log = dir / "iron_man_2_001.log";
  CHECK(g_sandbox.Write(log, "session log\n"));
  int context = 0;
  ArmWriter(0x80004005u);
  const Request request = Write(log, &context);
  CHECK(!request.written);
  CHECK(Contains(request.status, "failed (error 0x80004005)"));
  CHECK(isolation::ReadText(log) == "session log\n");
  CHECK(!std::filesystem::exists(dir / "iron_man_2_001.dmp"));
}

void TestDestinationOutsideSandboxIsRefused() {
  std::printf("the injected writer refuses destinations outside the test directories\n");
  const isolation::IsolatedTempDir outside("im2_minidump_outside");
  CHECK(outside.ok());
  int context = 0;
  ArmWriter();
  const Request request = Write(outside.path() / "iron_man_2_001.log", &context);
  CHECK(!request.written);
  CHECK(g_writer_refusals == 1);
  CHECK(std::filesystem::is_empty(outside.path()));

  ArmWriter();
  CHECK(!Write("iron_man_2_001.log", &context).written);
  CHECK(g_writer_refusals == 1);
}

void TestBoundedWait() {
  std::printf("the caller stops waiting at the time limit\n");
  const auto dir = g_sandbox.NewDir("im2_minidump_timeout");
  int context = 0;
  ArmWriter(0, 600);
  const ULONGLONG start = GetTickCount64();
  const Request request = Write(dir / "iron_man_2_001.log", &context, 50);
  CHECK(!request.written);
  CHECK(Contains(request.status, "timed out after 50 ms"));
  CHECK(GetTickCount64() - start < 500);
  for (int i = 0; i < 500 && !g_writer_done; ++i) {
    Sleep(10);
  }
  CHECK(g_writer_done);
}

void TestRejectedRequests() {
  std::printf("requests without context or thread are rejected\n");
  const auto dir = g_sandbox.NewDir("im2_minidump_rejected");
  const auto log = dir / "iron_man_2_001.log";
  ArmWriter();
  CHECK(Contains(Write(log, nullptr).status, "no native exception context"));
  iron_man_2::ShutdownCrashDumpSupport();
  CHECK(!iron_man_2::CrashDumpSupportInstalled());
  int context = 0;
  CHECK(Contains(Write(log, &context).status, "crash dump thread not initialized"));
  CHECK(g_writer_calls == 0);
}

void TestDumpSupport() {
  CHECK(iron_man_2::InstallCrashDumpSupport());
  CHECK(iron_man_2::CrashDumpSupportInstalled());
  TestDumpThread();
  TestWriterFailureKeepsLog();
  TestDestinationOutsideSandboxIsRefused();
  TestBoundedWait();
  TestRejectedRequests();
  iron_man_2::crash_dump_detail::ResetCrashDumpStateForTest();
}

#else

void TestDumpSupport() {
  std::printf("minidumps are not written on this platform\n");
  CHECK(!iron_man_2::InstallCrashDumpSupport());
  CHECK(!iron_man_2::CrashDumpSupportInstalled());
  const auto dir = g_sandbox.NewDir("im2_minidump_unsupported");
  int context = 0;
  char status[128] = {};
  CHECK(!iron_man_2::WriteCrashMinidump(isolation::Utf8(dir / "iron_man_2_001.log").c_str(), "test-session", &context, 1,
                                        status, sizeof(status), 100));
  CHECK(std::strstr(status, "not supported") != nullptr);
  CHECK(std::filesystem::is_empty(dir));
}

#endif

}  // namespace

int main() {
  TestCrashDumpPath();
  TestValidateMinidumpHeader();
  TestDbgHelpLock();
  TestDumpSupport();

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
