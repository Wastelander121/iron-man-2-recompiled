#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "hang_report.h"

namespace iron_man_2 {

struct HangSample {
  bool window_answers = true;
  bool foreground = true;
  bool iconic = false;
  uint64_t guest_frames = 0;
};

struct HangVerdict {
  bool window_hung = false;
  bool frames_stalled = false;
};

// Decides when a freeze is worth a report, without needing a window.
class HangMonitor {
 public:
  static constexpr std::chrono::seconds kFrameStall{10};
  static constexpr int kMaxReports = 3;

  HangVerdict Update(const HangSample& sample, std::chrono::steady_clock::time_point now);
  bool Exhausted() const { return window_reports_ >= kMaxReports && stall_reports_ >= kMaxReports; }

 private:
  int window_reports_ = 0;
  int stall_reports_ = 0;
  bool window_hung_ = false;
  bool frames_stalled_ = false;
  uint64_t last_frames_ = UINT64_MAX;
  std::chrono::steady_clock::time_point frames_changed_{};
};

void NoteGuestFrame();
uint64_t GuestFrameCount();

inline constexpr size_t kMaxHangThreads = 256;
inline constexpr size_t kMaxHangWaitText = 64;

// Describes the threads of a /proc/<pid>/task folder; a thread that cannot be read is reported with less detail.
std::vector<HangThreadReport> DescribeTaskDirectory(const std::filesystem::path& tasks, uint32_t self_id,
                                                    size_t max_threads = kMaxHangThreads);

// Appends one delimited report of every other thread to `log_file`: its stack on Windows, its name and kernel wait state
// on Linux.
bool WriteHangReport(const std::filesystem::path& log_file, const char* reason, std::vector<std::string> state,
                     const std::string& runtime_fingerprint);

struct HangWindowState {
  bool focused = true;
  bool minimized = false;
};
// Called from the watchdog thread, so it must only read thread-safe state.
using HangWindowStateFn = HangWindowState (*)();

inline HangSample SampleFromWindowState(const HangWindowState& window, uint64_t guest_frames) {
  HangSample sample;
  sample.foreground = window.focused;
  sample.iconic = window.minimized;
  sample.guest_frames = guest_frames;
  return sample;
}

// Windows watches the window and the guest frames until the window goes away; Linux watches the guest frames through
// `window_state` for the life of the process.
void StartHangWatchdog(void* native_window, std::string runtime_fingerprint, HangWindowStateFn window_state = nullptr);

}  // namespace iron_man_2
