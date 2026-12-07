#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <trg/platform.h>

#include "updater/github_release.h"
#include "updater/url_policy.h"
#include "updater/version.h"

namespace trg::update {

enum class UpdateState {
  kIdle,
  kChecking,
  kNoUpdate,
  kAvailable,
  kDownloading,
  kVerifying,
  kPreparing,
  kReadyToRestart,
  kCancelled,
  kFailed,
  kRecoveryAvailable,
  kRecoveryFailed,
};

enum class UpdatePackageKind { kZip, kAppImage };

struct UpdateConfig {
  std::string current_version;
  std::string releases_url;
  std::string user_agent;
  // Every request and redirect stays on these hosts; package and checksum addresses also start with the prefix.
  std::vector<std::string> allowed_hosts = GitHubReleaseHosts();
  std::string download_url_prefix;
  // Replaces the address policy; only the network tests set it.
  std::function<bool(const std::string& url)> url_filter;
  int connect_timeout_ms = 15000;
  int receive_timeout_ms = 30000;
  // Automatic retries of one request after a transient failure (429, 5xx, timeouts, dropped connections),
  // all inside the deadline of the whole check or download.
  int max_attempts = 3;
  int retry_base_delay_ms = 1000;
  int retry_max_delay_ms = 30000;
  int check_deadline_ms = 90000;
  int download_deadline_ms = 45 * 60 * 1000;
  UpdatePackageKind package_kind = UpdatePackageKind::kZip;
  std::function<std::string(const SemanticVersion&)> asset_name;
  std::function<std::string(const SemanticVersion&)> checksum_asset_name;
  std::filesystem::path install_dir;
  std::filesystem::path appimage_path;
  std::filesystem::path restart_executable;
  std::vector<std::string> restart_arguments;
  std::vector<std::string> required_staged_files;
  // Checks the extracted package beyond the required files; returns why it must not be installed, or nothing.
  std::function<std::string(const std::filesystem::path& content_root)> validate_staging;
  // Files of an older layout that the install removes, with a backup, when the installation still has them.
  std::vector<std::string> retired_files;
  bool install_supported = false;
  std::string install_unsupported_reason;
  std::optional<std::filesystem::path> release_json_override;
  std::optional<std::string> sha256_override;
  std::function<void(std::string_view)> log;
  // Tests replace the background removal of old workspaces and the free space of a volume.
  std::function<void()> workspace_cleanup;
  std::function<std::optional<std::uintmax_t>(const std::filesystem::path&)> free_space;
};

struct UpdateSnapshot {
  UpdateState state = UpdateState::kIdle;
  std::string current_version;
  std::string latest_version;
  std::string release_url;
  std::string release_notes;
  std::string asset_name;
  std::string error;
  std::string install_unsupported_reason;
  float progress = -1.0f;
  std::uint64_t bytes_received = 0;
  std::uint64_t bytes_total = 0;
  bool install_supported = false;
  bool retry_available = false;
  bool retry_check = false;
  bool manual_check = false;
  bool cancel_available = false;
  bool no_release = false;
  bool stable_channel = true;
};

class UpdateController {
 public:
  explicit UpdateController(UpdateConfig config);
  ~UpdateController();

  UpdateController(const UpdateController&) = delete;
  UpdateController& operator=(const UpdateController&) = delete;

  void StartCheck(bool manual = false);
  void StartDownload();
  bool Retry();
  bool RetryNeedsInstall() const { return snapshot_.state == UpdateState::kFailed && retry_kind_ == RetryKind::kInstall; }
  bool BeginInstall();
  // Restores the files an interrupted install replaced; true when the helper started and the launcher must exit.
  bool BeginRecovery();
  // Stops a running check or download, or discards a prepared update.
  void Cancel();
  bool Busy() const { return task_.running(); }
  void Poll();

  const UpdateSnapshot& snapshot() const { return snapshot_; }

 private:
  enum class TaskKind { kNone, kCheck, kDownload };
  enum class RetryKind { kCheck, kDownload, kInstall };

  struct CheckOutcome;
  struct DownloadShared;
  struct Background;
  struct WorkspaceCleanup {
    std::filesystem::path path;
    bool enabled = false;
    ~WorkspaceCleanup();
  };

  void FinishCheck(trg::Task::State state, const std::string& error);
  void FinishDownload(trg::Task::State state, const std::string& error);
  void FailCheck(std::string error, bool manual);
  void Fail(std::string error, RetryKind retry, bool check_failure);
  void ShowRecovery();
  bool MakeWorkspace(std::string& error);
  void CleanupWorkspace();

  UpdateConfig config_;
  std::optional<SemanticVersion> current_version_;
  UpdateSnapshot snapshot_;
  WorkspaceCleanup cleanup_;
  TaskKind task_kind_ = TaskKind::kNone;
  RetryKind retry_kind_ = RetryKind::kCheck;
  std::shared_ptr<CheckOutcome> check_outcome_;
  std::shared_ptr<DownloadShared> download_;
  std::optional<Release> release_;
  std::optional<ReleaseAsset> asset_;
  std::optional<ReleaseAsset> checksum_asset_;
  std::filesystem::path workspace_;
  std::filesystem::path download_path_;
  std::filesystem::path staging_path_;
  std::filesystem::path backup_path_;
  std::filesystem::path manifest_path_;
  std::filesystem::path recovery_workspace_;
  bool recovery_shown_ = false;
  bool install_started_ = false;
  // Workers only reach state through these shared objects, so a leaked or destroyed controller is never touched.
  std::shared_ptr<Background> background_;
  std::thread background_thread_;
  trg::Task task_;
};

}  // namespace trg::update
