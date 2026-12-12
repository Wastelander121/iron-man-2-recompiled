#include "updater/install_transaction.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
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
#include <fcntl.h>
#include <unistd.h>
#endif

#include "updater/sha256.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"

namespace trg::update {
namespace {

constexpr std::uintmax_t kSpaceMargin = 32ull << 20;

unsigned long CurrentProcessIdValue() {
#if defined(_WIN32)
  return GetCurrentProcessId();
#else
  return static_cast<unsigned long>(getpid());
#endif
}

struct ManifestEntry {
  std::string relative;
  std::string sha256;
  std::filesystem::path source;
  std::filesystem::path target;
  std::filesystem::path backup;
  bool existed = false;
  // A file of an older layout that the install removes instead of replacing.
  bool retire = false;
};

std::string RelativePath(const std::filesystem::path& path, const std::filesystem::path& root) {
  return Utf8Path(path.lexically_relative(root));
}

void Log(const InstallOptions& options, std::string_view text) {
  if (options.log) {
    options.log(text);
  }
}

bool Interrupted(const InstallOptions& options, std::string_view point) {
  return options.interrupt && options.interrupt(point);
}

std::filesystem::path Workspace(const UpdateJob& job) {
  return job.manifest_file.parent_path();
}

std::uintmax_t FreeSpace(const InstallOptions& options, const std::filesystem::path& path) {
  if (options.free_space) {
    return options.free_space(path).value_or(0);
  }
  std::error_code ec;
  const std::filesystem::space_info info = std::filesystem::space(path, ec);
  return ec ? 0 : info.available;
}

bool CheckTarget(const std::string& relative, const UpdateJob& job, std::filesystem::path& target,
                 std::string& error) {
  target = job.install_dir / PathFromUtf8(relative);
  if (!PathIsWithin(target, job.install_dir)) {
    error = "The update manifest points outside the installation.";
    return false;
  }
  if (HasReparseAncestor(target, job.install_dir)) {
    error = "The installation contains a link that the update will not follow.";
    return false;
  }
  return true;
}

bool ReadManifest(const UpdateJob& job, const InstallOptions& options, std::vector<ManifestEntry>& entries,
                  std::string& error) {
  std::ifstream in(job.manifest_file, std::ios::binary);
  if (!in) {
    error = "Cannot read the update manifest.";
    return false;
  }
  std::set<std::string> seen;
  std::string line;
  bool format_seen = false;
  bool retire_allowed = false;
  size_t files = 0;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }
    if (!format_seen) {
      if (line != kManifestFormat && line != kManifestFormatWithoutRetired) {
        error = "The update manifest format is not supported.";
        return false;
      }
      retire_allowed = line == kManifestFormat;
      format_seen = true;
      continue;
    }
    const bool retire = retire_allowed && line.starts_with(kManifestRetirePrefix);
    if (!retire &&
        (line.size() < 66 || line[64] != ' ' || !IsValidSha256(std::string_view(line).substr(0, 64)))) {
      error = "The update manifest is damaged.";
      return false;
    }
    std::string normalized;
    std::string reason;
    const std::string_view path_text =
        std::string_view(line).substr(retire ? kManifestRetirePrefix.size() : size_t{65});
    if (!NormalizeRelativePath(path_text, normalized, &reason)) {
      error = "The update manifest contains an unsafe path (" + reason + ").";
      return false;
    }
    if (IsProtectedRelativePath(normalized)) {
      error = "The update manifest contains a protected path: " + normalized + ".";
      return false;
    }
    std::string key = normalized;
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (!seen.insert(key).second) {
      error = "The update manifest names a file twice: " + normalized + ".";
      return false;
    }
    ManifestEntry entry;
    entry.relative = normalized;
    entry.retire = retire;
    entry.backup = job.backup_dir / PathFromUtf8(normalized);
    if (!retire) {
      entry.sha256 = NormalizeSha256(std::string_view(line).substr(0, 64));
      entry.source = job.staging_dir / PathFromUtf8(normalized);
      if (!PathIsWithin(entry.source, job.staging_dir) || !IsRegularFile(entry.source)) {
        error = "The update is missing " + normalized + ".";
        return false;
      }
      ++files;
    }
    if (!CheckTarget(normalized, job, entry.target, error)) {
      return false;
    }
    entries.push_back(std::move(entry));
    if (entries.size() > 10000) {
      error = "The update manifest holds too many files.";
      return false;
    }
  }
  if (files == 0) {
    error = "The update manifest is empty.";
    return false;
  }
  Log(options, "manifest entries: " + std::to_string(entries.size()));
  return true;
}

