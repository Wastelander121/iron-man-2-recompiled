// The Bug Report page's work without a window: the logs it offers, the report it builds and the sending of it.
//
// A report is built into an IncidentPackage, whether or not the player previews it. The preview and the request both read
// that package's fields, so what the player can read is what goes out.
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "background_task.h"
#include "incident_dump.h"
#include "log_scrubber.h"
#include "pending_report.h"
#include "report_history.h"

namespace iron_man_2 {

inline constexpr size_t kMostGameLogs = 5;
inline constexpr size_t kFewestDescriptionCharacters = 10;
inline constexpr size_t kMostDescriptionCharacters = 500;
// Twice the largest log of a long support session. A log with 64 KiB of line breaks still fits the service's frame once
// JSON has escaped them (server/iron-man-2-bug-reports/src/incidents.js).
inline constexpr size_t kMostLogBytes = 64 * 1024;

// How far a session got: kGameStarted left the launcher for the game, kGameplay reached the game's own code.
enum class LogActivity { kLauncher, kGameStarted, kGameplay };

// kNone is a session that started the game without reaching its own code.
enum class LogRole { kNone, kCurrentLauncher, kCurrentGameplay, kLastGameplay, kOtherGameplay, kOtherLauncher };

struct GameLog {
  std::filesystem::path path;
  std::string name;
  std::time_t written = 0;
  uintmax_t bytes = 0;
  LogActivity activity = LogActivity::kLauncher;
  LogRole role = LogRole::kNone;
};

// The logs in `folder`: `running_log` (this launcher's own session) first, then newest first. Left out: other files and
// sessions that closed in the launcher without starting the game.
std::vector<GameLog> FindGameLogs(const std::filesystem::path& folder, const std::filesystem::path& running_log,
                                  size_t most = kMostGameLogs);

// The log a report is most likely about: the newest that started the game, not this launcher's own session.
size_t DefaultGameLog(const std::vector<GameLog>& logs);

// English, for Tr; nullptr for kNone.
const char* LogRoleText(LogRole role);
const char* PreviewButtonText(bool preview_open);

// "Nov 5, 2026 03:51", or "05/11/2026 03:51" in Portuguese; local time.
std::string LogDateText(std::time_t written, bool portuguese);
// "184 KB", "1.2 MB".
std::string LogSizeText(uintmax_t bytes);

// The bytes of `text` that hold its first `most` UTF-8 characters.
size_t BytesOfCharacters(std::string_view text, size_t most);
size_t CountCharacters(std::string_view text);

enum class DraftProblem { kNone, kDescriptionTooShort, kNoLog };
// Spaces around the description do not count toward its length.
DraftProblem CheckDraft(std::string_view description, bool has_log);

// The fields of the installed game and this PC that go with every report.
struct ReportFacts {
  std::string launcher_version;
  std::string guest;
  std::string platform;
  std::string operating_system;
  std::string runtime;
  // Known only for a game that was identified: empty otherwise, never guessed.
  std::string title_id;
  std::string media_id;
  std::string game_build;
  std::string xex_sha256;

