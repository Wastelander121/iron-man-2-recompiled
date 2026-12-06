#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "background_task.h"
#include "incident_report.h"
#include "report_history.h"
#include "trg/launcher.h"

namespace iron_man_2 {

// The Bug Report page's My reports section. Status checks run off the UI thread and never hold the launcher up.
class MyReports {
 public:
  explicit MyReports(std::filesystem::path history_file);

  void Draw(trg::Ui& ui, const ReportFacts& facts);
  // Asks for the newest statuses unless a check is running. A failed check keeps the last known statuses.
  void Refresh(const IncidentServiceConfig& config, bool asked_by_player = false);
  // The same, unless a check ran moments ago.
  void RefreshIfStale(const IncidentServiceConfig& config);
  // False when the report could not be added to the saved history; the report itself was sent.
  bool Remember(const IncidentPackage& package, const IncidentReceipt& receipt);
  bool HasUpdates();
  // An unseen developer message, which the page shows before a plain status change.
  bool HasNewReply();
  // Opens the report the page notice is about: a reply first, then the most recently updated.
  void ShowUpdate();
  void BringIntoView() { bring_into_view_ = true; }
  // The player answered "No, still happening" and asked for a new report: true once, so the page can take them to its form.
  bool TakeNewReportRequest() { return std::exchange(new_report_requested_, false); }
  // Cancels what runs and waits for it; nothing started here runs after this returns.
  void Stop();

 private:
  struct StatusResult {
    std::optional<std::vector<ReportStatus>> statuses;
    std::vector<std::string> asked;
  };
  struct SentResult {
    std::string ticket;
    std::optional<IncidentPackage> package;
  };
  struct FeedbackResult {
    std::string ticket;
    int64_t revision = 0;
    TestResult result = TestResult::kFixed;
    FeedbackReceipt receipt;
  };

  void Collect();
  void SaveHistory();
  void Open(const std::string& ticket);
  void Collapse();
  void ForgetSentReport();
  void ReadSentReport(const TrackedReport& report, const IncidentServiceConfig& config);
  void AnswerTest(const TrackedReport& report, TestResult result, const ReportFacts& facts);
  void DrawFeedback(trg::Ui& ui, const TrackedReport& report, const ReportFacts& facts);
  void DrawHeader(trg::Ui& ui);
  void DrawReports(trg::Ui& ui, const ReportFacts& facts);
  void DrawRow(trg::Ui& ui, const TrackedReport& report, size_t index, std::string& toggled);
  void DrawExpanded(trg::Ui& ui, const TrackedReport& report, size_t index, std::string& toggled, std::string& removed,
                    const ReportFacts& facts);
  void DrawActions(trg::Ui& ui, const TrackedReport& report, std::string& removed);
  void DrawSentReport(trg::Ui& ui);
  bool ConfirmRemoval(trg::Ui& ui);

  ReportHistory history_;
  BackgroundTask<StatusResult> check_;
  BackgroundTask<SentResult> reading_;
  BackgroundTask<FeedbackResult> answering_;
  std::string feedback_ticket_;
  const char* feedback_note_ = nullptr;
  bool new_report_requested_ = false;
  bool refresh_pending_ = false;
  std::optional<std::chrono::steady_clock::time_point> last_check_;
  bool asked_by_player_ = false;
  bool check_failed_ = false;
  bool bring_into_view_ = false;
  bool bring_detail_into_view_ = false;
  std::string open_ticket_;
  // The report whose toggle keeps the keyboard focus once it is redrawn.
  std::string focus_ticket_;
  // The open report whose developer message was unseen when it was opened; labelled "New reply" until it closes.
  std::string fresh_reply_;
  std::string sent_ticket_;
  std::string sent_text_;
  bool sent_unavailable_ = false;
};

}  // namespace iron_man_2