// A rename can reach the disk before the data it names, so a power cut could leave the new name empty.
bool FlushToDisk(const std::filesystem::path& path) {
#if defined(_WIN32)
  for (int attempt = 0;; ++attempt) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      const bool flushed = FlushFileBuffers(file) != 0;
      CloseHandle(file);
      return flushed;
    }
    const DWORD error = GetLastError();
    if (attempt == 20 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION)) {
      return false;
    }
    Sleep(100);
  }
#else
  const int file = open(path.c_str(), O_RDONLY);
  if (file < 0) {
    return false;
  }
  const bool flushed = fsync(file) == 0;
  close(file);
  return flushed;
#endif
}

bool ReplaceFile(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
  // Another process can hold a file for a moment; only those errors are retried, for up to two seconds.
  for (int attempt = 0;; ++attempt) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
      return true;
    }
    const DWORD error = GetLastError();
    if (attempt == 20 ||
        (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED)) {
      return false;
    }
    Sleep(100);
  }
#else
  return rename(from.c_str(), to.c_str()) == 0;
#endif
}

bool ReplaceFileOr(const std::filesystem::path& from, const std::filesystem::path& to,
                   const InstallOptions& options) {
  return options.replace ? options.replace(from, to) : ReplaceFile(from, to);
}

bool FreeTemporaryName(const std::filesystem::path& folder, const std::string& stem, std::filesystem::path& name) {
  std::error_code ec;
  for (int attempt = 0; attempt < 100; ++attempt) {
    name = folder / (stem + std::to_string(CurrentProcessIdValue()) + "-" + std::to_string(attempt) + ".tmp");
    if (std::filesystem::symlink_status(name, ec).type() == std::filesystem::file_type::not_found) {
      return true;
    }
  }
  return false;
}

