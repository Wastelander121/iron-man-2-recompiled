#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "background_task.h"
#include "incident_report.h"
#include "my_reports.h"
#include "pending_report.h"
#include "trg/launcher.h"

namespace iron_man_2 {

// The launcher's Bug Report page: report the problem, choose one game log, preview what goes out if wanted, send it.
// Reading logs, filtering, previewing and sending run off the UI thread under this object, which cancels and joins them.
class IncidentPage {
 public:
  struct Places {
    std::filesystem::path logs_dir;
    std::filesystem::path running_log;
    std::filesystem::path user_dir;
    std::vector<std::filesystem::path> install_folders;
  };

  explicit IncidentPage(Places places);
  ~IncidentPage();

  void Draw(trg::Ui& ui, const ReportFacts& facts);
  // Starts a status check of My reports and returns at once.
  void CheckReports(const IncidentServiceConfig& config) { my_reports_.Refresh(config); }
  bool HasReportUpdates() { return my_reports_.HasUpdates(); }

 private:
  struct Built {
    std::shared_ptr<const IncidentPackage> package;
    DumpProblem dump_problem = DumpProblem::kNone;
    bool send_when_built = false;
    ReportFacts facts;
  };
  struct Delivered {
    IncidentReceipt receipt;
    std::shared_ptr<const IncidentPackage> package;
  };
  // Bytes of the crash dump the service holds; written by the sending thread, read by the page.
  struct Progress {
    std::atomic<uint64_t> sent{0};
    std::atomic<uint64_t> total{0};
  };

  void StartFindingLogs();
  void Collect();
  void ForgetPreview();
  bool AcceptDraft();
  void StartBuilding(const ReportFacts& facts, bool send_when_built);
  void StartSending(std::shared_ptr<const IncidentPackage> package);
  void TogglePreview(const ReportFacts& facts);
  void Send(const ReportFacts& facts);
  void RetryCrashDump();
  void CancelSending();
  void ResumePending();
  void DiscardPending();
  void DrawPending(trg::Ui& ui);
  bool Busy() const { return sending_.Active() || dumping_.Active(); }
  void DrawDescription(trg::Ui& ui, bool busy);
  void DrawLogs(trg::Ui& ui, bool busy);
  void DrawCrashReport(trg::Ui& ui, bool busy);
  void DrawPreview(trg::Ui& ui, const ReportFacts& facts, bool busy);
  void DrawSend(trg::Ui& ui, const ReportFacts& facts, bool busy);
  void DrawResult(trg::Ui& ui);
  void DrawProgress(trg::Ui& ui);

  Places places_;
  char description_[kMostDescriptionCharacters * 4 + 1] = {};
  std::vector<GameLog> logs_;
  bool logs_found_ = false;
  size_t selected_ = 0;
  bool attach_crash_dump_ = false;
  DraftProblem problem_ = DraftProblem::kNone;
  double problem_time_ = 0.0;
  bool bring_problem_into_view_ = false;
  std::shared_ptr<const IncidentPackage> previewed_;
  // The package of a send that did not finish, kept so that sending again is the same report.
  std::shared_ptr<const IncidentPackage> unfinished_;
  std::string preview_text_;
  ReportFacts previewed_facts_;
  DumpProblem dump_problem_ = DumpProblem::kNone;
  bool log_failed_ = false;
  std::optional<IncidentReceipt> result_;
  std::shared_ptr<const IncidentPackage> sent_package_;
  bool bring_result_into_view_ = false;
  bool sent_report_remembered_ = true;
  bool dump_retried_ = false;
  std::shared_ptr<Progress> progress_ = std::make_shared<Progress>();
  bool focus_description_ = false;
  bool scroll_to_top_ = false;
  MyReports my_reports_;
  int last_drawn_frame_ = -2;
  PendingReportStore pending_store_;
  // A send that may not have finished, found on disk or left by this session; resuming it is the player's choice.
  std::optional<PendingReport> pending_;
  // The service accepts something other than what was previewed: the next send needs a new preview first.
  bool reconfirm_ = false;

  // Declared last: destroyed first, so no task outlives what it reads.
  BackgroundTask<std::vector<GameLog>> finding_;
  BackgroundTask<Built> building_;
  BackgroundTask<Delivered> sending_;
  BackgroundTask<DumpUpload> dumping_;
};

}  // namespace iron_man_2
