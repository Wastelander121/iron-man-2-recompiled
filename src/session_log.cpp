#include "session_log.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <mutex>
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
#include <cerrno>
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <rex/logging/logger.h>
#include <rex/logging/log_category.h>

#include "active_log.h"
#include "lifecycle.h"
#include "log_filter.h"
#include "log_retention.h"

namespace iron_man_2 {
namespace {

#if defined(_WIN32)
constexpr wchar_t kSessionLogVariable[] = L"IM2_SESSION_LOG";
constexpr wchar_t kSessionParentVariable[] = L"IM2_SESSION_PARENT";
constexpr wchar_t kSessionIdVariable[] = L"IM2_SESSION_ID";
constexpr wchar_t kParentSessionIdVariable[] = L"IM2_PARENT_SESSION_ID";
#else
constexpr char kSessionLogVariable[] = "IM2_SESSION_LOG";
constexpr char kSessionParentVariable[] = "IM2_SESSION_PARENT";
constexpr char kSessionIdVariable[] = "IM2_SESSION_ID";
constexpr char kParentSessionIdVariable[] = "IM2_PARENT_SESSION_ID";
#endif

constexpr char kDiscardSuffix[] = ".discard";

std::atomic<bool> g_handed_off{false};
std::mutex g_session_id_mutex;
std::string g_session_id;
std::string g_parent_session_id;

bool HasPairedDump(const std::filesystem::path& log_file) {
  std::filesystem::path dmp = log_file;
  dmp.replace_extension(".dmp");
  std::error_code ec;
  return std::filesystem::exists(dmp, ec) && !ec;
}

bool MustKeepSessionLog(const std::filesystem::path& file) {
  return LogHasPreservedDiagnostics(file) || HasPairedDump(file);
}

void WaitForPreviousProcess(unsigned long pid) {
#if defined(_WIN32)
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
  if (process == nullptr) {
    return;
  }
  WaitForSingleObject(process, 30000);
  CloseHandle(process);
#else
  if (pid == 0) {
    return;
  }
  for (int attempt = 0; attempt < 3000; ++attempt) {
    if (kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH) {
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
#endif
}

bool IsSessionLogName(std::string_view name) {
  constexpr std::string_view kPrefix = "iron_man_2_";
  constexpr std::string_view kSuffix = ".log";
  if (!name.starts_with(kPrefix) || !name.ends_with(kSuffix)) {
    return false;
  }
  const std::string_view number = name.substr(kPrefix.size(), name.size() - kPrefix.size() - kSuffix.size());
  if (number.empty() || number.size() > 9) {
    return false;
  }
  for (const char c : number) {
    if (c < '0' || c > '9') {
      return false;
    }
  }
  return true;
}

bool IsAllowedSessionLog(const std::filesystem::path& file,
                         const std::vector<std::filesystem::path>& allowed_folders) {
  if (!IsSessionLogName(file.filename().string())) {
    return false;
  }
  std::error_code ec;
  const std::filesystem::path parent = std::filesystem::weakly_canonical(file.parent_path(), ec);
  if (ec) {
    return false;
  }
  for (const std::filesystem::path& folder : allowed_folders) {
    std::error_code folder_ec;
    const std::filesystem::path allowed = std::filesystem::weakly_canonical(folder, folder_ec);
    if (!folder_ec && parent == allowed) {
      return true;
    }
  }
  return false;
}

void ClearInheritedSession() {
#if defined(_WIN32)
  SetEnvironmentVariableW(kSessionLogVariable, nullptr);
  SetEnvironmentVariableW(kSessionParentVariable, nullptr);
  SetEnvironmentVariableW(kSessionIdVariable, nullptr);
#else
  unsetenv(kSessionLogVariable);
  unsetenv(kSessionParentVariable);
  unsetenv(kSessionIdVariable);
#endif
}

#if defined(_WIN32)
std::string GetEnvUtf8(const wchar_t* name) {
  wchar_t buf[256]{};
  const DWORD len = GetEnvironmentVariableW(name, buf, 256);
  if (len == 0 || len >= 256) {
    return {};
  }
  const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, buf, int(len), nullptr, 0, nullptr, nullptr);
  if (utf8_len <= 0) {
    return {};
  }
  std::string out(static_cast<size_t>(utf8_len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, buf, int(len), out.data(), utf8_len, nullptr, nullptr);
  return out;
}

void SetEnvUtf8(const wchar_t* name, const std::string& value) {
  if (value.empty()) {
    SetEnvironmentVariableW(name, nullptr);
    return;
  }
  const int wlen = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), int(value.size()), nullptr, 0);
  if (wlen <= 0) {
    return;
  }
  std::wstring wide(static_cast<size_t>(wlen), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.c_str(), int(value.size()), wide.data(), wlen);
  SetEnvironmentVariableW(name, wide.c_str());
}
#endif

std::filesystem::path DiscardableSessionLog() {
  if (!DiscardNormalLogs()) {
    return {};
  }
  const std::filesystem::path file = ActiveLogFile();
  if (file.empty()) {
    return {};
  }
  REX_LOGGER().Flush();
  std::error_code ec;
  if (!std::filesystem::exists(file, ec) || ec ||
      ShouldPreserveSessionLog(GlobalLifecycle().exit_classification(), DetailedLoggingEnabled(),
                               MustKeepSessionLog(file), g_handed_off.load(std::memory_order_acquire))) {
    return {};
  }
  return file;
}

void DeleteSessionLog(const std::filesystem::path& file) {
  std::error_code ec;
  std::filesystem::remove(file, ec);
  if (ec) {
    std::filesystem::path marker = file;
    marker += kDiscardSuffix;
    std::ofstream(marker, std::ios::binary | std::ios::trunc);
  }
}

}  // namespace

void SetCurrentSessionId(std::string session_id) {
  std::lock_guard<std::mutex> lock(g_session_id_mutex);
  g_session_id = std::move(session_id);
}

std::string CurrentSessionId() {
  std::lock_guard<std::mutex> lock(g_session_id_mutex);
  return g_session_id;
}

std::string ParentSessionId() {
  std::lock_guard<std::mutex> lock(g_session_id_mutex);
  return g_parent_session_id;
}

void ExportParentSessionForUpdater() {
  const std::string id = CurrentSessionId();
  if (id.empty()) {
    return;
  }
#if defined(_WIN32)
  SetEnvUtf8(kParentSessionIdVariable, id);
#else
  setenv(kParentSessionIdVariable, id.c_str(), 1);
#endif
}

void ClearParentSessionExport() {
#if defined(_WIN32)
  SetEnvironmentVariableW(kParentSessionIdVariable, nullptr);
#else
  unsetenv(kParentSessionIdVariable);
#endif
}

void ConsumeParentSessionFromEnvironment() {
  std::string parent;
#if defined(_WIN32)
  parent = GetEnvUtf8(kParentSessionIdVariable);
  SetEnvironmentVariableW(kParentSessionIdVariable, nullptr);
#else
  if (const char* val = std::getenv(kParentSessionIdVariable); val && *val) {
    parent = val;
  }
  unsetenv(kParentSessionIdVariable);
#endif
  if (!parent.empty()) {
    std::lock_guard<std::mutex> lock(g_session_id_mutex);
    g_parent_session_id = std::move(parent);
  }
}

void InstallSessionLogCleanup() {
  static bool installed = false;
  if (installed) {
    return;
  }
  installed = true;
  std::atexit(FinalizeSessionLog);
}

void FinalizeSessionLog() {
  const std::filesystem::path file = DiscardableSessionLog();
  if (file.empty()) {
    return;
  }
  CloseLogFile();
  DeleteSessionLog(file);
}

void PrepareHardExit() {
  REX_LOGGER().Flush();
}

// For the window close, where guest threads still log: logging stays up while the file is closed and removed.
void DiscardSessionLogBeforeHardExit() {
  const std::filesystem::path file = DiscardableSessionLog();
  if (file.empty()) {
    return;
  }
  CloseLogFile();
  DeleteSessionLog(file);
}

void RemoveDiscardedSessionLogs() {
  const std::filesystem::path active = ActiveLogFile();
  if (active.empty()) {
    return;
  }
  std::error_code ec;
  for (std::filesystem::directory_iterator it(active.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::path marker = it->path();
    if (marker.extension() != kDiscardSuffix) {
      continue;
    }
    std::filesystem::path file = marker;
    file.replace_extension();
    std::error_code remove_ec;
    if (file != active && IsSessionLogName(file.filename().string()) && !MustKeepSessionLog(file)) {
      std::filesystem::remove(file, remove_ec);
    }
    std::filesystem::remove(marker, remove_ec);
  }
}

void BeginSessionLogHandoff() {
  const std::filesystem::path file = ActiveLogFile();
  if (file.empty()) {
    return;
  }

  REX_LOGGER().Flush();
  g_handed_off.store(true, std::memory_order_release);
  const std::string sid = CurrentSessionId();
#if defined(_WIN32)
  const std::wstring path = file.wstring();
  const std::wstring parent = std::to_wstring(GetCurrentProcessId());
  SetEnvironmentVariableW(kSessionLogVariable, path.c_str());
  SetEnvironmentVariableW(kSessionParentVariable, parent.c_str());
  SetEnvUtf8(kSessionIdVariable, sid);
#else
  const std::string path = file.string();
  const std::string parent = std::to_string(getpid());
  setenv(kSessionLogVariable, path.c_str(), 1);
  setenv(kSessionParentVariable, parent.c_str(), 1);
  if (!sid.empty()) {
    setenv(kSessionIdVariable, sid.c_str(), 1);
  }
#endif
}

void CancelSessionLogHandoff() {
  g_handed_off.store(false, std::memory_order_release);
  ClearInheritedSession();
}

std::optional<std::filesystem::path> TakeInheritedSessionLog(
    const std::vector<std::filesystem::path>& allowed_folders) {
  std::filesystem::path file;
  unsigned long parent = 0;
  std::string inherited_id;

#if defined(_WIN32)
  wchar_t path[32768];
  const DWORD path_length = GetEnvironmentVariableW(kSessionLogVariable, path, 32768);
  wchar_t pid[32];
  const DWORD pid_length = GetEnvironmentVariableW(kSessionParentVariable, pid, 32);
  inherited_id = GetEnvUtf8(kSessionIdVariable);
  ClearInheritedSession();
  if (path_length == 0 || path_length >= 32768) {
    return std::nullopt;
  }
  file = std::filesystem::path(std::wstring(path, path_length));
  if (pid_length > 0 && pid_length < 32) {
    parent = std::wcstoul(std::wstring(pid, pid_length).c_str(), nullptr, 10);
  }
#else
  const char* path = std::getenv(kSessionLogVariable);
  const char* pid = std::getenv(kSessionParentVariable);
  const char* sid = std::getenv(kSessionIdVariable);
  if (sid && *sid) {
    inherited_id = sid;
  }
  if (path == nullptr || *path == '\0') {
    ClearInheritedSession();
    return std::nullopt;
  }
  file = std::filesystem::path(path);
  if (pid != nullptr) {
    parent = std::strtoul(pid, nullptr, 10);
  }
  ClearInheritedSession();
#endif

  if (!IsAllowedSessionLog(file, allowed_folders)) {
    return std::nullopt;
  }
  if (!inherited_id.empty()) {
    SetCurrentSessionId(std::move(inherited_id));
  }
  WaitForPreviousProcess(parent);
  return file;
}

RetentionResult EnforceSessionLogRetention() {
  const std::filesystem::path active = ActiveLogFile();
  if (active.empty()) {
    return {};
  }
  std::error_code ec;
  const std::filesystem::path absolute = std::filesystem::absolute(active, ec);
  if (ec) {
    return {};
  }
  return EnforceLogRetention(absolute.parent_path(), absolute);
}

}  // namespace iron_man_2