// A copy keeps its source's read-only attribute, which libc++ does not clear before deleting the file.
void RemoveTemporary(const std::filesystem::path& path) {
#if defined(_WIN32)
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
#endif
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

// The copy is written beside the target first, so the target is only ever swapped whole.
bool CopyInto(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& stem,
              const InstallOptions& options, bool require_flush) {
  std::filesystem::path temporary;
  if (!FreeTemporaryName(to.parent_path(), stem, temporary)) {
    return false;
  }
  std::error_code ec;
  std::filesystem::copy_file(from, temporary, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec || (!FlushToDisk(temporary) && require_flush) || !ReplaceFileOr(temporary, to, options)) {
    RemoveTemporary(temporary);
    return false;
  }
  return true;
}

// Files a running game or launcher still holds are found before anything is changed.
bool CheckWritable([[maybe_unused]] const ManifestEntry& entry, std::string& error) {
#if defined(_WIN32)
  if (!entry.existed) {
    return true;
  }
  const HANDLE file = CreateFileW(entry.target.c_str(), GENERIC_WRITE | DELETE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    error = GetLastError() == ERROR_SHARING_VIOLATION || GetLastError() == ERROR_LOCK_VIOLATION
                ? "A program is still using " + entry.relative + ". Close the game and try again."
                : "Cannot write " + entry.relative + ". Check the folder's permissions.";
    return false;
  }
  CloseHandle(file);
#endif
  return true;
}

bool Preflight(const UpdateJob& job, std::vector<ManifestEntry>& entries, const InstallOptions& options,
               std::string& error) {
  std::uintmax_t incoming = 0;
  std::uintmax_t existing = 0;
  for (ManifestEntry& entry : entries) {
    std::error_code ec;
    const std::filesystem::file_status status = std::filesystem::symlink_status(entry.target, ec);
    if (status.type() == std::filesystem::file_type::not_found) {
      entry.existed = false;
    } else if (ec) {
      error = "Cannot inspect " + entry.relative + ".";
      return false;
    } else if (std::filesystem::is_symlink(status) || !std::filesystem::is_regular_file(status)) {
      error = "The installation has an unexpected file at " + entry.relative + ".";
      return false;
    } else {
      entry.existed = true;
      existing += std::filesystem::file_size(entry.target, ec);
    }
    if (entry.retire) {
      if (!CheckWritable(entry, error)) {
        return false;
      }
      continue;
    }
    std::string hash_error;
    if (Sha256FileHex(entry.source, hash_error) != entry.sha256) {
      error = "The prepared update was changed after it was verified: " + entry.relative + ".";
      return false;
    }
    incoming += std::filesystem::file_size(entry.source, ec);
    if (!CheckWritable(entry, error)) {
      return false;
    }
  }
  const bool shared_volume = job.install_dir.root_name() == job.backup_dir.root_name();
  const std::uintmax_t install_need = incoming + kSpaceMargin + (shared_volume ? existing : 0);
  if (FreeSpace(options, job.install_dir) < install_need ||
      (!shared_volume && FreeSpace(options, job.backup_dir) < existing + kSpaceMargin)) {
    error = "There is not enough free disk space to install the update.";
    return false;
  }
  return true;
}

bool MakeBackup(const std::vector<ManifestEntry>& entries, const InstallOptions& options, std::string& error) {
  Log(options, "backup start");
  std::error_code ec;
  for (const ManifestEntry& entry : entries) {
    if (!entry.existed) {
      continue;
    }
    std::filesystem::create_directories(entry.backup.parent_path(), ec);
    if (ec) {
      error = "Cannot create the update backup folder.";
      return false;
    }
    std::filesystem::copy_file(entry.target, entry.backup, std::filesystem::copy_options::overwrite_existing, ec);
    std::string hash_error;
    if (ec || !FlushToDisk(entry.backup) ||
        Sha256FileHex(entry.backup, hash_error) != Sha256FileHex(entry.target, hash_error)) {
      error = "Cannot back up " + entry.relative + ".";
      return false;
    }
  }
  Log(options, "backup complete");
  return true;
}

bool VerifyInstalled(const ManifestEntry& entry, std::string& error) {
  std::string hash_error;
  if (Sha256FileHex(entry.target, hash_error) != entry.sha256) {
    error = "The installed file does not match the update: " + entry.relative + ".";
    return false;
  }
  return true;
}

struct JournalEntry {
  std::string relative;
  bool existed = false;
};

bool Restore(const UpdateJob& job, const std::vector<JournalEntry>& changed) {
  bool ok = true;
  for (auto it = changed.rbegin(); it != changed.rend(); ++it) {
    std::filesystem::path target;
    std::string error;
    if (!CheckTarget(it->relative, job, target, error)) {
      ok = false;
      continue;
    }
    std::error_code ec;
    if (!it->existed) {
      std::filesystem::remove(target, ec);
      ok = ok && !ec;
      continue;
    }
    const std::filesystem::path backup = job.backup_dir / PathFromUtf8(it->relative);
    std::string hash_error;
    const std::string expected = Sha256FileHex(backup, hash_error);
    if (expected.empty()) {
      ok = false;
      continue;
    }
    if (Sha256FileHex(target, hash_error) == expected) {
      continue;
    }
    InstallOptions plain;
    // Restoring matters more than a failed flush.
    if (!CopyInto(backup, target, ".trg-update-rollback-", plain, false) ||
        Sha256FileHex(target, hash_error) != expected) {
      ok = false;
    }
  }
  return ok;
}

bool Rollback(const UpdateJob& job, const std::vector<JournalEntry>& changed, const InstallOptions& options,
              std::string& error) {
  Log(options, "rollback start");
  if (!Restore(job, changed)) {
    AppendJournal(Workspace(job), "rollback-failed");
    error = "The previous files could not be restored.";
    Log(options, "rollback failed");
    return false;
  }
  AppendJournal(Workspace(job), "rolledback");
  Log(options, "rollback complete");
  return true;
}

void RemoveWorkFolders(const UpdateJob& job) {
  std::error_code ec;
  std::filesystem::remove_all(job.backup_dir, ec);
  std::filesystem::remove_all(job.staging_dir, ec);
}

}  // namespace

