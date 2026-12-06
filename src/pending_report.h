// The report being sent, kept on disk so that a launcher that closes before the service's answer arrives can send the same
// report again, never a second one. The crash dump itself is not copied: only its identity is kept.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace iron_man_2 {

inline constexpr char kPendingReportFile[] = "bug_report_pending.json";

struct PendingReport {
  std::string request_id;
  // The approved payload: every field of the package, with the log already privacy-filtered.
  std::vector<std::pair<std::string, std::string>> fields;
  // What the service announced when the player previewed the report.
  int schema = 2;
  bool dump_capable = true;
  bool idempotent = true;
  bool negotiated = false;
  std::string log_path;
  bool has_dump = false;
  std::string dump_path;
  std::string dump_file;
  uint64_t dump_bytes = 0;
  std::string dump_sha256;
  // Set once the service accepted the report. The receipt proves ownership of it and is never logged.
  std::string ticket;
  std::string receipt;
  int64_t submitted_at = 0;

  bool Filed() const { return !ticket.empty(); }
};

class PendingReportStore {
 public:
  explicit PendingReportStore(std::filesystem::path file) : file_(std::move(file)) {}

  // nullopt when there is none. A damaged or implausible file is set aside, not overwritten.
  std::optional<PendingReport> Load() const;
  bool Save(const PendingReport& pending) const;
  // Removes only this store's own file.
  void Clear() const;

 private:
  std::filesystem::path file_;
};

}  // namespace iron_man_2
