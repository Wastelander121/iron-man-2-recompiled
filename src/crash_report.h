#pragma once

#include <cstddef>
#include <cstdint>

namespace iron_man_2 {

// An unhandled exception on Windows, or a fatal signal on Linux, appends one CRASH REPORT block to the
// current run's log; Windows also writes a minidump beside it. Linux signals are reported under the
// matching Windows exception code, with the signal number beside it.

struct CrashLogTime {
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  int millis = 0;
};

struct CrashModuleRef {
  char name[64] = {};
  uint64_t base = 0;
  bool known = false;
};

constexpr size_t kCrashReportMaxParameters = 15;
constexpr size_t kCrashReportMaxFrames = 16;
constexpr size_t kCrashReportMaxGprs = 32;
constexpr size_t kCrashReportExtraBytes = 20480;

struct CrashGuestRef {
  uint32_t address = 0;
  char name[32] = {};
  bool known = false;
};

struct CrashPpcState {
  bool valid = false;
  uint32_t gpr[kCrashReportMaxGprs] = {};
  uint32_t lr = 0;
  uint32_t ctr = 0;
  uint32_t cr = 0;
  uint32_t xer = 0;
  uint32_t fpscr = 0;
  uint64_t f31 = 0;
  uint32_t last_indirect_target = 0;
  bool last_indirect_registered = false;
  CrashGuestRef target_previous;   // registered functions around an unregistered indirect target
  CrashGuestRef target_next;
};

struct CrashFrame {
  uint64_t address = 0;
  CrashModuleRef module;
};

struct CrashReport {
  CrashLogTime time;
  int signal_number = 0;
  uint32_t code = 0;
  uint32_t flags = 0;
  uint64_t address = 0;
  uint32_t parameter_count = 0;
  uint64_t parameters[kCrashReportMaxParameters] = {};
  CrashModuleRef faulting_module;
  uint32_t thread_id = 0;
  uint32_t process_id = 0;
  const char* product = nullptr;
  const char* architecture = nullptr;
  const char* game_version = nullptr;
  const char* build_config = nullptr;
  uint64_t uptime_ms = 0;
  CrashGuestRef guest_function;
  bool abort_requested = false;
  CrashPpcState ppc;
  char guest_extra[kCrashReportExtraBytes] = {};
  char session_id[96] = {};
  const char* lifecycle_phase = nullptr;
  bool has_context = false;
  uint64_t instruction_pointer = 0;
  uint64_t stack_pointer = 0;
  uint64_t frame_pointer = 0;
  uint32_t frame_count = 0;
  CrashFrame frames[kCrashReportMaxFrames];
  char runtime_gpu[96] = {};
  char runtime_display[96] = {};
  char runtime_timing[128] = {};
  char runtime_renderer[160] = {};
};

void SetCrashGameVersion(const char* version);

// Names the run in the crash report and the minidump comment.
void SetCrashSessionId(const char* session_id);

// Last runtime state shown in the crash report. Written once the startup diagnostics are logged.
void SetCrashRuntimeState(const char* gpu, const char* display, const char* timing, const char* renderer);

// Resolves a native instruction address to a recompiled guest function. Installed by the guest-function lookup.
using CrashGuestFunctionResolver = void (*)(uint64_t host_address, CrashGuestRef* out);
void SetCrashGuestFunctionResolver(CrashGuestFunctionResolver resolver);

// Optional guest PPC state captured from the crashing thread. Both providers must be safe to call
// from the crash handler and must not throw.
using CrashPpcStateProvider = void (*)(CrashPpcState* out);
using CrashGuestExtraProvider = void (*)(char* buffer, size_t size);
void SetCrashPpcStateProvider(CrashPpcStateProvider provider);
void SetCrashGuestExtraProvider(CrashGuestExtraProvider provider);

// Symbolic name of a common Windows exception code ("STATUS_HEAP_CORRUPTION" for 0xC0000374), or
// nullptr for codes outside the short table.
const char* ExceptionCodeName(uint32_t code);

// Writes the CRASH REPORT block. `buffer` is NUL-terminated when `size` is not zero; returns the
// number of characters written.
size_t FormatCrashReport(const CrashReport& report, char* buffer, size_t size);

// Caches `utf8_log_file` as the target of crash reports and installs the unhandled exception filter
// (Windows) or the fatal signal handlers (Linux) once. An empty path disables crash reporting.
void InstallCrashReporting(const char* utf8_log_file);

// True once the crash handlers are installed.
bool CrashReportingInstalled();

namespace crash_detail {

// Recursion and double-fault guard of the crash writer: the first caller enters, later callers
// fail and let the unhandled exception terminate the process.
bool EnterCrashWrite();
bool CrashWriteActive();
void ResetCrashWrite();

}  // namespace crash_detail

}  // namespace iron_man_2
