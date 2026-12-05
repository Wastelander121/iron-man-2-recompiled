#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "updater/update_job.h"
#include "updater/update_journal.h"

namespace trg::update {

enum class InstallStatus {
  kSuccess,
  kInvalidJob,
  kBackupFailed,
  kInstallFailedRolledBack,
  kInstallFailedRollbackFailed,
  kRestartFailedRolledBack,
  kRestartFailedRollbackFailed,
  kLocked,
  kPreflightFailed,
  kInterrupted,
  kRecovered,
  kRecoveryFailed,
};

struct InstallOutcome {
  InstallStatus status = InstallStatus::kInvalidJob;
  std::string error;
};

struct InstallOptions {
  std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to)> replace;
  std::function<void(std::string_view)> log;
  // Free bytes on the volume holding a path; tests replace it.
  std::function<std::optional<std::uintmax_t>(const std::filesystem::path&)> free_space;
  // Tests stop the transaction here as a killed helper would, leaving the journal open.
  std::function<bool(std::string_view point)> interrupt;
};

bool ValidateInstallJob(const UpdateJob& job, std::string& error);
InstallOutcome InstallFiles(const UpdateJob& job, const InstallOptions& options, bool restart);
// Puts back every file an interrupted install had replaced, from the workspace backup, and records it.
InstallOutcome RecoverInstall(const UpdateJob& job, const InstallOptions& options);

}  // namespace trg::update
