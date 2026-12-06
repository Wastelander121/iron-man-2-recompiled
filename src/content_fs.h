#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>

namespace iron_man_2 {

struct InstallProgress {
  std::string phase;
  uint64_t done_bytes = 0;  // across the whole install, never decreasing
  uint64_t total_bytes = 0;
};

struct InstallHooks {
  // Return false to cancel. Cancelling is possible until the new files are activated.
  std::function<bool(const InstallProgress&)> progress;
};

enum class CopyStep { kRead, kWrite, kFlush };

// The file system calls an install makes that tests replace. An empty function means the real call.
struct FileOps {
  std::function<void(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code&)> rename;
  std::function<void(const std::filesystem::path&, std::error_code&)> remove_all;
  std::function<uintmax_t(const std::filesystem::path&, std::error_code&)> available_space;
  std::function<bool(const std::filesystem::path&)> flush;
  // Fault injection only: true fails that step of copying the file to `dest`.
  std::function<bool(CopyStep step, const std::filesystem::path& dest)> fails;
  std::chrono::milliseconds retry_delay{300};  // between attempts of a rename (antivirus can hold a new folder)
  int rename_attempts = 10;
};

namespace content_fs {

namespace fs = std::filesystem;

std::string PathToUtf8(const fs::path& path);
fs::path::string_type LowerNative(fs::path::string_type text);

// A symbolic link or a junction. Cloud placeholders are reparse points too but redirect nothing.
bool IsLink(const fs::path& path);
bool IsAbsent(const fs::path& path);
bool IsPlainFile(const fs::path& path);
// Recursive deletion must not follow a link, so a link anywhere under `dir` makes the folder unsafe to delete.
bool ContainsLink(const fs::path& dir);
bool IsPlainFolder(const fs::path& path);
fs::path Resolved(const fs::path& path);
bool IsSameOrInside(const fs::path& outer, const fs::path& inner);
// True when `path` is below `root` (lexically); `root` itself does not count.
bool IsInside(const fs::path& root, const fs::path& path);

// True when `child` is a real folder directly inside `parent`, reached without a link on the way.
bool IsPlainChildDirectory(const fs::path& parent, const fs::path& child);
bool RenameWithRetry(const fs::path& from, const fs::path& to, const FileOps& ops, std::error_code& last);
// Writes a file's data, or a folder's entries on Linux, to the disk before a rename makes them live.
bool FlushToDisk(const fs::path& path);

enum class Removal { kGone, kUnsafe, kFailed };

// Deletes a folder only when it is absent or has no link at or under it.
Removal RemoveWorkFolder(const fs::path& dir, const FileOps& ops);

// Clears the folder when the operation ends, unless released.
class WorkFolderGuard {
 public:
  WorkFolderGuard(fs::path dir, const FileOps& ops) : dir_(std::move(dir)), ops_(ops) {}
  WorkFolderGuard(const WorkFolderGuard&) = delete;
  WorkFolderGuard& operator=(const WorkFolderGuard&) = delete;
  ~WorkFolderGuard() {
    if (armed_) {
      RemoveWorkFolder(dir_, ops_);
    }
  }
  void Release() { armed_ = false; }

 private:
  fs::path dir_;
  const FileOps& ops_;
  bool armed_ = true;
};

}  // namespace content_fs
}  // namespace iron_man_2
