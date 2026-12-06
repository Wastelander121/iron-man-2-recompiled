// My reports: the reports this PC sent, kept in the user folder. This file is the only link between a player and their
// reports; the online service holds no list of them. Each entry's receipt proves ownership of that one report.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace iron_man_2 {

inline constexpr size_t kMostTrackedReports = 30;
inline constexpr char kReportHistoryFile[] = "bug_reports.json";

struct ReportStatus {
  std::string ticket;
  std::string status;
  int64_t updated_at = 0;
  std::string fixed_version;
  std::string player_message;
  // When the message last changed; 0 from a service that does not say.
  int64_t message_updated_at = 0;
  // The answer to an open test request: "pending", "fixed" or "not_fixed"; empty when no test is asked for.
  std::string test_feedback;
};

struct TrackedReport {
  std::string ticket;
  std::string receipt;
  int64_t submitted_at = 0;
  std::string description;
  std::string log_file;
  std::string launcher_version;
  std::string guest;
  std::string platform;
  std::string operating_system;
  std::string status = "new";
  int64_t status_updated_at = 0;
  std::string fixed_version;
  std::string player_message;
  int64_t message_updated_at = 0;
  // "", "pending", "fixed" or "not_fixed", for the request made at status_updated_at.
  std::string test_feedback;
  bool unseen = false;
  // The developer message appeared or changed and the report has not been opened since.
  bool message_unseen = false;
  // The service answered a check without this report, so it was deleted there. Its last known state stays.
  bool unavailable = false;
};

// English, for Tr; nullptr for a status this launcher does not know.
const char* ReportStatusText(std::string_view status);
// A test is asked for and the player has not answered it.
bool AwaitsTestAnswer(const TrackedReport& report);
// "Investigating", or "Fixed in version 0.9.3"; translated.
std::string ReportStatusLine(const TrackedReport& report);
// The start of the description on one line.
std::string ReportPreview(std::string_view description);

// Writes `text` to a new file and moves it over `file`, owner-only, so an interrupted write leaves what was there.
bool WriteFileAtomically(const std::filesystem::path& file, const std::string& text);

class ReportHistory {
 public:
  explicit ReportHistory(std::filesystem::path file) : file_(std::move(file)) {}

  // A damaged file is set aside, not overwritten, and the history starts empty.
  void Load();
  // Written to a new file and moved into place, so an interrupted save leaves the previous history.
  bool Save() const;

  const std::vector<TrackedReport>& reports() const { return reports_; }
  bool Contains(std::string_view ticket) const;
  bool HasUnseen() const;
  bool HasUnseenMessage() const;
  // The report to show first: one with an unseen developer message before one with only a status change, the most
  // recently updated first. Empty when nothing is unseen.
  std::string NextUnseen() const;

  // The history changes in memory even when saving fails; false says it was not saved.
  bool Add(TrackedReport report);
  // Newer facts for the reports held here; a difference marks the report unseen, and a new or changed developer message
  // also marks its message unseen. A report in `asked` that the answer leaves out is marked unavailable, once. False when
  // nothing changed.
  bool Apply(const std::vector<ReportStatus>& statuses, const std::vector<std::string>& asked = {});
  bool MarkSeen(std::string_view ticket);
  // Records the player's own answer to the test request made at `revision`; false when that request is no longer the open one.
  bool ApplyAnswer(std::string_view ticket, int64_t revision, std::string_view result);
  bool Remove(std::string_view ticket);

 private:
  std::filesystem::path file_;
  std::vector<TrackedReport> reports_;
};

}  // namespace iron_man_2