  bool operator==(const ReportFacts&) const = default;
};

// "Windows 11 (build 26200)", "Ubuntu 24.04 LTS".
std::string OperatingSystemText();

// What the service said it can do in its answer to `hello`. A launcher sends only what the service announced.
struct ServiceCapabilities {
  bool bug_reports = false;
  int schema = 1;
  bool feedback = false;
  bool dump = false;
  bool idempotent = false;
  size_t chunk_bytes = kCrashDumpChunkBytes;
};

// The wire this launcher speaks, for a service that announced everything.
ServiceCapabilities CurrentCapabilities();

struct IncidentField {
  std::string_view key;    // the request's member
  std::string_view label;  // English; the preview translates it
  std::string value;
};

struct IncidentPackage {
  std::vector<IncidentField> fields;
  // The retry key of this report: a send that is repeated with the same package returns the same report.
  std::string request_id;
  // Set only when the player asked for it and the dump passed its checks.
  std::optional<CrashDump> dump;
  // The log the report was made from, for the checks that run again before the dump is sent.
  std::filesystem::path log_path;
  // What the service accepts, as announced when the report was previewed. The preview and the request show only that.
  ServiceCapabilities service = CurrentCapabilities();
  // False when the service could not be asked: the preview then shows everything this launcher can send, and sending
  // asks again.
  bool negotiated = false;
  const std::string& Value(std::string_view key) const;
};

// The end of `text`, at most `most` bytes, starting on a whole line.
std::string LastBytes(std::string_view text, size_t most);

// Scrubs the log's text and bounds it. nullopt when the log cannot be read or holds nothing, or when the scrubbed
// description is shorter than the minimum. With `attach_crash_dump`, the dump of the log's own session is checked and
// attached; `dump_problem` says why it was not.
// `service` is what the service announced; without it the package assumes everything this launcher can send.
std::optional<IncidentPackage> BuildIncidentPackage(std::string_view description, const GameLog& log, const ReportFacts& facts,
                                                    const PrivateFacts& private_facts, bool attach_crash_dump = false,
                                                    DumpProblem* dump_problem = nullptr, const ServiceCapabilities* service = nullptr);

// True when both services take the same fields and the same crash report, so a preview made under one is exact under the other.
bool SameReportContent(const IncidentPackage& package, const ServiceCapabilities& a, const ServiceCapabilities& b);

std::string IncidentPreviewText(const IncidentPackage& package);
// The `incident.file` members, with the comma that joins them to the request's op and seq. Members the service did not
// announce are left out.
std::string IncidentRequestFields(const IncidentPackage& package, const ServiceCapabilities& service = CurrentCapabilities());
// The exact WebSocket messages used in production; tests parse these same strings.
std::string IncidentFileMessage(int seq, const IncidentPackage& package, const ServiceCapabilities& service = CurrentCapabilities());
std::string IncidentStatusMessage(int seq, const std::vector<TrackedReport>& reports);
std::string IncidentReadMessage(int seq, const TrackedReport& report);

enum class IncidentOutcome { kSent, kRecentLimit, kDailyLimit, kUnreachable, kRefused, kNotSupported, kServiceError, kCancelled };

// What the service's answer means for the page.
IncidentOutcome IncidentOutcomeOf(const std::string& code);

// English, for Tr; nullptr unless `outcome` is one of the two limits.
const char* IncidentLimitTitle(IncidentOutcome outcome);

// What became of the crash dump of a sent report.
enum class DumpUpload { kNotRequested, kStored, kFailed, kCancelled, kChanged, kNotSupported };

struct IncidentReceipt {
  IncidentOutcome outcome = IncidentOutcome::kServiceError;
  std::string ticket;
  // Proves ownership of this one report. Never logged.
  std::string credential;
  int64_t submitted_at = 0;
  DumpUpload dump = DumpUpload::kNotRequested;
  // The service answered a repeated request with the report it already held.
  bool replayed = false;
  // The service accepts something other than what the player previewed; nothing was sent.
  bool capabilities_changed = false;
};

bool IsIncidentTicket(std::string_view text);
bool IsIncidentReceipt(std::string_view text);

// What My reports keeps of a sent report.
TrackedReport TrackedReportOf(const IncidentPackage& package, const IncidentReceipt& receipt);

// The newest reports in `reports` as the `incident.status` members, with the comma that joins them to op and seq.
std::string IncidentStatusRequest(const std::vector<TrackedReport>& reports);
// The `incident.read` members, with the comma that joins them to op and seq.
std::string IncidentReadRequest(const TrackedReport& report);
std::vector<ReportStatus> ReadReportStatuses(std::string_view answer);
// The stored report as the same fields a preview shows.
IncidentPackage SentReportOf(std::string_view report_json);

inline constexpr char kIncidentOperation[] = "incident.file";
inline constexpr char kIncidentStatusOperation[] = "incident.status";
inline constexpr char kIncidentReadOperation[] = "incident.read";
inline constexpr char kIncidentFeedbackOperation[] = "incident.feedback";
inline constexpr char kIncidentDumpOperation[] = "incident.dump";
inline constexpr char kIncidentDumpEndOperation[] = "incident.dump_end";

struct IncidentServiceConfig {
  std::string url;
  std::function<void(const std::string&)> log;  // never receives a receipt, token or report text
};

// How a network call is stopped and watched. All of it is optional.
struct IncidentCallOptions {
  CancelToken* cancel = nullptr;
  // Bytes of the crash dump the service holds, of its total; called from the sending thread.
  std::function<void(uint64_t, uint64_t)> progress;
  // Called from the sending thread as soon as the service accepted the report, before its crash report is sent. Receives
  // the report id, the private receipt and the time the service gave.
  std::function<void(const std::string&, const std::string&, int64_t)> on_filed;
};

IncidentServiceConfig ConfiguredIncidentService();

// wss:// to a host name, or ws:// to this PC; nothing else. No credentials, query or fragment in the address.
bool IsSecureReportServiceUrl(std::string_view url);

// Asks the service what it takes, sending no report. nullopt when it cannot be reached or takes no reports. Blocks.
std::optional<ServiceCapabilities> ProbeServiceCapabilities(const IncidentServiceConfig& config, const std::filesystem::path& user_dir,
                                                            const IncidentCallOptions& options = {});

// What the page keeps of an unfinished send, and the package it was made from.
PendingReport PendingOf(const IncidentPackage& package);
std::optional<IncidentPackage> PackageOf(const PendingReport& pending);
bool IsReportFieldKey(std::string_view key);
// Signs in without showing the player online, sends the package and closes. Blocks: run it off the UI thread. Online Play
// does not have to be on, and the online identity is made if this PC has none.
IncidentReceipt FileIncident(const IncidentServiceConfig& config, const std::filesystem::path& user_dir,
                             const IncidentPackage& package, const IncidentCallOptions& options = {});

// Sends the crash dump of an already sent report: the same report, never a second one. Resumes from what the service holds.
DumpUpload SendCrashDump(const IncidentServiceConfig& config, const std::filesystem::path& user_dir, const IncidentPackage& package,
                         const TrackedReport& report, const IncidentCallOptions& options = {});

// FileIncident with the unfinished send kept in `store`: written before the first connection and again once the service
// accepted the report, and removed once nothing is left to resume. A report whose answer was lost is therefore sent again
// with the same request_id and fields, never as a second report.
IncidentReceipt FileIncidentDurably(const IncidentServiceConfig& config, const std::filesystem::path& user_dir,
                                    const PendingReportStore& store, const IncidentPackage& package,
                                    const IncidentCallOptions& options = {});
// SendCrashDump for a report that is already filed, removing the pending state once the crash report can no longer be resumed.
DumpUpload SendCrashDumpDurably(const IncidentServiceConfig& config, const std::filesystem::path& user_dir,
                                const PendingReportStore& store, const IncidentPackage& package, const TrackedReport& report,
                                const IncidentCallOptions& options = {});

enum class FeedbackOutcome { kRecorded, kStale, kAlreadyAnswered, kNotFound, kUnreachable, kNotSupported, kServiceError };
enum class TestResult { kFixed, kNotFixed };

struct FeedbackReceipt {
  FeedbackOutcome outcome = FeedbackOutcome::kServiceError;
  // What the service now holds for the request: "fixed" or "not_fixed".
  std::string test_feedback;
};

const char* TestResultName(TestResult result);
FeedbackOutcome FeedbackOutcomeOf(const std::string& code);
// The `incident.feedback` message. Only the receipt, the request revision, the result and two facts about this PC go out.
std::string IncidentFeedbackMessage(int seq, const TrackedReport& report, TestResult result, const ReportFacts& facts);
// Answers the open test request of `report` (its revision is the report's status time). Blocks.
FeedbackReceipt SendTestFeedback(const IncidentServiceConfig& config, const TrackedReport& report, TestResult result,
                                 const ReportFacts& facts, const IncidentCallOptions& options = {});

// Both block, take no account and need no Online Play: the receipts are the only proof sent. nullopt when the service could
// not answer, or for FetchSentReport when it no longer has the report. An answer to FetchReportStatuses leaves out each
// report whose receipt the service does not know, which is how a report deleted there shows.
std::optional<std::vector<ReportStatus>> FetchReportStatuses(const IncidentServiceConfig& config,
                                                             const std::vector<TrackedReport>& reports,
                                                             const IncidentCallOptions& options = {});
std::optional<IncidentPackage> FetchSentReport(const IncidentServiceConfig& config, const TrackedReport& report,
                                               const IncidentCallOptions& options = {});


}  // namespace iron_man_2
