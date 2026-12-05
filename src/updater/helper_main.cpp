#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "updater/install_transaction.h"
#include "updater/update_job.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"

namespace {

enum ExitCode {
  kSuccess = 0,
  kBadJob = 2,
  kParentWaitFailed = 3,
  kInvalidJob = 4,
  kBackupFailed = 5,
  kInstallFailedRolledBack = 6,
  kRestartFailedRolledBack = 7,
  kInstallFailedRollbackFailed = 8,
  kRestartFailedRollbackFailed = 9,
  kLocked = 10,
  kPreflightFailed = 11,
  kInterrupted = 12,
  kRecoveryFailed = 13,
};

ExitCode CodeFor(trg::update::InstallStatus status) {
  using trg::update::InstallStatus;
  switch (status) {
    case InstallStatus::kSuccess:
      return kSuccess;
    case InstallStatus::kInvalidJob:
      return kInvalidJob;
    case InstallStatus::kBackupFailed:
      return kBackupFailed;
    case InstallStatus::kInstallFailedRolledBack:
      return kInstallFailedRolledBack;
    case InstallStatus::kInstallFailedRollbackFailed:
      return kInstallFailedRollbackFailed;
    case InstallStatus::kRestartFailedRolledBack:
      return kRestartFailedRolledBack;
    case InstallStatus::kRestartFailedRollbackFailed:
      return kRestartFailedRollbackFailed;
    case InstallStatus::kLocked:
      return kLocked;
    case InstallStatus::kPreflightFailed:
      return kPreflightFailed;
    case InstallStatus::kInterrupted:
      return kInterrupted;
    case InstallStatus::kRecovered:
      return kSuccess;
    case InstallStatus::kRecoveryFailed:
      return kRecoveryFailed;
  }
  return kInvalidJob;
}

std::string ArgumentsText(const std::vector<std::string>& arguments) {
  std::string text;
  for (const std::string& argument : arguments) {
    if (!text.empty()) {
      text += ' ';
    }
    text += argument;
  }
  return text;
}

}  // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  // The helper runs from a temporary folder: DLLs planted beside it must never load.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
  int argument_count = 0;
  wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
  if (!arguments) {
    return kBadJob;
  }
  std::filesystem::path job_path;
  bool recover = false;
  bool valid_arguments = argument_count == 3 || argument_count == 4;
  for (int i = 1; valid_arguments && i < argument_count; ++i) {
    const std::wstring_view argument(arguments[i]);
    if (argument == L"--job" && i + 1 < argument_count && job_path.empty()) {
      job_path = std::filesystem::path(arguments[++i]);
    } else if (argument == L"--recover" && !recover) {
      recover = true;
    } else {
      valid_arguments = false;
    }
  }
  LocalFree(arguments);
  if (!valid_arguments || (argument_count == 4) != recover || job_path.filename() != "job.txt" ||
      !trg::update::IsUpdateWorkspace(job_path.parent_path())) {
    return kBadJob;
  }

  std::ofstream log(job_path.parent_path() / "trg-updater.log", std::ios::binary | std::ios::app);
  auto write = [&log](std::string_view text) {
    log << text << '\n';
    log.flush();
  };

  write(recover ? "trg-updater starting recovery" : "trg-updater starting");
  write("job: " + trg::update::Utf8Path(job_path));

  std::string error;
  const std::optional<trg::update::UpdateJob> job = trg::update::ReadUpdateJob(job_path, error);
  if (!job) {
    write("job read failed: " + error);
    write("exit code: " + std::to_string(kBadJob));
    return kBadJob;
  }
  if (job->manifest_file.parent_path() != job_path.parent_path() || !trg::update::ValidateInstallJob(*job, error)) {
    write("invalid update job: " + error);
    return kInvalidJob;
  }
  if (!job->log_file.empty()) {
    log.close();
    log.open(job->log_file, std::ios::binary | std::ios::app);
  }
  write("install root: " + trg::update::Utf8Path(job->install_dir));
  write("staging root: " + trg::update::Utf8Path(job->staging_dir));
  write("manifest: " + trg::update::Utf8Path(job->manifest_file));
  write("restart executable: " + trg::update::Utf8Path(job->restart_executable));
  write("restart arguments: " + ArgumentsText(job->restart_arguments));
  write("waiting for parent pid " + std::to_string(job->parent_pid));
  if (!trg::update::WaitForProcess(job->parent_pid, 120000, error)) {
    write("parent wait failed: " + error);
    write("exit code: " + std::to_string(kParentWaitFailed));
    return kParentWaitFailed;
  }
  write("parent exited");

  trg::update::InstallOptions options;
  options.log = write;
  const trg::update::InstallOutcome outcome =
      recover ? trg::update::RecoverInstall(*job, options) : trg::update::InstallFiles(*job, options, true);
  const ExitCode code = CodeFor(outcome.status);
  if (outcome.status == trg::update::InstallStatus::kSuccess) {
    write("install result: success");
    write("update installed and restarted");
    std::error_code ec;
    std::filesystem::remove(job_path, ec);
  } else {
    write((recover ? "recovery result: " : "install result: ") +
          (outcome.status == trg::update::InstallStatus::kRecovered ? std::string("success") : outcome.error));
    std::string recovery;
    if (trg::update::LaunchApplication(job->restart_executable, job->restart_arguments, job->install_dir,
                                       recovery, true)) {
      write("previous launcher restarted");
    } else {
      write("could not restart the previous launcher: " + recovery);
    }
  }
  write("exit code: " + std::to_string(code));
  return code;
}