bool ValidateInstallJob(const UpdateJob& job, std::string& error) {
  error.clear();
  if (job.parent_pid == 0) {
    error = "The update job has no launcher process.";
    return false;
  }
  for (const std::filesystem::path* path : {&job.install_dir, &job.staging_dir, &job.backup_dir, &job.manifest_file,
                                            &job.restart_executable, &job.log_file}) {
    if (path->empty() || !path->is_absolute()) {
      error = "The update job contains a relative path.";
      return false;
    }
  }
  const auto workspace = job.manifest_file.parent_path();
  if (!IsUpdateWorkspace(workspace) || job.manifest_file != workspace / "manifest.txt" ||
      job.log_file != workspace / "trg-updater.log" || job.backup_dir != workspace / "backup" ||
      !PathIsWithin(job.staging_dir, workspace / "staging") ||
      HasReparseAncestor(job.staging_dir / "job.txt", workspace) ||
      HasReparseAncestor(job.backup_dir / "job.txt", workspace)) {
    error = "The update job points outside its temporary workspace.";
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(job.install_dir, ec) || !std::filesystem::is_directory(job.staging_dir, ec)) {
    error = "The update job names a missing folder.";
    return false;
  }
  if (PathIsWithin(job.staging_dir, job.install_dir) || PathIsWithin(job.install_dir, job.staging_dir) ||
      PathIsWithin(job.backup_dir, job.install_dir) || PathIsWithin(job.install_dir, job.backup_dir) ||
      PathIsWithin(job.backup_dir, job.staging_dir) || PathIsWithin(job.staging_dir, job.backup_dir)) {
    error = "The update staging and backup folders must be separate from the installation and each other.";
    return false;
  }
  if (PathIsWithin(job.manifest_file, job.install_dir) || PathIsWithin(job.log_file, job.install_dir)) {
    error = "The update job must not write into the installation before replacement.";
    return false;
  }
  if (!IsRegularFile(job.manifest_file)) {
    error = "The update manifest is missing.";
    return false;
  }
  if (!PathIsWithin(job.restart_executable, job.install_dir)) {
    error = "The restart program is outside the installation.";
    return false;
  }
  return true;
}

