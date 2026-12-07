#include "hang_watchdog.h"

#include <atomic>

#if defined(_WIN32)
#include <format>
#include <thread>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// clang-format off
#include <dbghelp.h>
#include <tlhelp32.h>
// clang-format on

#include <rex/logging/log_category.h>

#include "active_log.h"
#include "crash_dump.h"
#include "hang_report.h"
#include "lifecycle.h"
#include "session_log.h"
#endif

namespace iron_man_2 {
namespace {

std::atomic<uint64_t> g_guest_frames{0};

#if defined(_WIN32)
constexpr DWORD kWindowTimeoutMs = 5000;
constexpr auto kPoll = std::chrono::seconds(1);
constexpr size_t kMaxFrames = 48;

struct ThreadStack {
  DWORD id = 0;
  std::wstring name;
  size_t count = 0;
  DWORD64 frames[kMaxFrames] = {};
};

std::string Narrow(const wchar_t* text, size_t length) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, int(length), nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string out(size_t(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, int(length), out.data(), size, nullptr, nullptr);
  return out;
}

bool Readable(DWORD64 address) {
  MEMORY_BASIC_INFORMATION info;
  if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info)) {
    return false;
  }
  constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                              PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  return info.State == MEM_COMMIT && (info.Protect & kReadable) && !(info.Protect & PAGE_GUARD) &&
         address + 64 <= reinterpret_cast<DWORD64>(info.BaseAddress) + info.RegionSize;
}

// Allocation-free: the suspended thread may hold the heap lock.
size_t Unwind(CONTEXT context, DWORD64* frames) {
  size_t count = 0;
  while (count < kMaxFrames && context.Rip != 0) {
    frames[count++] = context.Rip;
    if (!Readable(context.Rsp)) {
      break;
    }
    const DWORD64 rsp = context.Rsp;
    DWORD64 image_base = 0;
    if (PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image_base, nullptr)) {
      void* handler_data = nullptr;
      DWORD64 frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context.Rip, entry, &context, &handler_data, &frame, nullptr);
    } else {
      context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
      context.Rsp += 8;
    }
    if (context.Rsp <= rsp) {
      break;
    }
  }
  return count;
}

std::vector<ThreadStack> CaptureThreads() {
  std::vector<ThreadStack> stacks;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return stacks;
  }
  const DWORD process = GetCurrentProcessId();
  const DWORD self = GetCurrentThreadId();
  std::vector<DWORD> ids;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
    if (entry.th32OwnerProcessID == process && entry.th32ThreadID != self) {
      ids.push_back(entry.th32ThreadID);
    }
  }
  CloseHandle(snapshot);
  stacks.reserve(ids.size());
  for (const DWORD id : ids) {
    HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!thread) {
      continue;
    }
    ThreadStack& stack = stacks.emplace_back();
    stack.id = id;
    PWSTR description = nullptr;
    if (SUCCEEDED(GetThreadDescription(thread, &description)) && description) {
      stack.name = description;
      LocalFree(description);
    }
    if (SuspendThread(thread) != DWORD(-1)) {
      CONTEXT context{};
      context.ContextFlags = CONTEXT_FULL;
      if (GetThreadContext(thread, &context)) {
        stack.count = Unwind(context, stack.frames);
      }
      ResumeThread(thread);
    }
    CloseHandle(thread);
  }
  return stacks;
}

std::string Describe(HANDLE process, DWORD64 address) {
  alignas(SYMBOL_INFOW) uint8_t buffer[sizeof(SYMBOL_INFOW) + 256 * sizeof(wchar_t)] = {};
  auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer);
  symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
  symbol->MaxNameLen = 255;
  std::string text = std::format("{:016X}", address);
  IMAGEHLP_MODULEW64 module{};
  module.SizeOfStruct = sizeof(module);
  if (SymGetModuleInfoW64(process, address, &module)) {
    text += " " + Narrow(module.ModuleName, wcslen(module.ModuleName));
  }
  DWORD64 displacement = 0;
  if (SymFromAddrW(process, address, &displacement, symbol)) {
    text += "!" + Narrow(symbol->Name, symbol->NameLen) + std::format("+0x{:X}", displacement);
  }
  return text;
}

std::atomic<bool> g_reporting{false};

