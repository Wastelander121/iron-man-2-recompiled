#include "lifecycle.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace iron_man_2 {
namespace {

int ExitSeverity(ExitClassification classification) noexcept {
  if (classification == ExitClassification::kUnhandledNativeException) {
    return 4;
  }
  if (classification == ExitClassification::kTerminalGpuFailure ||
      classification == ExitClassification::kTerminalRuntimeFailure) {
    return 3;
  }
  if (IsFailureExit(classification)) {
    return 2;
  }
  return classification == ExitClassification::kUnknown ? 0 : 1;
}

}  // namespace

const char* StartupPhaseName(StartupPhase phase) noexcept {
  switch (phase) {
    case StartupPhase::kProcessInit:
      return "ProcessInit";
    case StartupPhase::kPathConfig:
      return "PathConfig";
    case StartupPhase::kLoggingInit:
      return "LoggingInit";
    case StartupPhase::kSettingsLoad:
      return "SettingsLoad";
    case StartupPhase::kGameDataValidation:
      return "GameDataValidation";
    case StartupPhase::kGuestSelection:
      return "GuestSelection";
    case StartupPhase::kRuntimeFingerprintCheck:
      return "RuntimeFingerprintCheck";
    case StartupPhase::kGraphicsInit:
      return "GraphicsInit";
    case StartupPhase::kAudioInit:
      return "AudioInit";
    case StartupPhase::kLauncherUi:
      return "LauncherUi";
    case StartupPhase::kRuntimeSetup:
      return "RuntimeSetup";
    case StartupPhase::kGuestExecution:
      return "GuestExecution";
    case StartupPhase::kRunning:
      return "Running";
    case StartupPhase::kShutdown:
      return "Shutdown";
  }
  return "Unknown";
}

const char* ExitClassificationName(ExitClassification classification) noexcept {
  switch (classification) {
    case ExitClassification::kUnknown:
      return "Unknown";
    case ExitClassification::kLauncherQuit:
      return "LauncherQuit";
    case ExitClassification::kInGameQuit:
      return "InGameQuit";
    case ExitClassification::kWindowClose:
      return "WindowClose";
    case ExitClassification::kNormalGuestExit:
      return "NormalGuestExit";
    case ExitClassification::kSettingsRelaunch:
      return "SettingsRelaunch";
    case ExitClassification::kGuestBuildSwitch:
      return "GuestBuildSwitch";
    case ExitClassification::kUpdaterRestart:
      return "UpdaterRestart";
    case ExitClassification::kHandledStartupFailure:
      return "HandledStartupFailure";
    case ExitClassification::kTerminalRuntimeFailure:
      return "TerminalRuntimeFailure";
    case ExitClassification::kTerminalGpuFailure:
      return "TerminalGpuFailure";
    case ExitClassification::kUnhandledNativeException:
      return "UnhandledNativeException";
    case ExitClassification::kUnexpectedTermination:
      return "UnexpectedTermination";
  }
  return "Unknown";
}

bool IsNormalExit(ExitClassification classification) noexcept {
  return classification == ExitClassification::kLauncherQuit ||
         classification == ExitClassification::kInGameQuit ||
         classification == ExitClassification::kWindowClose ||
         classification == ExitClassification::kNormalGuestExit ||
         classification == ExitClassification::kSettingsRelaunch ||
         classification == ExitClassification::kGuestBuildSwitch ||
         classification == ExitClassification::kUpdaterRestart;
}

bool IsFailureExit(ExitClassification classification) noexcept {
  return classification == ExitClassification::kHandledStartupFailure ||
         classification == ExitClassification::kTerminalRuntimeFailure ||
         classification == ExitClassification::kTerminalGpuFailure ||
         classification == ExitClassification::kUnhandledNativeException ||
         classification == ExitClassification::kUnexpectedTermination;
}

bool ShouldPreserveSessionLog(ExitClassification classification, bool detailed_logging,
                              bool has_crash_report, bool handed_off) noexcept {
  if (detailed_logging) {
    return true;
  }
  if (handed_off) {
    return true;
  }
  if (has_crash_report) {
    return true;
  }
  if (IsFailureExit(classification)) {
    return true;
  }
  if (classification == ExitClassification::kUnknown) {
    return true;
  }
  return false;
}

bool ShouldWriteMinidump(ExitClassification classification) noexcept {
  return classification == ExitClassification::kUnhandledNativeException;
}

void LifecycleTracker::CopyFixed(char* dst, size_t dst_size, std::string_view src) noexcept {
  if (!dst || dst_size == 0) {
    return;
  }
  size_t i = 0;
  for (; i + 1 < dst_size && i < src.size(); ++i) {
    dst[i] = src[i];
  }
  dst[i] = '\0';
}

void LifecycleTracker::Reset() noexcept {
  phase_.store(StartupPhase::kProcessInit, std::memory_order_release);
  exit_.store(ExitClassification::kUnknown, std::memory_order_release);
  failure_summary_set_.store(false, std::memory_order_release);
  last_transition_[0] = '\0';
  failure_summary_[0] = '\0';
}

void LifecycleTracker::SetStartupPhase(StartupPhase phase) noexcept {
  phase_.store(phase, std::memory_order_release);
}

StartupPhase LifecycleTracker::startup_phase() const noexcept {
  return phase_.load(std::memory_order_acquire);
}

void LifecycleTracker::RecordSubsystemTransition(const char* transition) noexcept {
  CopyFixed(last_transition_, sizeof(last_transition_), transition ? transition : "");
}

const char* LifecycleTracker::last_transition() const noexcept {
  return last_transition_[0] ? last_transition_ : nullptr;
}

bool LifecycleTracker::RecordExit(ExitClassification classification) noexcept {
  ExitClassification current = exit_.load(std::memory_order_acquire);
  while (ExitSeverity(classification) > ExitSeverity(current)) {
    if (exit_.compare_exchange_weak(current, classification, std::memory_order_acq_rel, std::memory_order_acquire)) {
      return true;
    }
  }
  return false;
}

ExitClassification LifecycleTracker::exit_classification() const noexcept {
  return exit_.load(std::memory_order_acquire);
}

void LifecycleTracker::RecordStartupFailure(StartupPhase phase, std::string_view reason) noexcept {
  RecordExit(ExitClassification::kHandledStartupFailure);
  if (!failure_summary_set_.exchange(true, std::memory_order_acq_rel)) {
    SetStartupPhase(phase);
    char buffer[256];
    const char* phase_name = StartupPhaseName(phase);
    snprintf(buffer, sizeof(buffer), "Startup failure at %s: %.*s",
              phase_name, static_cast<int>(reason.size()), reason.data());
    CopyFixed(failure_summary_, sizeof(failure_summary_), buffer);
  }
}

const char* LifecycleTracker::failure_summary() const noexcept {
  return failure_summary_[0] ? failure_summary_ : nullptr;
}

LifecycleTracker& GlobalLifecycle() noexcept {
  static LifecycleTracker instance;
  return instance;
}

}  // namespace iron_man_2