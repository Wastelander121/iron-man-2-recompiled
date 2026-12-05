#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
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
#else
#include <csignal>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace iron_man_2::test_process {

struct ChildResult {
  bool finished = false;
  uint32_t exit_code = 0;
};

// A child that faults must never show a dialog, report to the system or write a core file.
inline void SilenceFaultDialogs() {
#if defined(_WIN32)
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#else
  const rlimit none{0, 0};
  setrlimit(RLIMIT_CORE, &none);
#endif
}

inline uint32_t AbortExitCode() {
#if defined(_WIN32)
  return 3;
#else
  return 128 + SIGABRT;
#endif
}

inline uint32_t AccessViolationExitCode() {
#if defined(_WIN32)
  return 0xC0000005u;
#else
  return 128 + SIGSEGV;
#endif
}

inline unsigned long ProcessId() {
#if defined(_WIN32)
  return GetCurrentProcessId();
#else
  return static_cast<unsigned long>(getpid());
#endif
}

namespace detail {

#if defined(_WIN32)
inline bool Start(const std::vector<std::filesystem::path>& args, bool inherit_output, PROCESS_INFORMATION& process) {
  wchar_t self[32768];
  const DWORD length = GetModuleFileNameW(nullptr, self, 32768);
  if (length == 0 || length >= 32768) {
    return false;
  }
  std::wstring command = L"\"" + std::wstring(self, length) + L"\"";
  for (const auto& arg : args) {
    command += L" \"" + arg.native() + L"\"";
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  if (inherit_output) {
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  }
  return CreateProcessW(self, command.data(), nullptr, nullptr, inherit_output ? TRUE : FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process) != FALSE;
}
#else
inline pid_t Start(const std::vector<std::filesystem::path>& args) {
  std::vector<std::string> text{"/proc/self/exe"};
  for (const auto& arg : args) {
    text.push_back(arg.string());
  }
  std::vector<char*> argv;
  for (std::string& arg : text) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  const pid_t pid = fork();
  if (pid == 0) {
    execv("/proc/self/exe", argv.data());
    _exit(127);
  }
  return pid;
}
#endif

}  // namespace detail

// Runs this test executable again, without a window, and ends it if it outlives `timeout`.
inline ChildResult RunSelf(const std::vector<std::filesystem::path>& args,
                           std::chrono::milliseconds timeout = std::chrono::seconds(60)) {
  ChildResult result;
#if defined(_WIN32)
  PROCESS_INFORMATION process{};
  if (!detail::Start(args, true, process)) {
    return result;
  }
  if (WaitForSingleObject(process.hProcess, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0) {
    DWORD code = 0;
    result.finished = GetExitCodeProcess(process.hProcess, &code) != FALSE;
    result.exit_code = code;
  } else {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, 5000);
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
#else
  const pid_t pid = detail::Start(args);
  if (pid < 0) {
    return result;
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  int status = 0;
  while (waitpid(pid, &status, WNOHANG) == 0) {
    if (std::chrono::steady_clock::now() >= deadline) {
      kill(pid, SIGKILL);
      waitpid(pid, &status, 0);
      return result;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  result.finished = true;
  result.exit_code = WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
#endif
  return result;
}

// Starts this executable again and returns without waiting, as a relaunch does.
inline bool StartSelf(const std::vector<std::filesystem::path>& args) {
#if defined(_WIN32)
  PROCESS_INFORMATION process{};
  if (!detail::Start(args, false, process)) {
    return false;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
#else
  return detail::Start(args) > 0;
#endif
}

// A child started here and ended only here, through the handle its start returned.
class OwnedChild {
 public:
  explicit OwnedChild(const std::vector<std::filesystem::path>& args) {
#if defined(_WIN32)
    started_ = detail::Start(args, true, process_);
    pid_ = started_ ? process_.dwProcessId : 0;
#else
    const pid_t pid = detail::Start(args);
    started_ = pid > 0;
    pid_ = started_ ? static_cast<unsigned long>(pid) : 0;
#endif
  }
  OwnedChild(const OwnedChild&) = delete;
  OwnedChild& operator=(const OwnedChild&) = delete;
  ~OwnedChild() { Kill(); }

  unsigned long pid() const { return pid_; }

  bool Running() {
    if (!started_) {
      return false;
    }
#if defined(_WIN32)
    return WaitForSingleObject(process_.hProcess, 0) == WAIT_TIMEOUT;
#else
    int status = 0;
    if (waitpid(static_cast<pid_t>(pid_), &status, WNOHANG) == 0) {
      return true;
    }
    Forget();
    return false;
#endif
  }

  // Ends the child at once, with no chance to clean up. True when it was still running and is gone.
  bool Kill() {
    if (!Running()) {
      Forget();
      return false;
    }
#if defined(_WIN32)
    const bool ended = TerminateProcess(process_.hProcess, 1) != FALSE &&
                       WaitForSingleObject(process_.hProcess, 5000) == WAIT_OBJECT_0;
#else
    int status = 0;
    const pid_t pid = static_cast<pid_t>(pid_);
    const bool ended = kill(pid, SIGKILL) == 0 && waitpid(pid, &status, 0) == pid;
#endif
    Forget();
    return ended;
  }

 private:
  void Forget() {
    if (!started_) {
      return;
    }
    started_ = false;
#if defined(_WIN32)
    CloseHandle(process_.hThread);
    CloseHandle(process_.hProcess);
#endif
  }

  bool started_ = false;
  unsigned long pid_ = 0;
#if defined(_WIN32)
  PROCESS_INFORMATION process_{};
#endif
};

// For a process this one did not wait on: true once `pid` has ended.
inline bool WaitForProcessEnd(unsigned long pid, std::chrono::milliseconds timeout) {
#if defined(_WIN32)
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
  if (!process) {
    return true;
  }
  const bool ended = WaitForSingleObject(process, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
  CloseHandle(process);
  return ended;
#else
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (kill(static_cast<pid_t>(pid), 0) == 0) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return true;
#endif
}

}  // namespace iron_man_2::test_process
