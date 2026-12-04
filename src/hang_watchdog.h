#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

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

// Appends one delimited report with the stack of every other thread to `log_file`. Windows only.
bool WriteHangReport(const std::filesystem::path& log_file, const char* reason, std::vector<std::string> state,
                     const std::string& runtime_fingerprint);

// Watches the window and the guest frames until the window goes away. Windows only.
void StartHangWatchdog(void* native_window, std::string runtime_fingerprint);

}  // namespace iron_man_2
