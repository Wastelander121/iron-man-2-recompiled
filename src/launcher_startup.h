#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>


namespace iron_man_2 {

enum class StartupStage : uint32_t {
  kProcessStart = 0,
  kSettingsReady,
  kWindowCreated,
  kHardwareDiscoveryStarted,
  kHardwareDiscoveryCompleted,
  kRendererInitStarted,
  kRendererInitCompleted,
  kLauncherInitialized,
  kAssetsReady,
  kFirstFrameSubmitted,
  kFirstFramePresented,
  kWindowRevealed,
  kLauncherInteractive,
  kContentVerificationCompleted,
  kStartupFailure,
  kCount
};

inline constexpr const char* StartupStageName(StartupStage stage) noexcept {
  switch (stage) {
    case StartupStage::kProcessStart:
      return "process_start";
    case StartupStage::kSettingsReady:
      return "settings_ready";
    case StartupStage::kWindowCreated:
      return "window_created";
    case StartupStage::kHardwareDiscoveryStarted:
      return "hardware_discovery_started";
    case StartupStage::kHardwareDiscoveryCompleted:
      return "hardware_discovery_completed";
    case StartupStage::kRendererInitStarted:
      return "renderer_init_started";
    case StartupStage::kRendererInitCompleted:
      return "renderer_init_completed";
    case StartupStage::kLauncherInitialized:
      return "launcher_initialized";
    case StartupStage::kAssetsReady:
      return "assets_ready";
    case StartupStage::kFirstFrameSubmitted:
      return "first_frame_submitted";
    case StartupStage::kFirstFramePresented:
      return "first_frame_presented";
    case StartupStage::kWindowRevealed:
      return "window_revealed";
    case StartupStage::kLauncherInteractive:
      return "launcher_interactive";
    case StartupStage::kContentVerificationCompleted:
      return "content_verification_completed";
    case StartupStage::kStartupFailure:
      return "startup_failure";
    case StartupStage::kCount:
      break;
  }
  return "unknown";
}

struct StartupStageRecord {
  bool reached = false;
  int64_t elapsed_ms = 0;
};

class StartupStageTracker {
 public:
  void Start(int64_t now_ns) {
    start_ns_ = now_ns;
    records_ = {};
    last_ok_ = StartupStage::kProcessStart;
    failed_stage_.reset();
    failure_reason_.clear();
    Mark(StartupStage::kProcessStart, now_ns);
  }

  void Mark(StartupStage stage, int64_t now_ns) {
    const size_t idx = static_cast<size_t>(stage);
    if (idx >= records_.size()) {
      return;
    }
    const int64_t elapsed_ms = now_ns >= start_ns_ ? (now_ns - start_ns_) / 1'000'000 : 0;
    records_[idx] = {true, elapsed_ms};
    if (stage != StartupStage::kStartupFailure) {
      last_ok_ = stage;
    }
  }

  void Fail(StartupStage stage, int64_t now_ns, std::string_view reason) {
    failed_stage_ = stage;
    failure_reason_ = std::string(reason);
    Mark(StartupStage::kStartupFailure, now_ns);
  }

  StartupStage last_successful_stage() const { return last_ok_; }
  std::optional<StartupStage> failed_stage() const { return failed_stage_; }
  const std::string& failure_reason() const { return failure_reason_; }
  StartupStageRecord Record(StartupStage stage) const {
    const size_t idx = static_cast<size_t>(stage);
    return idx < records_.size() ? records_[idx] : StartupStageRecord{};
  }

 private:
  int64_t start_ns_ = 0;
  std::array<StartupStageRecord, static_cast<size_t>(StartupStage::kCount)> records_{};
  StartupStage last_ok_ = StartupStage::kProcessStart;
  std::optional<StartupStage> failed_stage_;
  std::string failure_reason_;
};

enum class WindowRevealState : uint32_t {
  kHidden = 0,
  kFirstFrameSubmitted,
  kFirstFramePresented,
  kRevealed,
  kFailed,
  kCancelled,
};

// Keeps the launcher window hidden/cloaked until the first valid frame completes presentation,
// with a bounded safety timeout so the process never stays invisibly stuck.
class WindowRevealController {
 public:
  static constexpr int64_t kRevealSafetyTimeoutNs = 3'000'000'000;  // 3 s

  void Begin(int64_t now_ns) {
    state_ = WindowRevealState::kHidden;
    started_ns_ = now_ns;
    timed_out_ = false;
  }

  void OnFrameSubmitted() {
    if (state_ == WindowRevealState::kHidden) {
      state_ = WindowRevealState::kFirstFrameSubmitted;
    }
  }

  // Returns true on the transition that should reveal the window.
  bool OnFramePresented() {
    if (state_ == WindowRevealState::kHidden || state_ == WindowRevealState::kFirstFrameSubmitted) {
      state_ = WindowRevealState::kFirstFramePresented;
      state_ = WindowRevealState::kRevealed;
      return true;
    }
    return false;
  }

  // Safety fallback: if presentation never completes within timeout, reveal or fail safely.
  bool CheckTimeout(int64_t now_ns) {
    if (state_ == WindowRevealState::kRevealed || state_ == WindowRevealState::kFailed ||
        state_ == WindowRevealState::kCancelled) {
      return false;
    }
    if (now_ns >= started_ns_ && now_ns - started_ns_ >= kRevealSafetyTimeoutNs) {
      timed_out_ = true;
      state_ = WindowRevealState::kRevealed;
      return true;
    }
    return false;
  }

  void OnFailure() { state_ = WindowRevealState::kFailed; }
  void OnCancel() { state_ = WindowRevealState::kCancelled; }

  WindowRevealState state() const { return state_; }
  bool revealed() const { return state_ == WindowRevealState::kRevealed; }
  bool timed_out() const { return timed_out_; }

 private:
  WindowRevealState state_ = WindowRevealState::kHidden;
  int64_t started_ns_ = 0;
  bool timed_out_ = false;
};

}  // namespace iron_man_2
