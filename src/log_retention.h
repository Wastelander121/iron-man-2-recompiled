#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace iron_man_2 {

struct RetentionPolicy {
  size_t max_normal_logs = 10;
  size_t max_crash_sessions = 10;
};

struct RetentionResult {
  size_t kept_normal = 0;
  size_t kept_crash = 0;
  size_t removed_files = 0;
  size_t failed_removals = 0;
  size_t skipped_unrelated = 0;
  bool rejected_unsafe_dir = false;
};

bool IsOwnedSessionLogName(std::string_view filename);
bool IsOwnedSessionDumpName(std::string_view filename);
bool IsOwnedDiscardMarkerName(std::string_view filename);

std::string SessionStemFromArtifact(std::string_view filename);

// True when the log records a crash, hang, startup failure or GPU loss, so it must never be discarded.
bool LogHasPreservedDiagnostics(const std::filesystem::path& file);

bool ValidateRetentionDirectory(const std::filesystem::path& logs_dir);

RetentionResult EnforceLogRetention(const std::filesystem::path& logs_dir,
                                    const std::filesystem::path& active_log,
                                    const RetentionPolicy& policy = {});

}  // namespace iron_man_2
