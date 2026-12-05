#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace trg::update {

// The state a workspace's journal.txt records. kOpen means files may have been replaced and nothing has
// restored or committed them yet.
enum class JournalState { kNone, kOpen, kCommitted, kRolledBack, kRecoveryAttempted, kRecovered };

inline constexpr std::string_view kManifestFormat = "format=2";

std::filesystem::path JournalPath(const std::filesystem::path& workspace);
JournalState ReadJournalState(const std::filesystem::path& workspace);
bool IsTerminal(JournalState state);

// One install or recovery per installation folder at a time, across processes.
class UpdateInstallLock {
 public:
  explicit UpdateInstallLock(const std::filesystem::path& install_dir);
  ~UpdateInstallLock();
  UpdateInstallLock(const UpdateInstallLock&) = delete;
  UpdateInstallLock& operator=(const UpdateInstallLock&) = delete;
  bool held() const { return held_; }

 private:
  bool held_ = false;
#if defined(_WIN32)
  void* handle_ = nullptr;
#else
  int fd_ = -1;
#endif
};

bool WriteManifest(const std::filesystem::path& file, const std::vector<std::string>& files,
                   const std::vector<std::string>& hashes, std::string& error);
bool AppendJournal(const std::filesystem::path& workspace, const std::string& line);
std::vector<std::string> JournalLines(const std::filesystem::path& workspace);

}  // namespace trg::update