void Watch(HWND window, std::filesystem::path log_file, std::string fingerprint) {
  HangMonitor monitor;
  while (!monitor.Exhausted()) {
    std::this_thread::sleep_for(kPoll);
    if (!IsWindow(window)) {
      return;
    }
    DWORD_PTR result = 0;
    HangSample sample;
    sample.window_answers =
        SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, kWindowTimeoutMs, &result) != 0;
    sample.foreground = GetForegroundWindow() == window;
    sample.iconic = IsIconic(window) != FALSE;
    sample.guest_frames = GuestFrameCount();
    const HangVerdict verdict = monitor.Update(sample, std::chrono::steady_clock::now());
    const std::string state = std::format("window_answers={} foreground={} iconic={}", sample.window_answers,
                                          sample.foreground, sample.iconic);
    if (verdict.window_hung) {
      WriteHangReport(log_file, "the window stopped answering messages for 5 s", {state}, fingerprint);
    }
    if (verdict.frames_stalled) {
      WriteHangReport(log_file, "the title produced no frame for 10 s", {state}, fingerprint);
    }
  }
}
#endif

}  // namespace

HangVerdict HangMonitor::Update(const HangSample& sample, std::chrono::steady_clock::time_point now) {
  HangVerdict verdict;
  if (!sample.window_answers && !window_hung_ && window_reports_ < kMaxReports) {
    verdict.window_hung = true;
    ++window_reports_;
  }
  window_hung_ = !sample.window_answers;
  // A minimized or background window may legitimately stop the title.
  if (sample.guest_frames != last_frames_ || sample.iconic || !sample.foreground) {
    last_frames_ = sample.guest_frames;
    frames_changed_ = now;
    frames_stalled_ = false;
  } else if (sample.guest_frames > 0 && !frames_stalled_ && stall_reports_ < kMaxReports &&
             now - frames_changed_ >= kFrameStall) {
    frames_stalled_ = true;
    verdict.frames_stalled = true;
    ++stall_reports_;
  }
  return verdict;
}

void NoteGuestFrame() {
  g_guest_frames.fetch_add(1, std::memory_order_relaxed);
}

uint64_t GuestFrameCount() {
  return g_guest_frames.load(std::memory_order_relaxed);
}

bool WriteHangReport(const std::filesystem::path& log_file, const char* reason, std::vector<std::string> state,
                     const std::string& runtime_fingerprint) {
#if defined(_WIN32)
  if (log_file.empty() || g_reporting.exchange(true)) {
    return false;
  }
  const std::vector<ThreadStack> stacks = CaptureThreads();
  const bool locked = TryAcquireDbgHelpLock(2000);
  const HANDLE process = GetCurrentProcess();
  static bool symbols = false;
  if (locked && !symbols) {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    symbols = SymInitializeW(process, nullptr, TRUE) != FALSE;
  } else if (locked) {
    SymRefreshModuleList(process);
  }

  HangReport report;
  report.timestamp = std::format("{:%Y-%m-%d %H:%M:%S}",
                                 std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  report.reason = reason;
  report.guest_frames = GuestFrameCount();
  report.uptime_ms = GetTickCount64();
  report.session_id = CurrentSessionId();
  report.runtime_fingerprint = runtime_fingerprint;
  report.startup_phase = StartupPhaseName(GlobalLifecycle().startup_phase());
  if (const char* transition = GlobalLifecycle().last_transition()) {
    report.last_transition = transition;
  }
  report.state = std::move(state);
  for (const ThreadStack& stack : stacks) {
    HangThreadReport& thread = report.threads.emplace_back();
    thread.id = stack.id;
    thread.name = Narrow(stack.name.c_str(), stack.name.size());
    thread.truncated = stack.count >= kMaxFrames;
    for (size_t i = 0; i < stack.count; ++i) {
      thread.frames.push_back(locked && symbols ? Describe(process, stack.frames[i])
                                                : std::format("{:016X}", stack.frames[i]));
    }
  }
  if (locked) {
    ReleaseDbgHelpLock();
  }
  report.outcome = "no recovery attempted; the process was left running";
  const bool written = AppendToLogFile(log_file, FormatHangReport(report));
  g_reporting.store(false);
  // The logger can be what is blocked; the report is already on disk.
  REXLOG_ERROR("[HANG] {}: report {}", reason, written ? "appended to the session log" : "NOT written");
  return written;
#else
  (void)log_file;
  (void)reason;
  (void)state;
  (void)runtime_fingerprint;
  return false;
#endif
}

void StartHangWatchdog(void* native_window, std::string runtime_fingerprint) {
#if defined(_WIN32)
  if (!native_window) {
    return;
  }
  std::thread(Watch, static_cast<HWND>(native_window), ActiveLogFile(), std::move(runtime_fingerprint)).detach();
#else
  (void)native_window;
  (void)runtime_fingerprint;
#endif
}

}  // namespace iron_man_2
