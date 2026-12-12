// Bug Report client tests: the package a report is built into, the privacy filter, crash dump discovery, My reports, task
// ownership, and the whole exchange with the report service. The service tests need a service on the loopback interface;
// tools/test.ps1 starts the Worker's own protocol code under Node for them and sets IM2_TEST_REPORT_SERVICE.
// Run: iron_man_2_bug_report_feedback_tests

#include "test_loopback.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "background_task.h"
#include "build_diagnostics.h"
#include "incident_dump.h"
#include "incident_report.h"
#include "log_scrubber.h"
#include "online/websocket.h"
#include "pending_report.h"
#include "report_history.h"
#include "test_isolation.h"
#include "updater/json.h"

namespace {

using namespace iron_man_2;
namespace fs = std::filesystem;
namespace json = trg::update::json;

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

test_isolation::TestSandbox g_sandbox;

constexpr char kSession[] = "20261206-aaaa1111";
constexpr char kReceiptA[] = "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90";
constexpr char kSha[] = "EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C";

fs::path TempDir(const char* name) { return g_sandbox.NewDir(name); }

void Put(const fs::path& file, const std::string& text) { CHECK(g_sandbox.Write(file, text)); }

std::string ReadAll(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

void PutU32(std::string& bytes, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) bytes[at + size_t(i)] = char((value >> (8 * i)) & 0xFF);
}

// A minidump the runtime's writer could have made: header, one comment stream that names the session, then filler.
std::string SyntheticDump(const std::string& session, size_t size = 3000, uint32_t seed = 11) {
  std::string comment = "session=" + session + " | build=test | log=C:/Logs/iron_man_2_003.log";
  std::string bytes(size, '\0');
  uint32_t state = seed;
  for (char& c : bytes) {
    state = state * 1103515245u + 12345u;
    c = char(state >> 16);
  }
  bytes.replace(0, 4, "MDMP");
  PutU32(bytes, 4, 0xA793);
  PutU32(bytes, 8, 1);
  PutU32(bytes, 12, 32);
  PutU32(bytes, 32, 10);
  PutU32(bytes, 36, uint32_t(comment.size()));
  PutU32(bytes, 40, 44);
  bytes.replace(44, comment.size(), comment);
  return bytes;
}

std::string LogText(const std::string& session) {
  return "Iron Man 2 launcher\nSession ID: " + session +
         "\nBuild diagnostics: schema im2-build-diagnostics/1\nxex_sha256=" + kSha +
         "\nguest address 0x82A31C40 module default.xex\nFrame 120 ok\n";
}

fs::path MakeLog(const fs::path& dir, const char* name, const std::string& session) {
  const fs::path log = dir / name;
  Put(log, LogText(session));
  return log;
}

GameLog GameLogOf(const fs::path& path) {
  GameLog log;
  log.path = path;
  log.name = path.filename().string();
  return log;
}

ReportFacts Facts() {
  ReportFacts facts;
  facts.launcher_version = "0.14.0";
  facts.guest = "Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)";
  facts.platform = "Windows";
  facts.operating_system = "Windows 11";
  facts.runtime = "ReXGlue 0.10.0";
  facts.title_id = "53450836";
  facts.media_id = "2DF670B9";
  facts.game_build = "Iron Man 2 (Xbox 360) 0.0.0.1";
  facts.xex_sha256 = kSha;
  return facts;
}

std::optional<json::Value> ParsedFile(const std::string& message) { return json::Parse(message); }

std::string Member(const json::Value& object, const char* key) {
  const json::Value* value = object.Find(key);
  return value && value->IsString() ? value->AsString() : std::string();
}

bool IsLowerHex(const std::string& text, size_t size) {
  if (text.size() != size) return false;
  for (char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The package, the preview and the request

void TestPackageIsWhatIsSent() {
  std::printf("package: the preview and the request read the same fields\n");
  const fs::path dir = TempDir("im2_br_package");
  const GameLog log = GameLogOf(MakeLog(dir, "iron_man_2_003.log", kSession));
  const auto package = BuildIncidentPackage("The game freezes on the first level.", log, Facts(), PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  CHECK(package->Value("title_id") == "53450836");
  CHECK(package->Value("media_id") == "2DF670B9");
  CHECK(package->Value("game_build") == "Iron Man 2 (Xbox 360) 0.0.0.1");
  CHECK(package->Value("xex_sha256") == kSha);
  CHECK(!package->dump.has_value());
  CHECK(IsLowerHex(package->request_id, 64));

  const std::string preview = IncidentPreviewText(*package);
  const auto message = ParsedFile(IncidentFileMessage(7, *package));
  CHECK(message && message->IsObject());
  if (!message) return;
  for (const IncidentField& field : package->fields) {
    CHECK(Member(*message, std::string(field.key).c_str()) == field.value);
    if (!field.value.empty()) CHECK(Has(preview, field.value));
  }
  CHECK(Member(*message, "request_id") == package->request_id);
  CHECK(Member(*message, "dump_file").empty());
  CHECK(!Has(preview, package->request_id));
}

void TestUnknownFactsAreNeverInvented() {
  std::printf("package: facts that are not known stay empty\n");
  const fs::path dir = TempDir("im2_br_unknown");
  const GameLog log = GameLogOf(MakeLog(dir, "iron_man_2_003.log", kSession));
  ReportFacts facts = Facts();
  facts.xex_sha256.clear();
  facts.media_id.clear();
  const auto package = BuildIncidentPackage("The game freezes on the first level.", log, facts, PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  CHECK(package->Value("xex_sha256").empty());
  CHECK(package->Value("media_id").empty());
  CHECK(Has(IncidentPreviewText(*package), "XEX SHA-256: -"));
  CHECK(Has(IncidentFileMessage(1, *package), "\"xex_sha256\":\"\""));
}

void TestOlderServiceGetsOnlyWhatItKnows() {
  std::printf("package: a service without the new members receives none of them\n");
  const fs::path dir = TempDir("im2_br_old_service");
  const GameLog log = GameLogOf(MakeLog(dir, "iron_man_2_003.log", kSession));
  const auto package = BuildIncidentPackage("The game freezes on the first level.", log, Facts(), PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  ServiceCapabilities old;
  old.bug_reports = true;
  const std::string sent = IncidentFileMessage(3, *package, old);
  for (const char* member : {"title_id", "media_id", "game_build", "xex_sha256", "request_id", "dump_file", "dump_sha256"}) {
    CHECK(!Has(sent, std::string("\"") + member + "\""));
  }
  CHECK(Has(sent, "\"description\""));
  CHECK(Has(sent, "\"log_text\""));
  const auto parsed = ParsedFile(sent);
  CHECK(parsed && parsed->IsObject());

  ServiceCapabilities schema2 = old;
  schema2.schema = 2;
  const std::string only_facts = IncidentFileMessage(3, *package, schema2);
  CHECK(Has(only_facts, "\"title_id\":\"53450836\""));
  CHECK(!Has(only_facts, "\"request_id\""));
}

void TestRequestIdIsPerPackage() {
  std::printf("package: one retry key per package\n");
  const fs::path dir = TempDir("im2_br_request_id");
  const GameLog log = GameLogOf(MakeLog(dir, "iron_man_2_003.log", kSession));
  const auto a = BuildIncidentPackage("The game freezes on the first level.", log, Facts(), PrivateFacts{});
  const auto b = BuildIncidentPackage("The game freezes on the first level.", log, Facts(), PrivateFacts{});
  CHECK(a && b);
  if (!a || !b) return;
  CHECK(a->request_id != b->request_id);
  CHECK(IncidentFileMessage(1, *a) == IncidentFileMessage(1, *a));
  CHECK(IncidentFileMessage(1, *a) != IncidentFileMessage(1, *b));
}

void TestDraftAndFactsComparison() {
  std::printf("package: changed facts compare unequal, so the preview is rebuilt\n");
  const ReportFacts a = Facts();
  ReportFacts b = Facts();
  CHECK(a == b);
  b.game_build = "Iron Man 2 (Xbox 360) 0.0.0.2";
  CHECK(!(a == b));
  b = a;
  b.xex_sha256.clear();
  CHECK(!(a == b));
  CHECK(CheckDraft("short", true) == DraftProblem::kDescriptionTooShort);
  CHECK(CheckDraft("A long enough description.", false) == DraftProblem::kNoLog);
  CHECK(CheckDraft("A long enough description.", true) == DraftProblem::kNone);
}

// ---------------------------------------------------------------------------------------------------------------------
// The privacy filter

void TestScrubberRemovesWhatIdentifies() {
  std::printf("scrubber: removes names, folders, credentials and receipts\n");
  PrivateFacts facts;
  facts.user_names = {"Alice"};
  facts.machine_names = {"ALICE-PC"};
  facts.profile_folders = {"C:\\Users\\Alice"};
  facts.install_folders = {"D:\\Games\\IronMan2"};
  facts.secrets = {kReceiptA};
  const std::string text =
      "opening C:\\Users\\Alice\\AppData\\Local\\IronMan2\\settings.toml\n"
      "opening /home/alice/.local/share/iron-man-2/saves\n"
      "install D:\\Games\\IronMan2\\default.xex\n"
      "share \\\\fileserver\\public\\Alice\\notes.txt\n"
      "Authorization: Bearer abcdef0123456789abcdef0123456789\n"
      "Cookie: session=0123456789abcdef0123456789abcdef\n"
      "token=zzzz1234567890zzzz1234567890\n"
      "receipt " + std::string(kReceiptA) + "\n"
      "machine ALICE-PC user Alice\n";
  const std::string clean = ScrubText(text, facts);
  CHECK(!Has(clean, "Alice"));
  CHECK(!Has(clean, "ALICE-PC"));
  CHECK(!Has(clean, "alice"));
  CHECK(!Has(clean, "abcdef0123456789abcdef0123456789"));
  CHECK(!Has(clean, "zzzz1234567890"));
  CHECK(!Has(clean, kReceiptA));
  CHECK(!Has(clean, "D:\\Games"));
  CHECK(Has(clean, "default.xex"));
}

void TestScrubberKeepsTechnicalInformation() {
  std::printf("scrubber: keeps identifiers a developer needs\n");
  PrivateFacts facts;
  facts.user_names = {"Alice"};
  const std::string text = LogText(kSession) + "import XamLoaderLaunchTitle at 0x82001234 offset +0x1C\n";
  const std::string clean = ScrubText(text, facts);
  CHECK(Has(clean, "Build diagnostics: schema im2-build-diagnostics/1"));
  CHECK(Has(clean, kSha));
  CHECK(Has(clean, "0x82A31C40"));
  CHECK(Has(clean, "default.xex"));
  CHECK(Has(clean, "XamLoaderLaunchTitle"));
  CHECK(Has(clean, "Session ID: "));
  CHECK(!Has(clean, "\r"));
}

void TestPackageScrubsLogAndDescription() {
  std::printf("package: the log and the description pass through the filter\n");
  const fs::path dir = TempDir("im2_br_package_scrub");
  const fs::path path = dir / "iron_man_2_003.log";
  Put(path, LogText(kSession) + "profile C:\\Users\\Alice\\Documents\\x.sav\nreceipt " + kReceiptA + "\n");
  PrivateFacts facts;
  facts.user_names = {"Alice"};
  facts.secrets = {kReceiptA};
  const auto package = BuildIncidentPackage("Alice sees a black screen after the intro.", GameLogOf(path), Facts(), facts);
  CHECK(package.has_value());
  if (!package) return;
  const std::string everything = IncidentPreviewText(*package) + IncidentFileMessage(1, *package);
  CHECK(!Has(everything, "Alice"));
  CHECK(!Has(everything, kReceiptA));
  CHECK(Has(everything, "Build diagnostics: schema im2-build-diagnostics/1"));
}

void TestLargeLogIsBounded() {
  std::printf("package: a large log is cut to its end and flagged\n");
  const fs::path dir = TempDir("im2_br_large");
  const fs::path path = dir / "iron_man_2_003.log";
  std::string big;
  for (int i = 0; i < 12000; ++i) big += "line " + std::to_string(i) + " frame ok and nothing else\n";
  big += "LAST-LINE-MARK\n";
  Put(path, big);
  const auto package = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(path), Facts(), PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  CHECK(package->Value("log_text").size() <= kMostLogBytes);
  CHECK(Has(package->Value("log_text"), "LAST-LINE-MARK"));
  CHECK(package->Value("log_clipped") == "yes");
  CHECK(!Has(package->Value("log_text"), "line 0 frame"));
}

// ---------------------------------------------------------------------------------------------------------------------
// Crash dumps

void TestDumpIsOfThisSession() {
  std::printf("dump: found for the log's own session only\n");
  const fs::path dir = TempDir("im2_br_dump_session");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  CHECK(LogSessionId(log) == kSession);
  CHECK(FindCrashDump(log).problem == DumpProblem::kNoDump);

  Put(dir / "iron_man_2_003.dmp", SyntheticDump("20261206-other999"));
  CHECK(FindCrashDump(log).problem == DumpProblem::kWrongSession);

  Put(dir / "iron_man_2_003_2.dmp", SyntheticDump(kSession, 4000));
  const DumpLookup found = FindCrashDump(log);
  CHECK(found.problem == DumpProblem::kNone);
  CHECK(found.dump.file == "iron_man_2_003_2.dmp");
  CHECK(found.dump.bytes == 4000);
  CHECK(IsLowerHex(found.dump.sha256, 64));

  // A newer dump of another session in the same folder is never taken in its place.
  const fs::path other_log = MakeLog(dir, "iron_man_2_004.log", "20261206-bbbb2222");
  Put(dir / "iron_man_2_004.dmp", SyntheticDump("20261206-bbbb2222"));
  CHECK(FindCrashDump(log).dump.file == "iron_man_2_003_2.dmp");
  CHECK(FindCrashDump(other_log).dump.file == "iron_man_2_004.dmp");
}

void TestDumpChecks() {
  std::printf("dump: size, magic and structure are checked\n");
  const fs::path dir = TempDir("im2_br_dump_checks");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  const fs::path dmp = dir / "iron_man_2_003.dmp";

  Put(dmp, "MDMP");
  CHECK(FindCrashDump(log).problem == DumpProblem::kTooSmall);

  std::string bad = SyntheticDump(kSession);
  bad.replace(0, 4, "XXXX");
  Put(dmp, bad);
  CHECK(FindCrashDump(log).problem == DumpProblem::kNotMinidump);

  std::string no_directory = SyntheticDump(kSession);
  PutU32(no_directory, 12, 100000);
  Put(dmp, no_directory);
  CHECK(FindCrashDump(log).problem == DumpProblem::kNotMinidump);

  std::string no_streams = SyntheticDump(kSession);
  PutU32(no_streams, 8, 0);
  Put(dmp, no_streams);
  CHECK(FindCrashDump(log).problem == DumpProblem::kNotMinidump);

  Put(dmp, SyntheticDump(kSession, size_t(kMostCrashDumpBytes) + 1));
  CHECK(FindCrashDump(log).problem == DumpProblem::kTooLarge);

  Put(dmp, SyntheticDump(kSession, size_t(kMostCrashDumpBytes)));
  const DumpLookup largest = FindCrashDump(log);
  CHECK(largest.problem == DumpProblem::kNone);
  CHECK(largest.dump.bytes == kMostCrashDumpBytes);

  std::string no_comment = SyntheticDump(kSession);
  PutU32(no_comment, 32, 3);
  Put(dmp, no_comment);
  CHECK(FindCrashDump(log).problem == DumpProblem::kWrongSession);
}

// A file link the test removes itself, on every way out: the isolated folder's cleanup refuses to run over a link.
class ScopedLink {
 public:
  ScopedLink(const fs::path& target, fs::path link) : link_(std::move(link)) {
    std::error_code ec;
    fs::create_symlink(target, link_, ec);
    created_ = !ec;
  }
  ~ScopedLink() {
    std::error_code ec;
    if (created_ && fs::is_symlink(fs::symlink_status(link_, ec))) fs::remove(link_, ec);
  }
  ScopedLink(const ScopedLink&) = delete;
  ScopedLink& operator=(const ScopedLink&) = delete;
  bool created() const { return created_; }

 private:
  fs::path link_;
  bool created_ = false;
};

void TestLinkFixtureLeavesNothing() {
  std::printf("dump: the link fixture removes its link and leaves the target\n");
  test_isolation::IsolatedTempDir dir("im2_br_link_fixture");
  CHECK(dir.ok());
  if (!dir.ok()) return;
  const fs::path target = dir.path() / "target.bin";
  const fs::path link = dir.path() / "link.dmp";
  CHECK(test_isolation::WriteText(dir, target, "kept"));
  std::error_code ec;
  bool linked = false;
  try {
    const ScopedLink scoped(target, link);
    linked = scoped.created();
    throw std::runtime_error("a failure while the link exists");
  } catch (const std::runtime_error&) {
  }
  if (!linked) std::printf("  (symbolic links are not available to this user; link case skipped)\n");
  CHECK(!fs::exists(fs::symlink_status(link, ec)));
  CHECK(ReadAll(target) == "kept");
  const fs::path root = dir.path();
  CHECK(dir.Cleanup());
  CHECK(!fs::exists(fs::symlink_status(root, ec)));
}

void TestDumpMustBeRegularFile() {
  std::printf("dump: a directory or a link is not a dump\n");
  const fs::path dir = TempDir("im2_br_dump_regular");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  std::error_code ec;
  fs::create_directory(dir / "iron_man_2_003.dmp", ec);
  CHECK(FindCrashDump(log).problem == DumpProblem::kNotRegular);
  fs::remove(dir / "iron_man_2_003.dmp", ec);

  const fs::path target = dir / "elsewhere.bin";
  Put(target, SyntheticDump(kSession));
  const ScopedLink link(target, dir / "iron_man_2_003.dmp");
  if (link.created()) {
    CHECK(FindCrashDump(log).problem == DumpProblem::kNotRegular);
  } else {
    std::printf("  (symbolic links are not available to this user; link case skipped)\n");
  }
}

void TestDumpRecheck() {
  std::printf("dump: checked again before sending\n");
  const fs::path dir = TempDir("im2_br_dump_recheck");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  const fs::path dmp = dir / "iron_man_2_003.dmp";
  Put(dmp, SyntheticDump(kSession, 5000, 3));
  const DumpLookup found = FindCrashDump(log);
  CHECK(found.problem == DumpProblem::kNone);
  CHECK(RecheckCrashDump(log, found.dump) == DumpProblem::kNone);

  Put(dmp, SyntheticDump(kSession, 5000, 4));
  CHECK(RecheckCrashDump(log, found.dump) == DumpProblem::kChanged);

  Put(dmp, SyntheticDump(kSession, 5200, 3));
  CHECK(RecheckCrashDump(log, found.dump) == DumpProblem::kChanged);

  std::error_code ec;
  fs::remove(dmp, ec);
  CHECK(RecheckCrashDump(log, found.dump) == DumpProblem::kChanged);
}

void TestDumpIsOffUnlessAsked() {
  std::printf("dump: attached only on request, previewed without its contents\n");
  const fs::path dir = TempDir("im2_br_dump_consent");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  Put(dir / "iron_man_2_003.dmp", SyntheticDump(kSession, 4096));
  const GameLog game = GameLogOf(log);

  const auto without = BuildIncidentPackage("The game freezes on the first level.", game, Facts(), PrivateFacts{});
  CHECK(without && !without->dump.has_value());
  CHECK(!Has(IncidentPreviewText(*without), "iron_man_2_003.dmp"));
  CHECK(!Has(IncidentFileMessage(1, *without), "dump_sha256"));

  DumpProblem problem = DumpProblem::kChanged;
  const auto with = BuildIncidentPackage("The game freezes on the first level.", game, Facts(), PrivateFacts{}, true, &problem);
  CHECK(with && with->dump.has_value());
  CHECK(problem == DumpProblem::kNone);
  if (!with || !with->dump) return;
  const std::string preview = IncidentPreviewText(*with);
  CHECK(Has(preview, "Crash report: iron_man_2_003.dmp (4 KB)"));
  CHECK(Has(preview, "not privacy-filtered"));
  CHECK(!Has(preview, "MDMP"));
  const std::string sent = IncidentFileMessage(1, *with);
  CHECK(Has(sent, "\"dump_file\":\"iron_man_2_003.dmp\""));
  CHECK(Has(sent, "\"dump_bytes\":4096"));
  CHECK(Has(sent, "\"dump_sha256\":\"" + with->dump->sha256 + "\""));

  fs::remove(dir / "iron_man_2_003.dmp");
  const auto missing = BuildIncidentPackage("The game freezes on the first level.", game, Facts(), PrivateFacts{}, true, &problem);
  CHECK(missing && !missing->dump.has_value());
  CHECK(problem == DumpProblem::kNoDump);
}

void TestChangedDumpIsNotSent() {
  std::printf("dump: a file changed after the preview stops the send before any connection\n");
  const fs::path dir = TempDir("im2_br_dump_changed");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  const fs::path dmp = dir / "iron_man_2_003.dmp";
  Put(dmp, SyntheticDump(kSession, 4096, 5));
  const auto package = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, true);
  CHECK(package && package->dump);
  if (!package) return;
  Put(dmp, SyntheticDump(kSession, 4096, 6));
  IncidentServiceConfig config;
  config.url = "ws://127.0.0.1:1/reports";
  const IncidentReceipt receipt = FileIncident(config, TempDir("im2_br_user_changed"), *package);
  CHECK(receipt.outcome == IncidentOutcome::kRefused);
  CHECK(receipt.dump == DumpUpload::kChanged);
  CHECK(receipt.ticket.empty());
}

void TestWithoutServiceNothingIsSent() {
  std::printf("send: no configured service means not supported, never another address\n");
  const fs::path dir = TempDir("im2_br_no_service");
  const GameLog log = GameLogOf(MakeLog(dir, "iron_man_2_003.log", kSession));
  const auto package = BuildIncidentPackage("The game freezes on the first level.", log, Facts(), PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  const IncidentServiceConfig none;
  CHECK(FileIncident(none, dir, *package).outcome == IncidentOutcome::kNotSupported);
  CHECK(!FetchReportStatuses(none, {}).has_value());
  TrackedReport report;
  CHECK(SendTestFeedback(none, report, TestResult::kFixed, Facts()).outcome == FeedbackOutcome::kNotSupported);
  CHECK(SendCrashDump(none, dir, *package, report) == DumpUpload::kNotRequested);
  const std::string configured = ConfiguredIncidentService().url;
  CHECK(configured.empty() || configured == "wss://iron-man-2-bug-reports.saulobenigno.workers.dev/reports" ||
        configured.starts_with("ws://127.0.0.1:"));
}

void TestOutcomeMapping() {
  std::printf("send: service codes map to outcomes\n");
  CHECK(IncidentOutcomeOf("ok") == IncidentOutcome::kSent);
  CHECK(IncidentOutcomeOf("cancelled") == IncidentOutcome::kCancelled);
  CHECK(IncidentOutcomeOf("request_conflict") == IncidentOutcome::kRefused);
  CHECK(IncidentOutcomeOf("incident_daily_limit") == IncidentOutcome::kDailyLimit);
  CHECK(IncidentOutcomeOf("link_lost") == IncidentOutcome::kUnreachable);
  CHECK(FeedbackOutcomeOf("ok") == FeedbackOutcome::kRecorded);
  CHECK(FeedbackOutcomeOf("stale_request") == FeedbackOutcome::kStale);
  CHECK(FeedbackOutcomeOf("already_answered") == FeedbackOutcome::kAlreadyAnswered);
  CHECK(FeedbackOutcomeOf("not_found") == FeedbackOutcome::kNotFound);
  CHECK(FeedbackOutcomeOf("bad_request") == FeedbackOutcome::kNotSupported);
  CHECK(FeedbackOutcomeOf("link_lost") == FeedbackOutcome::kUnreachable);
  CHECK(std::string(TestResultName(TestResult::kFixed)) == "fixed");
  CHECK(std::string(TestResultName(TestResult::kNotFixed)) == "not_fixed");
}

void TestFeedbackMessage() {
  std::printf("feedback: only the receipt, the revision, the answer and two facts go out\n");
  TrackedReport report;
  report.ticket = "IM2-HNKMPQ";
  report.receipt = kReceiptA;
  report.status = "awaiting_player_test";
  report.status_updated_at = 1234567;
  report.description = "PRIVATE DESCRIPTION TEXT";
  report.log_file = "iron_man_2_003.log";
  const std::string text = IncidentFeedbackMessage(9, report, TestResult::kNotFixed, Facts());
  const auto parsed = ParsedFile(text);
  CHECK(parsed && parsed->IsObject());
  if (!parsed) return;
  CHECK(Member(*parsed, "op") == "incident.feedback");
  CHECK(Member(*parsed, "ticket") == "IM2-HNKMPQ");
  CHECK(Member(*parsed, "receipt") == kReceiptA);
  CHECK(Member(*parsed, "result") == "not_fixed");
  CHECK(Member(*parsed, "game_build") == "Iron Man 2 (Xbox 360) 0.0.0.1");
  CHECK(parsed->Find("revision") && parsed->Find("revision")->AsInt64() == 1234567);
  CHECK(!Has(text, "PRIVATE DESCRIPTION"));
  CHECK(!Has(text, "iron_man_2_003.log"));
}

void TestStatusAndReadMessagesCarryReceiptsOnly() {
  std::printf("status: the receipt is the proof sent, in the request body\n");
  TrackedReport report;
  report.ticket = "IM2-HNKMPQ";
  report.receipt = kReceiptA;
  report.description = "PRIVATE DESCRIPTION TEXT";
  const std::string status = IncidentStatusMessage(2, {report});
  const std::string read = IncidentReadMessage(3, report);
  CHECK(Has(status, kReceiptA) && Has(read, kReceiptA));
  CHECK(!Has(status, "PRIVATE") && !Has(read, "PRIVATE"));
}

// ---------------------------------------------------------------------------------------------------------------------
// My reports

TrackedReport Tracked(const char* ticket, int64_t when) {
  TrackedReport report;
  report.ticket = ticket;
  report.receipt = kReceiptA;
  report.submitted_at = when;
  report.status_updated_at = when;
  report.description = "The game freezes on the first level.";
  report.log_file = "iron_man_2_003.log";
  return report;
}

ReportStatus StatusOf(const char* ticket, const char* status, int64_t at, const char* message = "", int64_t message_at = 0) {
  ReportStatus s;
  s.ticket = ticket;
  s.status = status;
  s.updated_at = at;
  s.player_message = message;
  s.message_updated_at = message_at;
  return s;
}

void TestHistoryMessageSemantics() {
  std::printf("history: a status change is not a message, a refresh is not reading\n");
  const fs::path dir = TempDir("im2_br_history");
  ReportHistory history(dir / kReportHistoryFile);
  CHECK(history.Add(Tracked("IM2-HNKMPQ", 100)));

  CHECK(history.Apply({StatusOf("IM2-HNKMPQ", "investigating", 200)}));
  CHECK(history.reports()[0].unseen);
  CHECK(!history.reports()[0].message_unseen);
  CHECK(history.HasUnseen() && !history.HasUnseenMessage());

  CHECK(history.Apply({StatusOf("IM2-HNKMPQ", "investigating", 300, "Please try again.", 300)}));
  CHECK(history.reports()[0].message_unseen);
  CHECK(history.HasUnseenMessage());
  CHECK(history.NextUnseen() == "IM2-HNKMPQ");

  // The same answer again changes nothing and reads nothing.
  CHECK(!history.Apply({StatusOf("IM2-HNKMPQ", "investigating", 300, "Please try again.", 300)}));
  CHECK(history.reports()[0].message_unseen);

  CHECK(history.MarkSeen("IM2-HNKMPQ"));
  CHECK(!history.HasUnseen() && !history.HasUnseenMessage());
  CHECK(!history.MarkSeen("IM2-HNKMPQ"));

  // A status change after the message was read does not bring the message back.
  CHECK(history.Apply({StatusOf("IM2-HNKMPQ", "closed", 400, "Please try again.", 300)}));
  CHECK(history.reports()[0].unseen && !history.reports()[0].message_unseen);
  CHECK(history.MarkSeen("IM2-HNKMPQ"));

  // An edited message is unseen again, even with the same status.
  CHECK(history.Apply({StatusOf("IM2-HNKMPQ", "closed", 400, "Please try again, now.", 450)}));
  CHECK(history.reports()[0].message_unseen);
  CHECK(history.MarkSeen("IM2-HNKMPQ"));

  // The same text with a new date counts as a new message.
  CHECK(history.Apply({StatusOf("IM2-HNKMPQ", "closed", 400, "Please try again, now.", 500)}));
  CHECK(history.reports()[0].message_unseen);
}

void TestHistoryUnseenPrioritizesMessages() {
  std::printf("history: a developer message is shown before a status change\n");
  const fs::path dir = TempDir("im2_br_history_order");
  ReportHistory history(dir / kReportHistoryFile);
  history.Add(Tracked("IM2-AAAAAA", 100));
  history.Add(Tracked("IM2-BBBBBB", 200));
  history.Add(Tracked("IM2-CCCCCC", 300));
  history.Apply({StatusOf("IM2-CCCCCC", "investigating", 900), StatusOf("IM2-AAAAAA", "investigating", 500, "Hello.", 500),
                 StatusOf("IM2-BBBBBB", "investigating", 700)});
  CHECK(history.NextUnseen() == "IM2-AAAAAA");
  CHECK(history.MarkSeen("IM2-AAAAAA"));
  CHECK(history.NextUnseen() == "IM2-CCCCCC");
  CHECK(history.MarkSeen("IM2-CCCCCC"));
  CHECK(history.NextUnseen() == "IM2-BBBBBB");
}

void TestHistoryAnswers() {
  std::printf("history: the player's answer belongs to the request it answered\n");
  const fs::path dir = TempDir("im2_br_history_answers");
  ReportHistory history(dir / kReportHistoryFile);
  history.Add(Tracked("IM2-HNKMPQ", 100));
  ReportStatus ask = StatusOf("IM2-HNKMPQ", "awaiting_player_test", 1000);
  ask.test_feedback = "pending";
  CHECK(history.Apply({ask}));
  CHECK(AwaitsTestAnswer(history.reports()[0]));
  CHECK(!history.ApplyAnswer("IM2-HNKMPQ", 999, "fixed"));
  CHECK(!history.ApplyAnswer("IM2-HNKMPQ", 1000, "maybe"));
  CHECK(!history.ApplyAnswer("IM2-ZZZZZZ", 1000, "fixed"));
  CHECK(history.ApplyAnswer("IM2-HNKMPQ", 1000, "fixed"));
  CHECK(history.reports()[0].test_feedback == "fixed");
  CHECK(!AwaitsTestAnswer(history.reports()[0]));
  // The answer changes neither the status nor the fixed version.
  CHECK(history.reports()[0].status == "awaiting_player_test");
  CHECK(history.reports()[0].fixed_version.empty());

  // A new test request replaces the old answer.
  ReportStatus again = StatusOf("IM2-HNKMPQ", "awaiting_player_test", 2000);
  again.test_feedback = "pending";
  CHECK(history.Apply({again}));
  CHECK(history.reports()[0].test_feedback == "pending");
  CHECK(!history.ApplyAnswer("IM2-HNKMPQ", 1000, "not_fixed"));
}

void TestHistoryPersistence() {
  std::printf("history: saved whole, loaded with every field, old files still load\n");
  const fs::path dir = TempDir("im2_br_history_save");
  const fs::path file = dir / kReportHistoryFile;
  {
    ReportHistory history(file);
    TrackedReport report = Tracked("IM2-HNKMPQ", 100);
    report.status = "awaiting_player_test";
    report.player_message = "Please test build 12.";
    report.message_updated_at = 777;
    report.test_feedback = "pending";
    report.message_unseen = true;
    report.unseen = true;
    CHECK(history.Add(report));
  }
  CHECK(!fs::exists(fs::path(file.string() + ".new")));
  ReportHistory loaded(file);
  loaded.Load();
  CHECK(loaded.reports().size() == 1);
  if (!loaded.reports().empty()) {
    const TrackedReport& report = loaded.reports()[0];
    CHECK(report.status == "awaiting_player_test");
    CHECK(report.message_updated_at == 777);
    CHECK(report.test_feedback == "pending");
    CHECK(report.message_unseen && report.unseen);
    CHECK(report.receipt == kReceiptA);
  }

  const fs::path old_file = dir / "old" / kReportHistoryFile;
  Put(old_file, std::string("{\"version\":1,\"reports\":[{\"ticket\":\"IM2-HNKMPQ\",\"receipt\":\"") + kReceiptA +
                    "\",\"submitted_at\":50,\"description\":\"Old report\",\"status\":\"fixed\",\"fixed_version\":\"0.9.3\","
                    "\"player_message\":\"Thanks\",\"unseen\":true}]}");
  ReportHistory old(old_file);
  old.Load();
  CHECK(old.reports().size() == 1);
  if (!old.reports().empty()) {
    CHECK(old.reports()[0].status == "fixed");
    CHECK(old.reports()[0].message_updated_at == 0);
    CHECK(old.reports()[0].test_feedback.empty());
    CHECK(old.reports()[0].message_unseen);
  }
}

void TestHistoryDamagedFileIsKept() {
  std::printf("history: a damaged file is set aside, not overwritten\n");
  const fs::path dir = TempDir("im2_br_history_damaged");
  const fs::path file = dir / kReportHistoryFile;
  Put(file, "{ this is not json");
  ReportHistory history(file);
  history.Load();
  CHECK(history.reports().empty());
  CHECK(fs::exists(fs::path(file.string() + ".damaged")));
  CHECK(ReadAll(fs::path(file.string() + ".damaged")) == "{ this is not json");
}

void TestHistoryRemoveAndUnavailable() {
  std::printf("history: removing a report is local; a report the service dropped is marked, not removed\n");
  const fs::path dir = TempDir("im2_br_history_remove");
  ReportHistory history(dir / kReportHistoryFile);
  history.Add(Tracked("IM2-HNKMPQ", 100));
  history.Add(Tracked("IM2-ZZZZZZ", 200));
  CHECK(history.Apply({}, {"IM2-HNKMPQ"}));
  CHECK(history.reports()[1].unavailable || history.reports()[0].unavailable);
  CHECK(!history.Apply({}, {"IM2-HNKMPQ"}));
  CHECK(history.reports().size() == 2);
  CHECK(history.Remove("IM2-HNKMPQ"));
  CHECK(!history.Remove("IM2-HNKMPQ"));
  CHECK(history.reports().size() == 1);
  CHECK(history.Save());
  ReportHistory loaded(dir / kReportHistoryFile);
  loaded.Load();
  CHECK(loaded.reports().size() == 1 && loaded.reports()[0].ticket == "IM2-ZZZZZZ");
}

void TestStatusWireParsing() {
  std::printf("status: the service's answer is read with the message date and the test state\n");
  const auto statuses = ReadReportStatuses(
      "{\"re\":1,\"code\":\"ok\",\"reports\":[{\"ticket\":\"IM2-HNKMPQ\",\"status\":\"awaiting_player_test\",\"updated_at\":1000,"
      "\"fixed_version\":\"\",\"player_message\":\"Please test.\",\"message_updated_at\":900,\"test_feedback\":\"pending\"},"
      "{\"ticket\":\"IM2-ZZZZZZ\",\"status\":\"new\",\"updated_at\":5}]}");
  CHECK(statuses.size() == 2);
  if (statuses.size() != 2) return;
  CHECK(statuses[0].status == "awaiting_player_test");
  CHECK(statuses[0].message_updated_at == 900);
  CHECK(statuses[0].test_feedback == "pending");
  CHECK(statuses[1].message_updated_at == 0);
  CHECK(statuses[1].test_feedback.empty());
}

// ---------------------------------------------------------------------------------------------------------------------
// Task ownership

void TestTaskCompletesAndIsTaken() {
  std::printf("tasks: one at a time, result taken once\n");
  BackgroundTask<int> task;
  CHECK(!task.Active());
  CHECK(task.Start([](CancelToken&) { return 42; }));
  CHECK(!task.Start([](CancelToken&) { return 1; }));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!task.Finished() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  CHECK(task.Finished());
  const auto result = task.Take();
  CHECK(result && *result == 42);
  CHECK(!task.Active());
  CHECK(!task.Take().has_value());
  CHECK(task.Start([](CancelToken&) { return 7; }));
}

void TestTaskCancelJoinsAndDropsResult() {
  std::printf("tasks: cancelling stops the work, joins it and drops the result\n");
  std::atomic<bool> started{false}, finished{false};
  {
    BackgroundTask<int> task;
    task.Start([&](CancelToken& token) {
      started = true;
      while (!token.Cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      finished = true;
      return 5;
    });
    while (!started) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    task.Cancel();
    CHECK(finished.load());
    CHECK(!task.Active());
    CHECK(!task.Take().has_value());
  }
}

void TestTaskDestructorJoins() {
  std::printf("tasks: the owner's destruction joins the work, and no callback arrives afterwards\n");
  std::atomic<int> touched{0};
  std::atomic<bool> started{false};
  auto owned = std::make_unique<BackgroundTask<int>>();
  owned->Start([&](CancelToken& token) {
    started = true;
    while (!token.Cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ++touched;
    return 0;
  });
  while (!started) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  owned.reset();
  CHECK(touched.load() == 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK(touched.load() == 1);
}

void TestCancelRunsTheInterrupt() {
  std::printf("tasks: cancelling closes what the work blocks on, also when it was registered late\n");
  CancelToken token;
  std::atomic<int> closed{0};
  token.SetInterrupt([&] { ++closed; });
  token.Cancel();
  CHECK(closed.load() == 1);
  CHECK(token.Cancelled());
  token.SetInterrupt([&] { ++closed; });
  CHECK(closed.load() == 2);
  token.ClearInterrupt();
  token.Cancel();
  CHECK(closed.load() == 2);
}

// ---------------------------------------------------------------------------------------------------------------------
// The exchange with a report service on the loopback interface

std::string ServiceUrl() {
#ifdef _WIN32
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, "IM2_TEST_REPORT_SERVICE") != 0 || !value) return {};
  std::string url = value;
  std::free(value);
  return url;
#else
  const char* url = std::getenv("IM2_TEST_REPORT_SERVICE");
  return url ? url : "";
#endif
}

bool Control(const std::string& url, const std::string& path, std::string* body = nullptr) {
  online::HttpResult result;
  std::string error;
  if (!online::http_get(url, path, 5000, result, &error)) {
    std::printf("  control request failed: %s\n", error.c_str());
    return false;
  }
  if (body) *body = result.body;
  return result.status == 200;
}

int64_t StoredReports(const std::string& url) {
  std::string body;
  if (!Control(url, "/__test/stats", &body)) return -1;
  const auto parsed = json::Parse(body);
  const json::Value* reports = parsed && parsed->IsObject() ? parsed->Find("reports") : nullptr;
  const auto count = reports && reports->IsNumber() ? reports->AsInt64() : std::nullopt;
  return count ? *count : -1;
}

struct Remote {
  std::string url;
  fs::path user_dir;
  std::vector<std::string> lines;
  IncidentServiceConfig config;
};

Remote MakeRemote(const std::string& url, const char* name) {
  Remote remote;
  remote.url = url;
  remote.user_dir = TempDir(name);
  remote.config.url = url;
  remote.config.log = [](const std::string& line) { std::printf("    [client] %s\n", line.c_str()); };
  return remote;
}

struct Fixture {
  fs::path dir;
  fs::path log;
  fs::path dump;
  std::string dump_bytes;
  std::optional<IncidentPackage> package;
};

Fixture MakeFixture(const char* name, bool with_dump, size_t dump_size = 300000, const char* log_name = "iron_man_2_003.log",
                    const char* session = kSession) {
  Fixture fixture;
  fixture.dir = TempDir(name);
  fixture.log = MakeLog(fixture.dir, log_name, session);
  if (with_dump) {
    fs::path stem = fixture.log;
    stem.replace_extension(".dmp");
    fixture.dump = stem;
    fixture.dump_bytes = SyntheticDump(session, dump_size, 21);
    Put(fixture.dump, fixture.dump_bytes);
  }
  fixture.package =
      BuildIncidentPackage("The game freezes on the first level.", GameLogOf(fixture.log), Facts(), PrivateFacts{}, with_dump);
  CHECK(fixture.package.has_value());
  CHECK(!with_dump || (fixture.package && fixture.package->dump));
  return fixture;
}

bool NoLineHolds(const std::vector<std::string>& lines, const std::string& secret) {
  for (const std::string& line : lines) {
    if (Has(line, secret)) return false;
  }
  return true;
}

void TestServiceReportAndDump(const std::string& url) {
  std::printf("service: a report with its crash report arrives whole and is read back as sent\n");
  Remote remote = MakeRemote(url, "im2_br_net_user_a");
  remote.config.log = [&](const std::string& line) {
    remote.lines.push_back(line);
    std::printf("    [client] %s\n", line.c_str());
  };
  Fixture fixture = MakeFixture("im2_br_net_a", true);
  if (!fixture.package) return;
  std::vector<uint64_t> seen;
  IncidentCallOptions options;
  options.progress = [&](uint64_t sent, uint64_t total) {
    seen.push_back(sent);
    if (total != fixture.package->dump->bytes) seen.push_back(UINT64_MAX);
  };
  const int64_t before = StoredReports(url);
  const IncidentReceipt receipt = FileIncident(remote.config, remote.user_dir, *fixture.package, options);
  CHECK(receipt.outcome == IncidentOutcome::kSent);
  CHECK(IsIncidentTicket(receipt.ticket));
  CHECK(IsIncidentReceipt(receipt.credential));
  CHECK(!receipt.replayed);
  CHECK(receipt.dump == DumpUpload::kStored);
  CHECK(StoredReports(url) == before + 1);
  CHECK(!seen.empty() && seen.back() == fixture.package->dump->bytes);
  CHECK(std::find(seen.begin(), seen.end(), UINT64_MAX) == seen.end());
  for (size_t i = 1; i < seen.size(); ++i) CHECK(seen[i] >= seen[i - 1]);
  CHECK(NoLineHolds(remote.lines, receipt.credential));
  CHECK(NoLineHolds(remote.lines, fixture.package->Value("log_text").substr(0, 40)));

  const TrackedReport tracked = TrackedReportOf(*fixture.package, receipt);
  CHECK(tracked.ticket == receipt.ticket && tracked.receipt == receipt.credential);
  const auto stored = FetchSentReport(remote.config, tracked);
  CHECK(stored.has_value());
  if (stored) {
    for (const IncidentField& field : fixture.package->fields) CHECK(stored->Value(field.key) == field.value);
    CHECK(stored->Value("title_id") == "53450836");
  }

  TrackedReport wrong = tracked;
  wrong.receipt = std::string(64, 'c');
  CHECK(!FetchSentReport(remote.config, wrong).has_value());

  const auto statuses = FetchReportStatuses(remote.config, {tracked, wrong});
  CHECK(statuses.has_value());
  if (statuses) {
    CHECK(statuses->size() == 1);
    CHECK(!statuses->empty() && (*statuses)[0].ticket == receipt.ticket && (*statuses)[0].status == "new");
  }
}

void TestServiceLostReply(const std::string& url) {
  std::printf("service: a report whose answer was lost is not filed twice\n");
  Remote remote = MakeRemote(url, "im2_br_net_user_b");
  Fixture fixture = MakeFixture("im2_br_net_b", false);
  if (!fixture.package) return;
  const int64_t before = StoredReports(url);
  CHECK(Control(url, "/__test/fault?drop_reply=incident.file"));
  const IncidentReceipt lost = FileIncident(remote.config, remote.user_dir, *fixture.package);
  CHECK(lost.outcome == IncidentOutcome::kUnreachable);
  CHECK(lost.ticket.empty());
  CHECK(StoredReports(url) == before + 1);

  const IncidentReceipt again = FileIncident(remote.config, remote.user_dir, *fixture.package);
  CHECK(again.outcome == IncidentOutcome::kSent);
  CHECK(again.replayed);
  CHECK(IsIncidentTicket(again.ticket) && IsIncidentReceipt(again.credential));
  CHECK(StoredReports(url) == before + 1);

  const IncidentReceipt third = FileIncident(remote.config, remote.user_dir, *fixture.package);
  CHECK(third.outcome == IncidentOutcome::kSent && third.ticket == again.ticket && third.credential == again.credential);
  CHECK(StoredReports(url) == before + 1);

  const auto fresh = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(fixture.log), Facts(), PrivateFacts{});
  CHECK(fresh.has_value());
  if (fresh) {
    const IncidentReceipt second = FileIncident(remote.config, remote.user_dir, *fresh);
    CHECK(second.outcome == IncidentOutcome::kSent && !second.replayed && second.ticket != again.ticket);
    CHECK(StoredReports(url) == before + 2);
  }
}

void TestServiceDumpResumesAfterLostAcknowledgement(const std::string& url) {
  std::printf("service: a dropped link in the middle of the crash report resumes from what the service holds\n");
  Remote remote = MakeRemote(url, "im2_br_net_user_c");
  Fixture fixture = MakeFixture("im2_br_net_c", true, 400000);
  if (!fixture.package) return;
  const int64_t before = StoredReports(url);
  CHECK(Control(url, "/__test/fault?drop_dump_ack=1"));
  const IncidentReceipt receipt = FileIncident(remote.config, remote.user_dir, *fixture.package);
  CHECK(receipt.outcome == IncidentOutcome::kSent);
  CHECK(receipt.dump == DumpUpload::kStored);
  CHECK(StoredReports(url) == before + 1);
  std::string stats;
  CHECK(Control(url, "/__test/stats", &stats) && Has(stats, "\"dump_acks_dropped\":"));
}

void TestServiceCancelThenResume(const std::string& url) {
  std::printf("service: cancelling the crash report keeps the report; sending it again resumes, never files a second\n");
  Remote remote = MakeRemote(url, "im2_br_net_user_d");
  Fixture fixture = MakeFixture("im2_br_net_d", true, 500000);
  if (!fixture.package) return;
  const int64_t before = StoredReports(url);
  CancelToken token;
  IncidentCallOptions options;
  options.cancel = &token;
  options.progress = [&](uint64_t sent, uint64_t) {
    if (sent >= 2 * kCrashDumpChunkBytes) token.Cancel();
  };
  const IncidentReceipt first = FileIncident(remote.config, remote.user_dir, *fixture.package, options);
  CHECK(first.outcome == IncidentOutcome::kSent);
  CHECK(first.dump == DumpUpload::kCancelled);
  CHECK(IsIncidentTicket(first.ticket));
  CHECK(StoredReports(url) == before + 1);

  const TrackedReport tracked = TrackedReportOf(*fixture.package, first);
  const DumpUpload resumed = SendCrashDump(remote.config, remote.user_dir, *fixture.package, tracked);
  CHECK(resumed == DumpUpload::kStored);
  CHECK(StoredReports(url) == before + 1);
  CHECK(SendCrashDump(remote.config, remote.user_dir, *fixture.package, tracked) == DumpUpload::kStored);

  CancelToken early;
  early.Cancel();
  IncidentCallOptions already;
  already.cancel = &early;
  CHECK(FileIncident(remote.config, remote.user_dir, *fixture.package, already).outcome == IncidentOutcome::kCancelled);
  CHECK(StoredReports(url) == before + 1);
}

void TestServiceFeedback(const std::string& url) {
  std::printf("service: the answer to a test request is stored once, for the request it answers\n");
  Remote remote = MakeRemote(url, "im2_br_net_user_e");
  Fixture fixture = MakeFixture("im2_br_net_e", false);
  if (!fixture.package) return;
  const IncidentReceipt receipt = FileIncident(remote.config, remote.user_dir, *fixture.package);
  CHECK(receipt.outcome == IncidentOutcome::kSent);
  TrackedReport report = TrackedReportOf(*fixture.package, receipt);

  const auto answered = [&](const char* expect_status) -> std::optional<ReportStatus> {
    const auto statuses = FetchReportStatuses(remote.config, {report});
    if (!statuses || statuses->size() != 1) return std::nullopt;
    CHECK((*statuses)[0].status == expect_status);
    return (*statuses)[0];
  };

  // No request is open yet: an answer has nothing to answer.
  CHECK(SendTestFeedback(remote.config, report, TestResult::kFixed, Facts()).outcome != FeedbackOutcome::kRecorded);

  CHECK(Control(url, "/__test/status?ticket=" + receipt.ticket + "&status=awaiting_player_test&message=Please+test+again"));
  const auto asked = answered("awaiting_player_test");
  CHECK(asked.has_value() && asked->test_feedback == "pending" && asked->player_message == "Please test again");
  if (!asked) return;
  report.status = asked->status;
  report.status_updated_at = asked->updated_at;

  TrackedReport stale = report;
  stale.status_updated_at -= 5;
  CHECK(SendTestFeedback(remote.config, stale, TestResult::kFixed, Facts()).outcome == FeedbackOutcome::kStale);

  TrackedReport wrong = report;
  wrong.receipt = std::string(64, 'e');
  CHECK(SendTestFeedback(remote.config, wrong, TestResult::kFixed, Facts()).outcome == FeedbackOutcome::kNotFound);
  CHECK(answered("awaiting_player_test")->test_feedback == "pending");

  const FeedbackReceipt yes = SendTestFeedback(remote.config, report, TestResult::kFixed, Facts());
  CHECK(yes.outcome == FeedbackOutcome::kRecorded && yes.test_feedback == "fixed");
  // The same answer again is a retry; a different one is refused.
  CHECK(SendTestFeedback(remote.config, report, TestResult::kFixed, Facts()).outcome == FeedbackOutcome::kRecorded);
  CHECK(SendTestFeedback(remote.config, report, TestResult::kNotFixed, Facts()).outcome == FeedbackOutcome::kAlreadyAnswered);

  // "Yes" changes neither the admin status nor the fixed version.
  const auto after = answered("awaiting_player_test");
  CHECK(after.has_value() && after->test_feedback == "fixed" && after->fixed_version.empty());

  // A new test request is a new revision: the old one is stale.
  CHECK(Control(url, "/__test/status?ticket=" + receipt.ticket + "&status=awaiting_player_test&message=Once+more&retest=1"));
  const auto again = answered("awaiting_player_test");
  CHECK(again.has_value() && again->test_feedback == "pending" && again->updated_at > report.status_updated_at);
  CHECK(SendTestFeedback(remote.config, report, TestResult::kNotFixed, Facts()).outcome == FeedbackOutcome::kStale);
  if (again) {
    report.status_updated_at = again->updated_at;
    const FeedbackReceipt no = SendTestFeedback(remote.config, report, TestResult::kNotFixed, Facts());
    CHECK(no.outcome == FeedbackOutcome::kRecorded && no.test_feedback == "not_fixed");
  }

  // A fix by the developer is independent of the answer.
  CHECK(Control(url, "/__test/status?ticket=" + receipt.ticket + "&status=fixed&fixed_version=0.14.1"));
  const auto fixed = answered("fixed");
  CHECK(fixed.has_value() && fixed->fixed_version == "0.14.1");
}

// Answers one request with the given pieces, a moment apart, then closes the connection unless told to hold it.
class RawReply {
 public:
  explicit RawReply(std::vector<std::string> pieces, bool hold = false)
      : thread_([this, pieces = std::move(pieces), hold] { Run(pieces, hold); }) {}
  ~RawReply() {
    stop_ = true;
    thread_.join();
  }
  std::string url() const { return "ws://127.0.0.1:" + std::to_string(listener_.port()) + "/reports"; }

 private:
  void Run(const std::vector<std::string>& pieces, bool hold) {
    using namespace test_loopback;
    for (int i = 0; i < 100 && !stop_ && !Readable(listener_.socket_handle(), 50); ++i) {
    }
    if (stop_ || !Readable(listener_.socket_handle(), 0)) return;
    const Socket client = accept(listener_.socket_handle(), nullptr, nullptr);
    if (client == kNoSocket) return;
    std::string request;
    char buffer[1024];
    while (request.find("\r\n\r\n") == std::string::npos && Readable(client, 2000)) {
      const int count = recv(client, buffer, sizeof(buffer), 0);
      if (count <= 0) break;
      request.append(buffer, size_t(count));
    }
    for (const std::string& piece : pieces) {
      send(client, piece.data(), int(piece.size()), kNoSignal);
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    for (int i = 0; hold && i < 200 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CloseSocket(client);
  }

  test_loopback::Listener listener_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

struct Got {
  bool ok = false;
  online::HttpResult result;
};

Got Get(std::vector<std::string> pieces, bool hold = false) {
  RawReply server(std::move(pieces), hold);
  Got got;
  std::string error;
  got.ok = online::http_get(server.url(), "/__test/stats", hold ? 400 : 3000, got.result, &error);
  return got;
}

void TestHttpGetFraming() {
  std::printf("http: fragmented, chunked, cut short, oversized and invalid answers\n");
  const std::string ok = "HTTP/1.1 200 OK\r\nConnection: close\r\n";
  const std::string sized = ok + "Content-Length: 10\r\n\r\n";
  const std::string chunked = ok + "Transfer-Encoding: chunked\r\n\r\n";
  for (const std::vector<std::string>& pieces :
       {std::vector<std::string>{"HTTP/1.1 200 OK\r\nConte", "nt-Length: 10\r\n\r", "\nhel", "loworld"},
        std::vector<std::string>{chunked, "5\r", "\nhello\r\n", "5;name=x\r\nwor", "ld\r\n0\r\nTrailer: 1\r\n\r\n"},
        std::vector<std::string>{ok + "\r\nhello", "world"}}) {
    const Got got = Get(pieces);
    CHECK(got.ok && got.result.status == 200 && got.result.body == "helloworld");
  }
  const Got missing = Get({"HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\ngone"});
  CHECK(missing.ok && missing.result.status == 404 && missing.result.body == "gone");

  const std::string large(40000, 'x');
  const Got long_body = Get({ok + "Content-Length: 40000\r\n\r\n" + large});
  CHECK(long_body.ok && long_body.result.body == large.substr(0, 16 * 1024));
  const Got long_chunk = Get({chunked + "9c40\r\n" + large + "\r\n0\r\n\r\n"});
  CHECK(long_chunk.ok && long_chunk.result.body == large.substr(0, 16 * 1024));

  CHECK(!Get({}).ok);
  CHECK(!Get({"HTTP/1.1 200 OK\r\nContent-Len"}).ok);
  CHECK(!Get({sized + "hello"}).ok);
  CHECK(!Get({chunked + "a\r\nhello"}).ok);
  CHECK(!Get({chunked + "5\r\nhello\r\n"}).ok);
  CHECK(!Get({chunked + "zz\r\nhello\r\n0\r\n\r\n"}).ok);
  CHECK(!Get({chunked + "5\r\nhelloworld\r\n0\r\n\r\n"}).ok);
  CHECK(!Get({chunked + "ffffffffffffffffffff\r\nhello\r\n0\r\n\r\n"}).ok);
  CHECK(!Get({sized + "hello"}, true).ok);
}

void TestServiceUnreachable() {
  std::printf("service: an unreachable service is reported, nothing is lost\n");
  Remote remote = MakeRemote("ws://127.0.0.1:1/reports", "im2_br_net_user_f");
  Fixture fixture = MakeFixture("im2_br_net_f", false);
  if (!fixture.package) return;
  CHECK(FileIncident(remote.config, remote.user_dir, *fixture.package).outcome == IncidentOutcome::kUnreachable);
  CHECK(!FetchReportStatuses(remote.config, {}).has_value());
  TrackedReport report = Tracked("IM2-HNKMPQ", 1);
  CHECK(SendTestFeedback(remote.config, report, TestResult::kFixed, Facts()).outcome == FeedbackOutcome::kUnreachable);
  CHECK(fixture.package->request_id.size() == 64);
}

// ---------------------------------------------------------------------------------------------------------------------
// What the service accepts decides what is previewed and sent

ServiceCapabilities OlderService() {
  ServiceCapabilities old;
  old.bug_reports = true;
  return old;
}

std::string DiagnosticLog(const std::string& session) {
  std::string log = "Iron Man 2 launcher\nSession ID: " + session + "\n";
  log += std::string("Build diagnostics: ") + kDiagnosticsBegin + "\n";
  log += std::string("Build diagnostics: schema: ") + kDiagnosticsSchema + "\n";
  log += "Build diagnostics: identity: unknown build of the same title\n";
  log += "Build diagnostics: title id: 53450836; media id: 0A1B2C3D\n";
  log += "Build diagnostics: file: default.xex; size: 4096\n";
  log += std::string("Build diagnostics: sha256: ") + kSha + "\n";
  log += "Build diagnostics: locator: import table at 0x82010000 (3 entries)\n";
  log += std::string("Build diagnostics: ") + kDiagnosticsEnd + "\n";
  return log;
}

void TestPreviewShowsOnlyWhatTheServiceAccepts() {
  std::printf("preview: fields and the crash report the service does not take are left out of the preview as of the request\n");
  const fs::path dir = TempDir("im2_br_exact");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  Put(dir / "iron_man_2_003.dmp", SyntheticDump(kSession, 4096, 5));
  const ServiceCapabilities old = OlderService();
  const ServiceCapabilities current = CurrentCapabilities();

  const auto older = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, true, nullptr, &old);
  const auto newer = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, true, nullptr, &current);
  CHECK(older && newer && older->negotiated && newer->negotiated);
  if (!older || !newer) return;

  const std::string old_preview = IncidentPreviewText(*older);
  for (const char* label : {"Title ID", "Media ID", "Game build", "XEX SHA-256", "Crash report:"}) CHECK(!Has(old_preview, label));
  CHECK(Has(old_preview, "will not be sent"));
  CHECK(Has(old_preview, "Description:") && Has(old_preview, "Log after privacy filtering:"));
  CHECK(Has(old_preview, "Build diagnostics:"));
  const auto sent = ParsedFile(IncidentFileMessage(1, *older, old));
  CHECK(sent && sent->IsObject());
  if (sent) {
    for (const IncidentField& field : older->fields) {
      const bool schema2 = field.key == "title_id" || field.key == "media_id" || field.key == "game_build" || field.key == "xex_sha256";
      CHECK(schema2 ? sent->Find(field.key) == nullptr : Member(*sent, std::string(field.key).c_str()) == field.value);
    }
    CHECK(sent->Find("request_id") == nullptr && sent->Find("dump_file") == nullptr);
  }

  const std::string new_preview = IncidentPreviewText(*newer);
  for (const char* label : {"Title ID: 53450836", "Media ID: 2DF670B9", "Game build:", "XEX SHA-256:", "Crash report: iron_man_2_003.dmp"}) {
    CHECK(Has(new_preview, label));
  }
  const auto sent_new = ParsedFile(IncidentFileMessage(1, *newer, current));
  CHECK(sent_new && Member(*sent_new, "title_id") == "53450836" && Member(*sent_new, "dump_file") == "iron_man_2_003.dmp");

  CHECK(SameReportContent(*older, old, old));
  CHECK(SameReportContent(*newer, current, current));
  CHECK(!SameReportContent(*older, old, current));
  CHECK(!SameReportContent(*newer, current, old));
  ServiceCapabilities schema2_only = old;
  schema2_only.schema = 2;
  CHECK(SameReportContent(*older, old, schema2_only) == false);
  const auto without_dump = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, false, nullptr, &old);
  CHECK(without_dump && !SameReportContent(*without_dump, old, current) && SameReportContent(*without_dump, old, OlderService()) );
}

void TestUnknownBuildDiagnosticWithoutInstall() {
  std::printf("diagnostics: an unknown build is reportable with no valid install and its identity is not the installed game's\n");
  const fs::path dir = TempDir("im2_br_unknown_build");
  const fs::path log = dir / "iron_man_2_004.log";
  Put(log, DiagnosticLog(kSession));
  ReportFacts nothing_installed = Facts();
  nothing_installed.title_id.clear();
  nothing_installed.media_id.clear();
  nothing_installed.game_build.clear();
  nothing_installed.xex_sha256.clear();
  nothing_installed.guest = "Not installed";
  const auto package = BuildIncidentPackage("I selected a different build and it was refused.", GameLogOf(log), nothing_installed, PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  const std::string& text = package->Value("log_text");
  CHECK(Has(text, "Build diagnostics: schema: im2-build-diagnostics/1"));
  CHECK(Has(text, "media id: 0A1B2C3D"));
  CHECK(Has(text, std::string("sha256: ") + kSha));
  CHECK(Has(text, "locator: import table at 0x82010000"));
  CHECK(Has(text, kDiagnosticsBegin) && Has(text, kDiagnosticsEnd));
  CHECK(package->Value("guest") == "Not installed");
  for (const char* key : {"title_id", "media_id", "game_build", "xex_sha256"}) CHECK(package->Value(key).empty());
  CHECK(!Has(package->Value("media_id"), "0A1B2C3D"));

  const std::string preview = IncidentPreviewText(*package);
  CHECK(Has(preview, text));
  CHECK(Has(preview, "Media ID: -") && Has(preview, "XEX SHA-256: -"));
  const auto sent = ParsedFile(IncidentFileMessage(1, *package));
  CHECK(sent && Member(*sent, "log_text") == text && Member(*sent, "media_id").empty());
  CHECK(!package->dump.has_value());
}

void TestPendingStoreRoundTrip() {
  std::printf("pending: the unfinished report is stored whole, restored to the same request and kept private\n");
  const fs::path dir = TempDir("im2_br_pending");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  Put(dir / "iron_man_2_003.dmp", SyntheticDump(kSession, 300000, 9));
  const auto package = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, true);
  CHECK(package && package->dump);
  if (!package) return;
  const fs::path file = dir / "state" / kPendingReportFile;
  const PendingReportStore store(file);
  CHECK(!store.Load().has_value());
  PendingReport pending = PendingOf(*package);
  CHECK(!pending.Filed());
  CHECK(store.Save(pending));
  CHECK(!fs::exists(file.string() + ".new"));
  const std::string saved = ReadAll(file);
  CHECK(saved.size() < 100000);
  CHECK(!Has(saved, "MDMP"));
  CHECK(Has(saved, package->dump->sha256) && Has(saved, package->request_id));

  const std::optional<PendingReport> loaded = store.Load();
  CHECK(loaded.has_value() && !loaded->Filed());
  if (!loaded) return;
  const auto restored = PackageOf(*loaded);
  CHECK(restored.has_value());
  if (!restored) return;
  CHECK(IncidentFileMessage(4, *restored) == IncidentFileMessage(4, *package));
  CHECK(IncidentPreviewText(*restored) == IncidentPreviewText(*package));
  CHECK(restored->request_id == package->request_id && restored->log_path == package->log_path);
  CHECK(restored->dump && restored->dump->sha256 == package->dump->sha256 && restored->dump->path == package->dump->path);
  CHECK(RecheckCrashDump(restored->log_path, *restored->dump) == DumpProblem::kNone);

  const std::string receipt = kReceiptA;
  pending.ticket = "IM2-HNKMPQ";
  pending.receipt = receipt;
  pending.submitted_at = 1780000000;
  CHECK(store.Save(pending));
  const auto filed = store.Load();
  CHECK(filed && filed->Filed() && filed->ticket == "IM2-HNKMPQ" && filed->receipt == receipt);
  const std::string with_receipt = ReadAll(file);
  CHECK(with_receipt.find(receipt) != std::string::npos && with_receipt.find(receipt) == with_receipt.rfind(receipt));

  CHECK(IncidentReceipt{}.credential.empty());
  store.Clear();
  CHECK(!fs::exists(file) && !store.Load().has_value());
  store.Clear();
}

void TestPendingStoreRejectsDamageAndStaysInsideItsOwnFile() {
  std::printf("pending: a damaged or implausible file is set aside, and clearing touches only the store's own file\n");
  const fs::path dir = TempDir("im2_br_pending_damage");
  const fs::path file = dir / kPendingReportFile;
  const PendingReportStore store(file);
  Put(file, "{ not json");
  CHECK(!store.Load().has_value());
  CHECK(!fs::exists(file) && fs::exists(file.string() + ".damaged"));

  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  const auto package = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  PendingReport bad_id = PendingOf(*package);
  bad_id.request_id = "not-a-request-id";
  CHECK(store.Save(bad_id));
  CHECK(!store.Load().has_value());
  PendingReport bad_ticket = PendingOf(*package);
  bad_ticket.ticket = "IM2-HNKMPQ";
  bad_ticket.receipt = "short";
  CHECK(store.Save(bad_ticket));
  CHECK(!store.Load().has_value());
  PendingReport half_dump = PendingOf(*package);
  half_dump.has_dump = true;
  half_dump.dump_path = "x.dmp";
  half_dump.dump_file = "x.dmp";
  half_dump.dump_bytes = 99999999999ull;
  half_dump.dump_sha256 = std::string(64, 'a');
  half_dump.log_path = "x.log";
  CHECK(store.Save(half_dump));
  CHECK(!store.Load().has_value());
  PendingReport unknown = PendingOf(*package);
  unknown.fields.emplace_back("not_a_field", "x");
  CHECK(store.Save(unknown));
  CHECK(!store.Load().has_value());

  const fs::path other = dir / "my_notes.json";
  Put(other, "keep");
  PendingReportStore(other).Clear();
  CHECK(fs::exists(other));
  PendingReportStore(fs::path()).Clear();
  CHECK(!PendingReportStore(fs::path()).Save(PendingOf(*package)));
  CHECK(fs::exists(dir));
}

void TestReportServiceAddressPolicy() {
  std::printf("transport: wss to a host, ws only to this PC, and no credentials, query or fragment\n");
  CHECK(IsSecureReportServiceUrl("wss://reports.example.org/reports"));
  CHECK(IsSecureReportServiceUrl("wss://reports.example.org:8443/reports"));
  CHECK(IsSecureReportServiceUrl("ws://127.0.0.1:8787/reports"));
  CHECK(IsSecureReportServiceUrl("ws://localhost:8787/reports"));
  CHECK(!IsSecureReportServiceUrl("ws://reports.example.org/reports"));
  CHECK(!IsSecureReportServiceUrl("ws://192.168.0.4:8787/reports"));
  CHECK(!IsSecureReportServiceUrl("http://reports.example.org/reports"));
  CHECK(!IsSecureReportServiceUrl("wss://user:secret@reports.example.org/reports"));
  CHECK(!IsSecureReportServiceUrl("wss://reports.example.org/reports?token=abc"));
  CHECK(!IsSecureReportServiceUrl("wss://reports.example.org/reports#frag"));
  CHECK(!IsSecureReportServiceUrl("wss://reports.example.org/reports\r\nX: y"));
  CHECK(!IsSecureReportServiceUrl("wss:///reports"));
  CHECK(!IsSecureReportServiceUrl(""));

  const fs::path dir = TempDir("im2_br_address_policy");
  const GameLog log = GameLogOf(MakeLog(dir, "iron_man_2_003.log", kSession));
  const auto package = BuildIncidentPackage("The game freezes on the first level.", log, Facts(), PrivateFacts{});
  CHECK(package.has_value());
  if (!package) return;
  for (const char* bad : {"ws://reports.example.org/reports", "wss://user:secret@reports.example.org/reports", "wss://reports.example.org/reports?token=abc"}) {
    std::vector<std::string> lines;
    IncidentServiceConfig config;
    config.url = bad;
    config.log = [&](const std::string& line) { lines.push_back(line); };
    CHECK(FileIncident(config, dir, *package).outcome == IncidentOutcome::kUnreachable);
    CHECK(!ProbeServiceCapabilities(config, dir).has_value());
    CHECK(!FetchReportStatuses(config, {}).has_value());
    CHECK(NoLineHolds(lines, "secret") && NoLineHolds(lines, "token=abc"));
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// A launcher that closes and starts again

fs::path PendingFile(const Remote& remote) { return remote.user_dir / kPendingReportFile; }

void TestServiceRestartAfterLostReply(const std::string& url) {
  std::printf("restart: a report whose answer was lost is resumed after the launcher restarts, as the same report\n");
  Remote remote = MakeRemote(url, "im2_br_restart_user");
  std::vector<std::string> lines;
  remote.config.log = [&](const std::string& line) { lines.push_back(line); };
  Fixture fixture = MakeFixture("im2_br_restart_a", false);
  if (!fixture.package) return;
  const PendingReportStore store(PendingFile(remote));
  const int64_t before = StoredReports(url);

  CHECK(Control(url, "/__test/fault?drop_reply=incident.file"));
  const IncidentReceipt lost = FileIncidentDurably(remote.config, remote.user_dir, store, *fixture.package);
  CHECK(lost.outcome == IncidentOutcome::kUnreachable);
  CHECK(StoredReports(url) == before + 1);

  // The launcher ends here. Nothing but the file survives.
  const std::optional<PendingReport> found = store.Load();
  CHECK(found.has_value() && !found->Filed() && found->request_id == fixture.package->request_id);
  if (!found) return;
  const auto restored = PackageOf(*found);
  CHECK(restored.has_value());
  if (!restored) return;
  CHECK(IncidentFileMessage(1, *restored) == IncidentFileMessage(1, *fixture.package));
  CHECK(StoredReports(url) == before + 1);

  const IncidentReceipt resumed = FileIncidentDurably(remote.config, remote.user_dir, store, *restored);
  CHECK(resumed.outcome == IncidentOutcome::kSent && resumed.replayed);
  CHECK(IsIncidentTicket(resumed.ticket) && IsIncidentReceipt(resumed.credential));
  CHECK(StoredReports(url) == before + 1);
  CHECK(!fs::exists(PendingFile(remote)) && !store.Load().has_value());
  CHECK(NoLineHolds(lines, resumed.credential));

  // A report the player edited is a new report with a new key.
  const auto edited = BuildIncidentPackage("The game freezes on the second level now.", GameLogOf(fixture.log), Facts(), PrivateFacts{});
  CHECK(edited && edited->request_id != fixture.package->request_id);
  if (edited) {
    const IncidentReceipt second = FileIncidentDurably(remote.config, remote.user_dir, store, *edited);
    CHECK(second.outcome == IncidentOutcome::kSent && !second.replayed && second.ticket != resumed.ticket);
    CHECK(StoredReports(url) == before + 2);
  }
  CHECK(!fs::exists(PendingFile(remote)));
}

void TestServiceRestartKeepsStateWhileUnreachable(const std::string& url) {
  std::printf("restart: nothing is sent again by itself, and the state stays until the report is filed or discarded\n");
  Remote remote = MakeRemote("ws://127.0.0.1:1/reports", "im2_br_restart_user_b");
  Fixture fixture = MakeFixture("im2_br_restart_b", false);
  if (!fixture.package) return;
  const PendingReportStore store(PendingFile(remote));
  const int64_t before = StoredReports(url);
  CHECK(FileIncidentDurably(remote.config, remote.user_dir, store, *fixture.package).outcome == IncidentOutcome::kUnreachable);
  const auto first = store.Load();
  CHECK(first.has_value() && first->request_id == fixture.package->request_id);
  CancelToken cancelled;
  cancelled.Cancel();
  IncidentCallOptions options;
  options.cancel = &cancelled;
  CHECK(FileIncidentDurably(remote.config, remote.user_dir, store, *fixture.package, options).outcome == IncidentOutcome::kCancelled);
  CHECK(store.Load().has_value());
  CHECK(StoredReports(url) == before);

  Remote real = MakeRemote(url, "im2_br_restart_user_b2");
  const IncidentReceipt sent = FileIncidentDurably(real.config, real.user_dir, PendingReportStore(PendingFile(real)), *fixture.package);
  CHECK(sent.outcome == IncidentOutcome::kSent && !sent.replayed);
  CHECK(StoredReports(url) == before + 1);
}

void TestServiceRestartResumesInterruptedUpload(const std::string& url) {
  std::printf("restart: an interrupted crash report resumes after the restart without a second report\n");
  Remote remote = MakeRemote(url, "im2_br_restart_user_c");
  std::vector<std::string> lines;
  remote.config.log = [&](const std::string& line) { lines.push_back(line); };
  Fixture fixture = MakeFixture("im2_br_restart_c", true, 500000);
  if (!fixture.package) return;
  const PendingReportStore store(PendingFile(remote));
  const int64_t before = StoredReports(url);

  CancelToken token;
  IncidentCallOptions options;
  options.cancel = &token;
  options.progress = [&](uint64_t sent, uint64_t) {
    if (sent >= 2 * kCrashDumpChunkBytes) token.Cancel();
  };
  const IncidentReceipt first = FileIncidentDurably(remote.config, remote.user_dir, store, *fixture.package, options);
  CHECK(first.outcome == IncidentOutcome::kSent && first.dump == DumpUpload::kCancelled);
  CHECK(StoredReports(url) == before + 1);

  const auto found = store.Load();
  CHECK(found.has_value() && found->Filed() && found->ticket == first.ticket && found->receipt == first.credential);
  if (!found) return;
  const auto restored = PackageOf(*found);
  CHECK(restored && restored->dump && restored->dump->sha256 == fixture.package->dump->sha256);
  if (!restored) return;
  TrackedReport tracked;
  tracked.ticket = found->ticket;
  tracked.receipt = found->receipt;
  const auto partial = FetchSentReport(remote.config, tracked);
  CHECK(partial.has_value() && Has(partial->Value("crash_report"), "not completely received"));

  std::vector<uint64_t> seen;
  IncidentCallOptions again;
  again.progress = [&](uint64_t sent, uint64_t) { seen.push_back(sent); };
  CHECK(SendCrashDumpDurably(remote.config, remote.user_dir, store, *restored, tracked, again) == DumpUpload::kStored);
  CHECK(!seen.empty() && seen.front() >= kCrashDumpChunkBytes && seen.back() == restored->dump->bytes);
  CHECK(!fs::exists(PendingFile(remote)));
  CHECK(StoredReports(url) == before + 1);
  CHECK(NoLineHolds(lines, first.credential));
}

void TestServiceChangedDumpIsNeverAttachedToAnEarlierReport(const std::string& url) {
  std::printf("restart: a crash report that changed after the report was created is not attached, and the report stays\n");
  Remote remote = MakeRemote(url, "im2_br_restart_user_d");
  Fixture fixture = MakeFixture("im2_br_restart_d", true, 500000);
  if (!fixture.package) return;
  const PendingReportStore store(PendingFile(remote));
  const int64_t before = StoredReports(url);
  CancelToken token;
  IncidentCallOptions options;
  options.cancel = &token;
  options.progress = [&](uint64_t sent, uint64_t) {
    if (sent >= kCrashDumpChunkBytes) token.Cancel();
  };
  const IncidentReceipt first = FileIncidentDurably(remote.config, remote.user_dir, store, *fixture.package, options);
  CHECK(first.outcome == IncidentOutcome::kSent && first.dump == DumpUpload::kCancelled);
  const auto found = store.Load();
  CHECK(found.has_value());
  if (!found) return;

  Put(fixture.dump, SyntheticDump(kSession, 500000, 77));
  const auto restored = PackageOf(*found);
  CHECK(restored.has_value());
  if (!restored) return;
  TrackedReport tracked;
  tracked.ticket = found->ticket;
  tracked.receipt = found->receipt;
  CHECK(SendCrashDumpDurably(remote.config, remote.user_dir, store, *restored, tracked) == DumpUpload::kChanged);
  CHECK(!fs::exists(PendingFile(remote)));
  CHECK(StoredReports(url) == before + 1);
  const auto kept = FetchSentReport(remote.config, tracked);
  CHECK(kept.has_value() && kept->Value("description") == fixture.package->Value("description"));
  CHECK(kept && Has(kept->Value("crash_report"), "not completely received"));
  CHECK(FileIncidentDurably(remote.config, remote.user_dir, store, *restored).dump == DumpUpload::kChanged);
  CHECK(StoredReports(url) == before + 1);
}

void TestServiceOlderServicePreviewIsExact(const std::string& url) {
  std::printf("service: with an older service the preview, the request and what was sent agree; a changed service asks again\n");
  Remote remote = MakeRemote(url, "im2_br_legacy_user");
  const fs::path dir = TempDir("im2_br_legacy");
  const fs::path log = MakeLog(dir, "iron_man_2_003.log", kSession);
  Put(dir / "iron_man_2_003.dmp", SyntheticDump(kSession, 20000, 3));
  const int64_t before = StoredReports(url);
  CHECK(Control(url, "/__test/fault?legacy=1"));

  const auto probed = ProbeServiceCapabilities(remote.config, remote.user_dir);
  CHECK(probed.has_value() && probed->bug_reports && probed->schema == 1 && !probed->dump && !probed->idempotent);
  if (!probed) {
    Control(url, "/__test/fault?legacy=0");
    return;
  }
  const auto older = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, true, nullptr, &*probed);
  CHECK(older && older->negotiated && older->dump);
  CHECK(StoredReports(url) == before);
  if (older) {
    const std::string preview = IncidentPreviewText(*older);
    CHECK(!Has(preview, "Title ID") && !Has(preview, "XEX SHA-256") && Has(preview, "will not be sent"));
    const PendingReportStore store(PendingFile(remote));
    const IncidentReceipt receipt = FileIncidentDurably(remote.config, remote.user_dir, store, *older);
    CHECK(receipt.outcome == IncidentOutcome::kSent && receipt.dump == DumpUpload::kNotSupported);
    CHECK(StoredReports(url) == before + 1);
    CHECK(!fs::exists(PendingFile(remote)));
    const auto stored = FetchSentReport(remote.config, TrackedReportOf(*older, receipt));
    CHECK(stored.has_value());
    if (stored) {
      CHECK(stored->Value("title_id").empty() && stored->Value("media_id").empty() && stored->Value("xex_sha256").empty());
      CHECK(stored->Value("crash_report").empty());
      CHECK(stored->Value("description") == older->Value("description") && stored->Value("log_text") == older->Value("log_text"));
    }
    std::string stats;
    CHECK(Control(url, "/__test/stats", &stats) && Has(stats, "\"legacy_refused\":0"));

    // The service is updated between the preview and the send: what was previewed is no longer what goes out.
    CHECK(Control(url, "/__test/fault?legacy=0"));
    const IncidentReceipt changed = FileIncidentDurably(remote.config, remote.user_dir, store, *older);
    CHECK(changed.outcome == IncidentOutcome::kRefused && changed.capabilities_changed && changed.ticket.empty());
    CHECK(StoredReports(url) == before + 1);
    CHECK(!fs::exists(PendingFile(remote)));
  }
  CHECK(Control(url, "/__test/fault?legacy=0"));

  const auto current = ProbeServiceCapabilities(remote.config, remote.user_dir);
  CHECK(current.has_value() && current->schema == 2 && current->dump && current->idempotent);
  if (!current) return;
  const auto newer = BuildIncidentPackage("The game freezes on the first level.", GameLogOf(log), Facts(), PrivateFacts{}, true, nullptr, &*current);
  CHECK(newer && Has(IncidentPreviewText(*newer), "Title ID: 53450836"));
  if (!newer) return;
  const IncidentReceipt accepted = FileIncident(remote.config, remote.user_dir, *newer);
  CHECK(accepted.outcome == IncidentOutcome::kSent && accepted.dump == DumpUpload::kStored);
  CHECK(StoredReports(url) == before + 2);
}

void TestServiceUnknownBuildIsReportedWithoutAutomaticSend(const std::string& url) {
  std::printf("service: an unknown build's diagnostic travels in the log; nothing is sent until the player sends\n");
  Remote remote = MakeRemote(url, "im2_br_unknown_user");
  const fs::path dir = TempDir("im2_br_unknown_net");
  const fs::path log = dir / "iron_man_2_004.log";
  Put(log, DiagnosticLog(kSession));
  ReportFacts nothing_installed = Facts();
  nothing_installed.title_id.clear();
  nothing_installed.media_id.clear();
  nothing_installed.game_build.clear();
  nothing_installed.xex_sha256.clear();
  nothing_installed.guest = "Not installed";
  const int64_t before = StoredReports(url);
  const auto service = ProbeServiceCapabilities(remote.config, remote.user_dir);
  CHECK(service.has_value());
  if (!service) return;
  const auto package = BuildIncidentPackage("I selected a different build and it was refused.", GameLogOf(log), nothing_installed, PrivateFacts{}, false, nullptr, &*service);
  CHECK(package.has_value());
  if (!package) return;
  const std::string preview = IncidentPreviewText(*package);
  CHECK(StoredReports(url) == before);

  const IncidentReceipt receipt = FileIncident(remote.config, remote.user_dir, *package);
  CHECK(receipt.outcome == IncidentOutcome::kSent);
  CHECK(StoredReports(url) == before + 1);
  const auto stored = FetchSentReport(remote.config, TrackedReportOf(*package, receipt));
  CHECK(stored.has_value());
  if (!stored) return;
  CHECK(stored->Value("guest") == "Not installed" && stored->Value("media_id").empty() && stored->Value("title_id").empty());
  const std::string& text = stored->Value("log_text");
  CHECK(text == package->Value("log_text"));
  CHECK(Has(text, "media id: 0A1B2C3D") && Has(text, std::string("sha256: ") + kSha) && Has(text, "locator: import table"));
  CHECK(Has(preview, text));
}

}  // namespace

int main() {
  TestPackageIsWhatIsSent();
  TestUnknownFactsAreNeverInvented();
  TestOlderServiceGetsOnlyWhatItKnows();
  TestRequestIdIsPerPackage();
  TestDraftAndFactsComparison();
  TestScrubberRemovesWhatIdentifies();
  TestScrubberKeepsTechnicalInformation();
  TestPackageScrubsLogAndDescription();
  TestLargeLogIsBounded();
  TestDumpIsOfThisSession();
  TestDumpChecks();
  TestDumpMustBeRegularFile();
  TestLinkFixtureLeavesNothing();
  TestDumpRecheck();
  TestDumpIsOffUnlessAsked();
  TestChangedDumpIsNotSent();
  TestWithoutServiceNothingIsSent();
  TestOutcomeMapping();
  TestFeedbackMessage();
  TestStatusAndReadMessagesCarryReceiptsOnly();
  TestHistoryMessageSemantics();
  TestHistoryUnseenPrioritizesMessages();
  TestHistoryAnswers();
  TestHistoryPersistence();
  TestHistoryDamagedFileIsKept();
  TestHistoryRemoveAndUnavailable();
  TestStatusWireParsing();
  TestTaskCompletesAndIsTaken();
  TestTaskCancelJoinsAndDropsResult();
  TestTaskDestructorJoins();
  TestCancelRunsTheInterrupt();
  TestServiceUnreachable();
  TestHttpGetFraming();
  TestPreviewShowsOnlyWhatTheServiceAccepts();
  TestUnknownBuildDiagnosticWithoutInstall();
  TestPendingStoreRoundTrip();
  TestPendingStoreRejectsDamageAndStaysInsideItsOwnFile();
  TestReportServiceAddressPolicy();

  const std::string url = ServiceUrl();
  if (url.empty()) {
    ++g_failures;
    std::printf("  FAIL the report service tests did not run: IM2_TEST_REPORT_SERVICE is not set (use tools/test.ps1 -Group BugReportFeedback)\n");
  } else {
    TestServiceReportAndDump(url);
    TestServiceLostReply(url);
    TestServiceDumpResumesAfterLostAcknowledgement(url);
    TestServiceCancelThenResume(url);
    TestServiceFeedback(url);
    CHECK(Control(url, "/__test/fault?advance_ms=900000"));
    TestServiceRestartAfterLostReply(url);
    TestServiceRestartKeepsStateWhileUnreachable(url);
    TestServiceRestartResumesInterruptedUpload(url);
    TestServiceChangedDumpIsNeverAttachedToAnEarlierReport(url);
    TestServiceUnknownBuildIsReportedWithoutAutomaticSend(url);
    CHECK(Control(url, "/__test/fault?advance_ms=900000"));
    TestServiceOlderServicePreviewIsExact(url);
  }

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
