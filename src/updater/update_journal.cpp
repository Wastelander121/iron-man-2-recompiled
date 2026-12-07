#include "updater/update_journal.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <fstream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <share.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "updater/sha256.h"
#include "updater/update_paths.h"

namespace trg::update {

// Each line reaches the disk before the step it announces, so a power cut leaves a journal that covers every
// file that may have changed.
bool AppendJournal(const std::filesystem::path& workspace, const std::string& line) {
#if defined(_WIN32)
  std::FILE* file = _wfsopen(JournalPath(workspace).c_str(), L"ab", _SH_DENYWR);
#else
  std::FILE* file = std::fopen(JournalPath(workspace).c_str(), "ab");
#endif
  if (!file) {
    return false;
  }
  bool ok = std::fputs((line + "\n").c_str(), file) >= 0 && std::fflush(file) == 0;
#if defined(_WIN32)
  ok = ok && _commit(_fileno(file)) == 0;
#else
  ok = ok && fsync(fileno(file)) == 0;
#endif
  return std::fclose(file) == 0 && ok;
}

std::vector<std::string> JournalLines(const std::filesystem::path& workspace) {
  std::vector<std::string> lines;
  std::ifstream in(JournalPath(workspace), std::ios::binary);
  std::string line;
  while (lines.size() < 20000 && std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (!line.empty()) {
      lines.push_back(line);
    }
  }
  return lines;
}

std::filesystem::path JournalPath(const std::filesystem::path& workspace) {
  return workspace / "journal.txt";
}

JournalState ReadJournalState(const std::filesystem::path& workspace) {
  const std::vector<std::string> lines = JournalLines(workspace);
  const auto has = [&](std::string_view word) { return std::find(lines.begin(), lines.end(), word) != lines.end(); };
  if (has("recovered")) return JournalState::kRecovered;
  if (has("committed")) return JournalState::kCommitted;
  if (has("rolledback")) return JournalState::kRolledBack;
  if (has("recovery")) return JournalState::kRecoveryAttempted;
  if (has("begin")) return JournalState::kOpen;
  return JournalState::kNone;
}

bool IsTerminal(JournalState state) {
  return state == JournalState::kNone || state == JournalState::kCommitted || state == JournalState::kRolledBack ||
         state == JournalState::kRecovered;
}

UpdateInstallLock::UpdateInstallLock(const std::filesystem::path& install_dir) {
#if defined(_WIN32)
  std::wstring key = install_dir.lexically_normal().native();
  std::transform(key.begin(), key.end(), key.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
  const std::string name = "Local\\IronMan2Update-" + Sha256Hex(Utf8Path(std::filesystem::path(key)));
  const HANDLE handle = CreateMutexA(nullptr, FALSE, name.c_str());
  const DWORD status = handle ? WaitForSingleObject(handle, 0) : WAIT_FAILED;
  handle_ = handle;
  held_ = status == WAIT_OBJECT_0 || status == WAIT_ABANDONED;
#else
  fd_ = open(install_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  held_ = fd_ >= 0 && flock(fd_, LOCK_EX | LOCK_NB) == 0;
#endif
}

UpdateInstallLock::~UpdateInstallLock() {
#if defined(_WIN32)
  if (held_) {
    ReleaseMutex(static_cast<HANDLE>(handle_));
  }
  if (handle_) {
    CloseHandle(static_cast<HANDLE>(handle_));
  }
#else
  if (fd_ >= 0) {
    close(fd_);
  }
#endif
}

bool WriteManifest(const std::filesystem::path& file, const std::vector<std::string>& files,
                   const std::vector<std::string>& hashes, const std::vector<std::string>& retired, std::string& error) {
  if (files.size() != hashes.size() || files.empty()) {
    error = "Cannot write the update manifest.";
    return false;
  }
  std::string text = std::string(kManifestFormat) + "\n";
  for (size_t i = 0; i < files.size(); ++i) {
    if (!IsValidSha256(hashes[i]) || files[i].find_first_of("\r\n") != std::string::npos) {
      error = "Cannot write the update manifest.";
      return false;
    }
    text += NormalizeSha256(hashes[i]) + " " + files[i] + "\n";
  }
  for (const std::string& name : retired) {
    if (name.empty() || name.find_first_of("\r\n") != std::string::npos) {
      error = "Cannot write the update manifest.";
      return false;
    }
    text += std::string(kManifestRetirePrefix) + name + "\n";
  }
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out.write(text.data(), std::streamsize(text.size()));
  out.close();
  if (!out) {
    error = "Cannot write the update manifest.";
    return false;
  }
  return true;
}

}  // namespace trg::update
