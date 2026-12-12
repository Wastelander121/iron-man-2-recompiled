#include "hang_watchdog.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>

#if defined(_WIN32) || defined(__linux__)
#include <format>
#include <thread>
#include <utility>

#include <rex/logging/log_category.h>

#include "active_log.h"
#include "hang_report.h"
#include "lifecycle.h"
#include "session_log.h"
#endif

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
#include <tlhelp32.h>
// clang-format on

#include "crash_dump.h"
#elif defined(__linux__)
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

namespace iron_man_2 {
namespace {

std::atomic<uint64_t> g_guest_frames{0};

#if defined(_WIN32) || defined(__linux__)
std::atomic<bool> g_reporting{false};

HangReport NewHangReport(const char* reason, std::vector<std::string> state, const std::string& fingerprint,
                         uint64_t uptime_ms) {
  HangReport report;
  report.timestamp = std::format("{:%Y-%m-%d %H:%M:%S}",
                                 std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  report.reason = reason;
  report.guest_frames = GuestFrameCount();
  report.uptime_ms = uptime_ms;
  report.session_id = CurrentSessionId();
  report.runtime_fingerprint = fingerprint;
  report.startup_phase = StartupPhaseName(GlobalLifecycle().startup_phase());
  if (const char* transition = GlobalLifecycle().last_transition()) {
    report.last_transition = transition;
  }
  report.state = std::move(state);
  return report;
}

bool AppendHangReport(const std::filesystem::path& log_file, const char* reason, const HangReport& report) {
  const bool written = AppendToLogFile(log_file, FormatHangReport(report));
  g_reporting.store(false);
  // The logger can be what is blocked; the report is already on disk.
  REXLOG_ERROR("[HANG] {}: report {}", reason, written ? "appended to the session log" : "NOT written");
  return written;
}
#endif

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
#elif defined(__linux__)
constexpr auto kPoll = std::chrono::seconds(1);

uint64_t SystemUptimeMs() {
  timespec now{};
  clock_gettime(CLOCK_BOOTTIME, &now);
  return uint64_t(now.tv_sec) * 1000 + uint64_t(now.tv_nsec) / 1000000;
}

// The window's message loop cannot be probed from here, so only the guest frames are watched.
void Watch(HangWindowStateFn window_state, std::filesystem::path log_file, std::string fingerprint) {
  HangMonitor monitor;
  while (!monitor.Exhausted()) {
    std::this_thread::sleep_for(kPoll);
    const HangSample sample = SampleFromWindowState(window_state(), GuestFrameCount());
    const HangVerdict verdict = monitor.Update(sample, std::chrono::steady_clock::now());
    if (verdict.frames_stalled) {
      const std::string state = std::format("focused={} minimized={}", sample.foreground, sample.iconic);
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

namespace {

std::string ReadFirstLine(const std::filesystem::path& path, size_t max_bytes) {
  std::ifstream in(path, std::ios::binary);
  std::string text(max_bytes, '\0');
  in.read(text.data(), std::streamsize(max_bytes));
  text.resize(size_t(in.gcount()));
  text.resize(std::min(text.find('\n'), text.size()));
  for (char& c : text) {
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
      c = '?';
    }
  }
  return text;
}

}  // namespace

// Threads are described from /proc rather than interrupted: the runtime owns the fault signals, and a signal sent into a
// guest thread could land while it holds a lock the report needs.
std::vector<HangThreadReport> DescribeTaskDirectory(const std::filesystem::path& tasks, uint32_t self_id,
                                                    size_t max_threads) {
  std::vector<uint32_t> ids;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(tasks, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    char* last = nullptr;
    const unsigned long id = std::strtoul(name.c_str(), &last, 10);
    if (last != name.c_str() && *last == '\0' && id <= UINT32_MAX && id != self_id) {
      ids.push_back(uint32_t(id));
    }
  }
  std::sort(ids.begin(), ids.end());
  const size_t omitted = ids.size() > max_threads ? ids.size() - max_threads : 0;
  ids.resize(ids.size() - omitted);

  std::vector<HangThreadReport> threads;
  for (const uint32_t id : ids) {
    const std::filesystem::path dir = tasks / std::to_string(id);
    HangThreadReport& thread = threads.emplace_back();
    thread.id = id;
    thread.name = ReadFirstLine(dir / "comm", 64);
    // The state follows the last ')' because the thread name inside the parentheses may contain any character.
    const std::string stat = ReadFirstLine(dir / "stat", 512);
    const size_t close = stat.rfind(')');
    const std::string state = close != std::string::npos && close + 2 < stat.size() ? stat.substr(close + 2, 1) : "?";
    const std::string wait = ReadFirstLine(dir / "wchan", kMaxHangWaitText);
    thread.frames.push_back("state " + state + (wait.empty() || wait == "0" ? "" : ", waiting in " + wait));
  }
  if (omitted > 0) {
    HangThreadReport& more = threads.emplace_back();
    more.name = "not listed";
    more.truncated = true;
    more.frames.push_back(std::to_string(omitted) + " more threads");
  }
  return threads;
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

  HangReport report = NewHangReport(reason, std::move(state), runtime_fingerprint, GetTickCount64());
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
  return AppendHangReport(log_file, reason, report);
#elif defined(__linux__)
  if (log_file.empty() || g_reporting.exchange(true)) {
    return false;
  }
  HangReport report = NewHangReport(reason, std::move(state), runtime_fingerprint, SystemUptimeMs());
  report.threads = DescribeTaskDirectory("/proc/self/task", static_cast<uint32_t>(syscall(SYS_gettid)));
  report.outcome = "no recovery attempted; the process was left running; native stacks are not captured on Linux";
  return AppendHangReport(log_file, reason, report);
#else
  (void)log_file;
  (void)reason;
  (void)state;
  (void)runtime_fingerprint;
  return false;
#endif
}

void StartHangWatchdog(void* native_window, std::string runtime_fingerprint, HangWindowStateFn window_state) {
#if defined(_WIN32)
  (void)window_state;
  if (!native_window) {
    return;
  }
  std::thread(Watch, static_cast<HWND>(native_window), ActiveLogFile(), std::move(runtime_fingerprint)).detach();
#elif defined(__linux__)
  (void)native_window;
  if (!window_state) {
    return;
  }
  std::thread(Watch, window_state, ActiveLogFile(), std::move(runtime_fingerprint)).detach();
#else
  (void)native_window;
  (void)runtime_fingerprint;
  (void)window_state;
#endif
}

}  // namespace iron_man_2
