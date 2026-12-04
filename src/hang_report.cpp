#include "hang_report.h"

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace iron_man_2 {

std::string FormatHangReport(const HangReport& report) {
  std::ostringstream out;
  out << kHangReportBegin << "\n";
  out << "Timestamp: " << report.timestamp << "\n";
  out << "Reason: " << report.reason << "\n";
  out << "Guest frames: " << report.guest_frames << "\n";
  out << "Uptime: " << report.uptime_ms << " ms\n";
  out << "Session ID: " << report.session_id << "\n";
  out << "Runtime fingerprint: " << report.runtime_fingerprint << "\n";
  out << "Startup phase: " << report.startup_phase << "\n";
  out << "Last transition: " << report.last_transition << "\n";
  out << "State:\n";
  for (const auto& line : report.state) {
    out << "  " << line << "\n";
  }
  out << "Threads (" << report.threads.size() << "):\n";
  for (const auto& thread : report.threads) {
    out << "  Thread " << thread.id << " (" << thread.name << "):\n";
    for (const auto& frame : thread.frames) {
      out << "    " << frame << "\n";
    }
    if (thread.truncated) {
      out << "    [truncated]\n";
    }
  }
  out << "Dump files:\n";
  for (const auto& dump : report.dump_files) {
    out << "  " << dump << "\n";
  }
  out << "Outcome: " << report.outcome << "\n";
  out << kHangReportEnd << "\n";
  return out.str();
}

std::string ExtractHangBlocks(std::string_view log_text, size_t max_blocks, size_t max_bytes) {
  if (log_text.empty() || max_blocks == 0) {
    return "";
  }
  
  std::vector<std::string_view> blocks;
  const std::string_view begin_marker = kHangReportBegin;
  const std::string_view end_marker = kHangReportEnd;
  
  size_t pos = 0;
  while (pos < log_text.size() && blocks.size() < max_blocks) {
    size_t begin_pos = log_text.find(begin_marker, pos);
    if (begin_pos == std::string_view::npos) {
      break;
    }
    size_t end_pos = log_text.find(end_marker, begin_pos);
    if (end_pos == std::string_view::npos) {
      break;
    }
    end_pos += end_marker.size();
    if (end_pos > log_text.size()) {
      end_pos = log_text.size();
    }
    blocks.push_back(log_text.substr(begin_pos, end_pos - begin_pos));
    pos = end_pos;
  }
  
  if (blocks.empty()) {
    return "";
  }
  
  std::string result;
  for (size_t i = 0; i < blocks.size(); ++i) {
    if (result.size() + blocks[i].size() > max_bytes && i > 0) {
      break;
    }
    result += blocks[i];
    if (i + 1 < blocks.size()) {
      result += "\n";
    }
  }
  
  return result;
}

bool AppendToLogFile(const std::filesystem::path& file, std::string_view text) {
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  if (ec) {
    return false;
  }
  
  std::ofstream out(file, std::ios::binary | std::ios::app);
  if (!out) {
    return false;
  }
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  return !out.fail();
}

}  // namespace iron_man_2