InstallOutcome InstallFiles(const UpdateJob& job, const InstallOptions& options, bool restart) {
  InstallOutcome outcome;
  if (!ValidateInstallJob(job, outcome.error)) {
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  const UpdateInstallLock lock(job.install_dir);
  if (!lock.held()) {
    outcome.error = "Another update or recovery is already running for this installation.";
    outcome.status = InstallStatus::kLocked;
    return outcome;
  }
  if (ReadJournalState(Workspace(job)) != JournalState::kNone) {
    outcome.error = "This update was already attempted; it will not be applied twice.";
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }

  std::vector<ManifestEntry> entries;
  if (!ReadManifest(job, options, entries, outcome.error)) {
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  std::string restart_relative;
  if (!NormalizeRelativePath(RelativePath(job.restart_executable, job.install_dir), restart_relative)) {
    outcome.error = "The restart program is not inside the installation.";
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  if (std::none_of(entries.begin(), entries.end(),
                   [&](const ManifestEntry& entry) { return !entry.retire && entry.relative == restart_relative; })) {
    outcome.error = "The update does not contain the launcher program.";
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  if (!Preflight(job, entries, options, outcome.error)) {
    Log(options, "preflight failed: " + outcome.error);
    outcome.status = InstallStatus::kPreflightFailed;
    return outcome;
  }
  if (!MakeBackup(entries, options, outcome.error)) {
    Log(options, "backup failed: " + outcome.error);
    RemoveWorkFolders(job);
    outcome.status = InstallStatus::kBackupFailed;
    return outcome;
  }
  if (!AppendJournal(Workspace(job), "begin")) {
    outcome.error = "Cannot write the update journal.";
    outcome.status = InstallStatus::kBackupFailed;
    return outcome;
  }

  const size_t retiring = static_cast<size_t>(
      std::count_if(entries.begin(), entries.end(), [](const ManifestEntry& entry) { return entry.retire; }));
  Log(options, "replacing " + std::to_string(entries.size() - retiring) + " files");
  std::vector<JournalEntry> changed;
  std::string failure;
  for (const ManifestEntry& entry : entries) {
    if (entry.retire) {
      continue;
    }
    if (Interrupted(options, "replace")) {
      outcome.status = InstallStatus::kInterrupted;
      return outcome;
    }
    std::error_code ec;
    std::filesystem::create_directories(entry.target.parent_path(), ec);
    if (ec) {
      failure = "Cannot create the folder for " + entry.relative + ".";
      break;
    }
    if (!AppendJournal(Workspace(job), "replace\t" + std::string(entry.existed ? "1" : "0") + "\t" + entry.relative)) {
      failure = "Cannot write the update journal.";
      break;
    }
    changed.push_back({entry.relative, entry.existed});
    if (!CopyInto(entry.source, entry.target, ".trg-update-", options, true)) {
      failure = "Cannot replace " + entry.relative + ".";
      break;
    }
    if (!VerifyInstalled(entry, failure)) {
      break;
    }
  }
  for (const ManifestEntry& entry : entries) {
    if (!failure.empty()) {
      break;
    }
    if (!entry.retire || !entry.existed) {
      continue;
    }
    if (Interrupted(options, "retire")) {
      outcome.status = InstallStatus::kInterrupted;
      return outcome;
    }
    if (!AppendJournal(Workspace(job), "retire\t" + entry.relative)) {
      failure = "Cannot write the update journal.";
      break;
    }
    changed.push_back({entry.relative, true});
    std::error_code ec;
    if (!std::filesystem::remove(entry.target, ec) || ec) {
      failure = "Cannot remove " + entry.relative + ".";
      break;
    }
    Log(options, "retired " + entry.relative);
  }

  if (!failure.empty()) {
    Log(options, "install failed: " + failure);
    outcome.error = failure;
    const bool restored = Rollback(job, changed, options, outcome.error);
    if (restored) {
      RemoveWorkFolders(job);
    }
    outcome.status = restored ? InstallStatus::kInstallFailedRolledBack : InstallStatus::kInstallFailedRollbackFailed;
    return outcome;
  }
  Log(options, "replacement complete");
  Log(options, "verification complete");
  if (Interrupted(options, "verified")) {
    outcome.status = InstallStatus::kInterrupted;
    return outcome;
  }

  if (restart) {
    Log(options, "restart start");
    std::string restart_error;
    if (!LaunchApplication(job.restart_executable, job.restart_arguments, job.install_dir, restart_error, true)) {
      Log(options, "restart failed: " + restart_error);
      outcome.error = restart_error;
      const bool restored = Rollback(job, changed, options, outcome.error);
      if (restored) {
        RemoveWorkFolders(job);
      }
      outcome.status =
          restored ? InstallStatus::kRestartFailedRolledBack : InstallStatus::kRestartFailedRollbackFailed;
      return outcome;
    }
    Log(options, "restart complete");
  }

  AppendJournal(Workspace(job), "committed");
  RemoveWorkFolders(job);
  outcome.status = InstallStatus::kSuccess;
  return outcome;
}

InstallOutcome RecoverInstall(const UpdateJob& job, const InstallOptions& options) {
  InstallOutcome outcome;
  if (!ValidateInstallJob(job, outcome.error)) {
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  const UpdateInstallLock lock(job.install_dir);
  if (!lock.held()) {
    outcome.error = "Another update or recovery is already running for this installation.";
    outcome.status = InstallStatus::kLocked;
    return outcome;
  }
  const JournalState state = ReadJournalState(Workspace(job));
  if (state != JournalState::kOpen) {
    outcome.error = state == JournalState::kRecoveryAttempted
                        ? "The interrupted update was already recovered once without success."
                        : "There is no interrupted update to recover.";
    outcome.status = InstallStatus::kRecoveryFailed;
    return outcome;
  }

  std::vector<JournalEntry> changed;
  for (const std::string& line : JournalLines(Workspace(job))) {
    std::string_view path_text;
    bool existed = true;
    if (line.starts_with("replace\t") && line.size() >= 11 && line[9] == '\t' && (line[8] == '0' || line[8] == '1')) {
      path_text = std::string_view(line).substr(10);
      existed = line[8] == '1';
    } else if (line.starts_with("retire\t") && line.size() > 7) {
      path_text = std::string_view(line).substr(7);
    } else {
      continue;
    }
    std::string relative;
    std::filesystem::path target;
    if (!NormalizeRelativePath(path_text, relative) || IsProtectedRelativePath(relative) ||
        !CheckTarget(relative, job, target, outcome.error)) {
      outcome.error = "The update journal is damaged.";
      outcome.status = InstallStatus::kRecoveryFailed;
      return outcome;
    }
    changed.push_back({relative, existed});
  }
  if (!AppendJournal(Workspace(job), "recovery")) {
    outcome.error = "Cannot write the update journal.";
    outcome.status = InstallStatus::kRecoveryFailed;
    return outcome;
  }
  Log(options, "recovery of " + std::to_string(changed.size()) + " files");
  if (!Restore(job, changed)) {
    outcome.error = "The previous files could not be restored.";
    outcome.status = InstallStatus::kRecoveryFailed;
    Log(options, "recovery failed");
    return outcome;
  }
  AppendJournal(Workspace(job), "recovered");
  RemoveWorkFolders(job);
  Log(options, "recovery complete");
  outcome.status = InstallStatus::kRecovered;
  return outcome;
}

}  // namespace trg::update
