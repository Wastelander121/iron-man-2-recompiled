#include "incident_report.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <system_error>

#include "incident_json.h"
#include "localization/ui_text.h"
#include "online/identity.h"
#include "online/random.h"
#include "online/websocket.h"
#include "platform.h"
#include "port_version.h"
#include "updater/json.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace iron_man_2 {
namespace fs = std::filesystem;
namespace json = trg::update::json;
namespace {

constexpr std::string_view kLogPrefix = "iron_man_2_";
constexpr std::string_view kLogSuffix = ".log";
constexpr size_t kFewestLogDigits = 3, kMostLogDigits = 10;
constexpr size_t kLogsLookedAt = 200;
constexpr size_t kSessionHeadBytes = 128 * 1024;
// More than the report keeps, so that scrubbing cannot leave it short.
constexpr size_t kLogTailBytes = 256 * 1024;

// The launcher and the runtime write these.
constexpr std::string_view kGameStartMarks[] = {"Launcher closed, starting the game", "Restarted in a new window"};
constexpr std::string_view kRuntimeMarks[] = {"Runtime configuration:", "Guest memory arena mapped:", "Execution complete:"};
constexpr std::string_view kLauncherClosedMark = "Launcher closed";

constexpr char kDescriptionKey[] = "description";
constexpr char kLogTextKey[] = "log_text";
constexpr size_t kReceiptHexDigits = 64;
constexpr size_t kRequestIdBytes = 32;
constexpr int kDumpAttempts = 3;
constexpr int kMostResyncs = 8;
constexpr int kCallTimeoutMs = 20000;
constexpr size_t kDumpFrameHeaderBytes = 12;
// Fields the service only takes from report schema 2.
constexpr std::string_view kSchema2Fields[] = {"title_id", "media_id", "game_build", "xex_sha256"};
constexpr size_t kMostMetadataCharacters = 64;

struct FieldName {
  std::string_view key;
  std::string_view label;
};
constexpr FieldName kFieldNames[] = {
    {kDescriptionKey, "Description"},
    {"launcher_version", "Launcher version"},
    {"guest", "Game image"},
    {"title_id", "Title ID"},
    {"media_id", "Media ID"},
    {"game_build", "Game build"},
    {"xex_sha256", "XEX SHA-256"},
    {"platform", "Platform"},
    {"operating_system", "Operating system"},
    {"runtime", "Runtime"},
    {"log_file", "Selected log"},
    {"log_clipped", "Log shortened to its end"},
    {kLogTextKey, "Log after privacy filtering"},
};

IncidentReceipt NotSent(IncidentOutcome outcome) {
  IncidentReceipt receipt;
  receipt.outcome = outcome;
  return receipt;
}

void Say(const IncidentServiceConfig& config, const std::string& line) {
  if (config.log) config.log(line);
}

std::string StringOf(const json::Value* value) { return value && value->IsString() ? value->AsString() : std::string(); }
bool BoolOf(const json::Value* value, bool fallback) { return value && value->IsBool() ? value->AsBool() : fallback; }
int64_t Int64Of(const json::Value* value) {
  const auto number = value && value->IsNumber() ? value->AsInt64() : std::nullopt;
  return number ? *number : 0;
}

constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool IsDigits(std::string_view text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool IsGameLogName(std::string_view name) {
  if (!name.starts_with(kLogPrefix) || !name.ends_with(kLogSuffix)) return false;
  name.remove_prefix(kLogPrefix.size());
  name.remove_suffix(kLogSuffix.size());
  // A rotating sink may leave `<name>.1.log`, `<name>.2.log` beside the current file.
  if (const size_t dot = name.rfind('.'); dot != std::string_view::npos) {
    const std::string_view rotation = name.substr(dot + 1);
    if (!IsDigits(rotation) || rotation.size() > 3) return false;
    name = name.substr(0, dot);
  }
  return name.size() >= kFewestLogDigits && name.size() <= kMostLogDigits && IsDigits(name);
}

std::string ReadPart(const fs::path& file, uintmax_t offset, size_t size) {
  std::ifstream in(file, std::ios::binary);
  std::string text(size, '\0');
  in.seekg(std::streamoff(offset));
  in.read(text.data(), std::streamsize(size));
  text.resize(size_t(std::max<std::streamsize>(in.gcount(), 0)));
  return text;
}

struct Session {
  LogActivity activity = LogActivity::kLauncher;
  bool closed_in_launcher = false;
};

Session ReadSession(const fs::path& file) {
  const std::string head = ReadPart(file, 0, kSessionHeadBytes);
  const auto holds = [&](std::string_view mark) { return head.find(mark) != std::string::npos; };
  if (std::any_of(std::begin(kRuntimeMarks), std::end(kRuntimeMarks), holds)) return {LogActivity::kGameplay, false};
  if (std::any_of(std::begin(kGameStartMarks), std::end(kGameStartMarks), holds)) return {LogActivity::kGameStarted, false};
  return {LogActivity::kLauncher, holds(kLauncherClosedMark)};
}

std::time_t SystemTimeOf(fs::file_time_type written) {
  const auto system = std::chrono::system_clock::now() +
                      std::chrono::duration_cast<std::chrono::system_clock::duration>(written - fs::file_time_type::clock::now());
  return std::chrono::system_clock::to_time_t(system);
}

struct Candidate {
  fs::path path;
  std::string name;
  fs::file_time_type written;
  uintmax_t bytes = 0;
  bool running = false;
};

bool IsRunningLog(const fs::path& file, const fs::path& running_log) {
  std::error_code ec;
  return !running_log.empty() && (file == running_log || fs::equivalent(file, running_log, ec));
}

// A directory listing lags behind a file that is still open, so the running log is asked for its own size and time.
std::vector<Candidate> LogCandidates(const fs::path& folder, const fs::path& running_log) {
  std::vector<Candidate> found;
  std::error_code ec;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code entry;
    const std::string name = it->path().filename().string();
    if (!IsGameLogName(name) || !it->is_regular_file(entry) || it->is_symlink(entry)) continue;
    const bool running = IsRunningLog(it->path(), running_log);
    const uintmax_t bytes = running ? fs::file_size(it->path(), entry) : it->file_size(entry);
    const fs::file_time_type written = running ? fs::last_write_time(it->path(), entry) : it->last_write_time(entry);
    if (entry || (bytes == 0 && !running)) continue;
    found.push_back({it->path(), name, written, bytes, running});
  }
  std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) {
    if (a.running != b.running) return a.running;
    return a.written != b.written ? a.written > b.written : a.name > b.name;
  });
  return found;
}

void MarkLastGameplay(std::vector<GameLog>& logs) {
  const auto played = [](const GameLog& log) { return log.activity == LogActivity::kGameplay; };
  const auto last = std::find_if(logs.begin(), logs.end(), played);
  if (last != logs.end() && last->role == LogRole::kNone) last->role = LogRole::kLastGameplay;
  for (GameLog& log : logs) {
    if (log.role != LogRole::kNone) continue;
    if (log.activity == LogActivity::kGameplay) log.role = LogRole::kOtherGameplay;
    else if (log.activity == LogActivity::kLauncher) log.role = LogRole::kOtherLauncher;
  }
}

std::string TrimmedDescription(std::string_view text) {
  constexpr std::string_view kSpace = " \t\r\n";
  const size_t first = text.find_first_not_of(kSpace);
  if (first == std::string_view::npos) return {};
  return std::string(text.substr(first, text.find_last_not_of(kSpace) - first + 1));
}

// A metadata field the service accepts: no more than its limit, no spaces at either end.
std::string Clamped(std::string text) {
  text.resize(BytesOfCharacters(text, kMostMetadataCharacters));
  return TrimmedDescription(text);
}

#ifdef _WIN32
std::string WindowsVersionText() {
  // GetVersionEx answers with the version the manifest declares, not the running one.
  using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  const auto get_version = ntdll ? reinterpret_cast<GetVersion>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion"))) : nullptr;
  OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  if (!get_version || get_version(&version) != 0) return "Windows";
  constexpr DWORD kFirstWindows11Build = 22000;
  const char* name = version.dwMajorVersion == 10 ? (version.dwBuildNumber >= kFirstWindows11Build ? "Windows 11" : "Windows 10")
                                                  : "Windows";
  return std::string(name) + " (build " + std::to_string(version.dwBuildNumber) + ")";
}
#else
std::string LinuxDistributionText() {
  std::ifstream in("/etc/os-release");
  constexpr std::string_view kKey = "PRETTY_NAME=";
  for (std::string line; std::getline(in, line);) {
    if (!line.starts_with(kKey)) continue;
    std::string value = line.substr(kKey.size());
    std::erase(value, '"');
    return value;
  }
  return {};
}
#endif

std::string Envelope(std::string_view op, int seq, std::string_view fields = {}) {
  return "{\"op\":" + JsonQuote(op) + ",\"seq\":" + std::to_string(seq) + std::string(fields) + "}";
}

class Watchdog {
 public:
  Watchdog(std::shared_ptr<online::WebSocket> socket, int timeout_ms)
      : socket_(std::move(socket)), thread_([this, timeout_ms] {
          std::unique_lock<std::mutex> lock(mutex_);
          if (!wake_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return done_; })) socket_->close();
        }) {}

  ~Watchdog() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      done_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

 private:
  std::shared_ptr<online::WebSocket> socket_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool done_ = false;
  std::thread thread_;
};

class ServiceSession {
 public:
  bool Connect(const std::string& url, std::string* error, CancelToken* cancel = nullptr) {
    if (!IsSecureReportServiceUrl(url)) {
      if (error) *error = "the report service address must be wss://, or ws:// to this PC only";
      return false;
    }
    socket_ = std::shared_ptr<online::WebSocket>(online::WebSocket::connect(url, 8000, error));
    if (socket_ && cancel) {
      cancel_ = cancel;
      cancel->SetInterrupt([socket = socket_] { socket->close(); });
    }
    return socket_ != nullptr;
  }

  bool Cancelled() const { return cancel_ && cancel_->Cancelled(); }

  // Sends one binary message and waits for the service's acknowledgement of it.
  std::optional<json::Value> CallBinary(const std::vector<uint8_t>& frame, std::string* code) {
    if (!socket_ || !socket_->send_binary(frame.data(), frame.size())) {
      if (code) *code = "unreachable";
      return std::nullopt;
    }
    Watchdog watchdog(socket_, kCallTimeoutMs);
    for (int frames = 0; frames < 200; ++frames) {
      std::string text;
      bool binary = false;
      if (!socket_->receive(text, binary) || binary) {
        if (code) *code = "timeout";
        return std::nullopt;
      }
      const std::optional<json::Value> root = json::Parse(text);
      if (!root || !root->IsObject() || StringOf(root->Find("dump")) != "chunk") continue;
      if (code) *code = StringOf(root->Find("code"));
      return root;
    }
    if (code) *code = "timeout";
    return std::nullopt;
  }

  std::optional<json::Value> Call(std::string_view op, std::string_view fields, std::string* code) {
    const int seq = TakeSeq();
    return CallRaw(Envelope(op, seq, fields), seq, code);
  }

  std::optional<json::Value> CallRaw(const std::string& message, int seq, std::string* code) {
    if (!socket_) {
      if (code) *code = "unreachable";
      return std::nullopt;
    }
    if (!socket_->send_text(message)) {
      if (code) *code = "unreachable";
      return std::nullopt;
    }
    Watchdog watchdog(socket_, kCallTimeoutMs);
    for (int frames = 0; frames < 200; ++frames) {
      std::string text;
      bool binary = false;
      if (!socket_->receive(text, binary) || binary) {
        if (code) *code = Cancelled() ? "cancelled" : "timeout";
        return std::nullopt;
      }
      const std::optional<json::Value> root = json::Parse(text);
      if (!root || !root->IsObject()) continue;
      const json::Value* re = root->Find("re");
      if (!re || !re->IsNumber() || re->AsInt64().value_or(-1) != seq) continue;  // an event sent while waiting
      if (code) *code = StringOf(root->Find("code"));
      return root;
    }
    if (code) *code = "timeout";
    return std::nullopt;
  }

  int TakeSeq() { return next_seq_++; }

  void Close() {
    if (cancel_) cancel_->ClearInterrupt();
    if (socket_) socket_->close();
    socket_.reset();
  }

  ~ServiceSession() { Close(); }

 private:
  std::shared_ptr<online::WebSocket> socket_;
  CancelToken* cancel_ = nullptr;
  int next_seq_ = 1;
};

std::string HelloBody(const online::Identity& identity) {
  std::string fields = ",\"proto\":" + std::to_string(4);
  fields += ",\"game\":" + JsonQuote("iron-man-2");
  fields += ",\"player\":" + JsonQuote(identity.player_id);
  fields += ",\"token\":" + JsonQuote(identity.token);
  fields += ",\"guest\":" + JsonQuote("base");
  fields += ",\"build\":" + std::to_string(1);
  fields += ",\"name\":\"Player\"";
  fields += ",\"version\":" + JsonQuote(PortVersion());
#if defined(_WIN32)
  fields += ",\"platform\":\"Windows\"";
#else
  fields += ",\"platform\":\"Linux\"";
#endif
  fields += ",\"presence\":false,\"relay\":false";
  return fields;
}

std::vector<ReportStatus> StatusesOf(const json::Value& answer) {
  std::vector<ReportStatus> statuses;
  const json::Value* list = answer.Find("reports");
  if (!list || !list->IsArray()) return statuses;
  for (const json::Value& entry : list->AsArray()) {
    if (!entry.IsObject()) continue;
    statuses.push_back({StringOf(entry.Find("ticket")), StringOf(entry.Find("status")), Int64Of(entry.Find("status_updated_at")),
                        StringOf(entry.Find("fixed_version")), StringOf(entry.Find("player_message")),
                        Int64Of(entry.Find("message_updated_at")), StringOf(entry.Find("test_feedback"))});
  }
  return statuses;
}

bool HasFacts(const ServiceCapabilities& service) { return service.schema >= 2; }

bool IsSchema2Field(std::string_view key) {
  return std::find(std::begin(kSchema2Fields), std::end(kSchema2Fields), key) != std::end(kSchema2Fields);
}

bool SentTo(const IncidentField& field, const ServiceCapabilities& service) { return !IsSchema2Field(field.key) || HasFacts(service); }

IncidentPackage ReportOf(const json::Value* report) {
  IncidentPackage package;
  if (!report || !report->IsObject()) return package;
  for (const FieldName& name : kFieldNames) {
    // A report filed with an older schema never held these fields.
    if (IsSchema2Field(name.key) && !report->Find(name.key)) continue;
    package.fields.push_back({name.key, name.label, StringOf(report->Find(name.key))});
  }
  const std::string dump_status = StringOf(report->Find("dump_status"));
  if (dump_status == "stored" || dump_status == "uploading") {
    const std::string file = StringOf(report->Find("dump_file"));
    const std::string size = LogSizeText(uintmax_t(std::max<int64_t>(Int64Of(report->Find("dump_bytes")), 0)));
    package.fields.push_back({"crash_report", "Crash report",
                              file + " (" + size + ")" + (dump_status == "stored" ? "" : std::string(" - ") + Tr("not completely received"))});
  }
  return package;
}

std::string NewRequestId() { return online::RandomHex(kRequestIdBytes); }

std::string SafeVersion(std::string_view text) {
  std::string clean;
  for (const char c : text) {
    const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (alnum || (!clean.empty() && (c == '.' || c == '+' || c == '-'))) clean += c;
    if (clean.size() == 32) break;
  }
  return clean;
}

}  // namespace

std::vector<GameLog> FindGameLogs(const fs::path& folder, const fs::path& running_log, size_t most) {
  std::vector<GameLog> logs;
  std::vector<Candidate> candidates = LogCandidates(folder, running_log);
  if (candidates.size() > kLogsLookedAt) candidates.resize(kLogsLookedAt);
  for (const Candidate& candidate : candidates) {
    if (logs.size() == most) break;
    const Session session = ReadSession(candidate.path);
    // A session that ended without closing the launcher stays: that is what a launcher crash leaves.
    if (session.closed_in_launcher && !candidate.running) continue;
    LogRole role = LogRole::kNone;
    if (candidate.running) {
      role = session.activity == LogActivity::kGameplay ? LogRole::kCurrentGameplay : LogRole::kCurrentLauncher;
    }
    logs.push_back({candidate.path, candidate.name, SystemTimeOf(candidate.written), candidate.bytes, session.activity, role});
  }
  MarkLastGameplay(logs);
  return logs;
}

size_t DefaultGameLog(const std::vector<GameLog>& logs) {
  const auto started = std::find_if(logs.begin(), logs.end(), [](const GameLog& log) { return log.activity != LogActivity::kLauncher; });
  if (started != logs.end()) return size_t(started - logs.begin());
  const auto earlier = std::find_if(logs.begin(), logs.end(), [](const GameLog& log) {
    return log.role != LogRole::kCurrentLauncher && log.role != LogRole::kCurrentGameplay;
  });
  return earlier == logs.end() ? 0 : size_t(earlier - logs.begin());
}

const char* LogRoleText(LogRole role) {
  switch (role) {
    case LogRole::kCurrentLauncher: return "Current launcher session";
    case LogRole::kCurrentGameplay: return "Current session \xC2\xB7 Launcher + gameplay";
    case LogRole::kLastGameplay: return "Last gameplay";
    case LogRole::kOtherGameplay: return "Gameplay session";
    case LogRole::kOtherLauncher: return "Launcher only";
    case LogRole::kNone: break;
  }
  return nullptr;
}

const char* PreviewButtonText(bool preview_open) { return preview_open ? "Close preview" : "Open preview"; }

std::string LogDateText(std::time_t written, bool portuguese) {
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &written);
#else
  localtime_r(&written, &local);
#endif
  char text[40];
  if (portuguese) {
    std::snprintf(text, sizeof(text), "%02d/%02d/%04d %02d:%02d", local.tm_mday, local.tm_mon + 1, local.tm_year + 1900,
                  local.tm_hour, local.tm_min);
  } else {
    std::snprintf(text, sizeof(text), "%s %d, %04d %02d:%02d", kMonths[std::clamp(local.tm_mon, 0, 11)], local.tm_mday,
                  local.tm_year + 1900, local.tm_hour, local.tm_min);
  }
  return text;
}

std::string LogSizeText(uintmax_t bytes) {
  constexpr uintmax_t kKilobyte = 1024, kMegabyte = kKilobyte * 1024;
  char text[32];
  if (bytes < kMegabyte) {
    std::snprintf(text, sizeof(text), "%llu KB", static_cast<unsigned long long>(std::max<uintmax_t>(1, (bytes + kKilobyte / 2) / kKilobyte)));
  } else {
    std::snprintf(text, sizeof(text), "%.1f MB", double(bytes) / double(kMegabyte));
  }
  return text;
}

size_t BytesOfCharacters(std::string_view text, size_t most) {
  size_t characters = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) continue;
    if (characters == most) return i;
    ++characters;
  }
  return text.size();
}

size_t CountCharacters(std::string_view text) {
  return size_t(std::count_if(text.begin(), text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

DraftProblem CheckDraft(std::string_view description, bool has_log) {
  if (CountCharacters(TrimmedDescription(description)) < kFewestDescriptionCharacters) return DraftProblem::kDescriptionTooShort;
  return has_log ? DraftProblem::kNone : DraftProblem::kNoLog;
}

std::string OperatingSystemText() {
#ifdef _WIN32
  return WindowsVersionText();
#else
  const std::string distribution = LinuxDistributionText();
  return distribution.empty() ? "Linux" : "Linux: " + distribution;
#endif
}

const std::string& IncidentPackage::Value(std::string_view key) const {
  static const std::string missing;
  const auto found = std::find_if(fields.begin(), fields.end(), [&](const IncidentField& field) { return field.key == key; });
  return found == fields.end() ? missing : found->value;
}

std::string LastBytes(std::string_view text, size_t most) {
  if (text.size() <= most) return std::string(text);
  std::string_view tail = text.substr(text.size() - most);
  const size_t line = tail.find('\n');
  if (line != std::string_view::npos && line + 1 < tail.size()) tail.remove_prefix(line + 1);
  return std::string(tail);
}

ServiceCapabilities CurrentCapabilities() {
  ServiceCapabilities service;
  service.bug_reports = true;
  service.schema = 2;
  service.feedback = true;
  service.dump = true;
  service.idempotent = true;
  return service;
}

std::optional<IncidentPackage> BuildIncidentPackage(std::string_view description, const GameLog& log, const ReportFacts& facts,
                                                    const PrivateFacts& private_facts, bool attach_crash_dump,
                                                    DumpProblem* dump_problem, const ServiceCapabilities* service) {
  if (dump_problem) *dump_problem = DumpProblem::kNone;
  std::error_code ec;
  const uintmax_t size = fs::file_size(log.path, ec);
  if (ec || size == 0) return std::nullopt;
  const uintmax_t offset = size > kLogTailBytes ? size - kLogTailBytes : 0;
  std::string raw = ReadPart(log.path, offset, size_t(size - offset));
  if (raw.empty()) return std::nullopt;
  if (offset > 0) {
    const size_t line = raw.find('\n');
    if (line != std::string::npos) raw.erase(0, line + 1);
  }
  const std::string scrubbed = ScrubText(raw, private_facts);
  std::string text = LastBytes(scrubbed, kMostLogBytes);
  if (text.find_first_not_of(" \t\n") == std::string::npos) return std::nullopt;
  const bool clipped = offset > 0 || text.size() < scrubbed.size();

  std::string summary = TrimmedDescription(ScrubText(TrimmedDescription(description), private_facts));
  summary.resize(BytesOfCharacters(summary, kMostDescriptionCharacters));
  summary = TrimmedDescription(summary);
  if (CountCharacters(summary) < kFewestDescriptionCharacters) return std::nullopt;

  std::string values[] = {std::move(summary),
                          Clamped(facts.launcher_version),
                          Clamped(facts.guest),
                          Clamped(facts.title_id),
                          Clamped(facts.media_id),
                          Clamped(facts.game_build),
                          Clamped(facts.xex_sha256),
                          Clamped(facts.platform),
                          Clamped(facts.operating_system),
                          Clamped(facts.runtime),
                          log.name,
                          clipped ? "yes" : "no",
                          std::move(text)};
  IncidentPackage package;
  for (size_t i = 0; i < std::size(kFieldNames); ++i) {
    package.fields.push_back({kFieldNames[i].key, kFieldNames[i].label, std::move(values[i])});
  }
  package.request_id = NewRequestId();
  package.log_path = log.path;
  if (service) {
    package.service = *service;
    package.negotiated = true;
  }
  if (attach_crash_dump) {
    DumpLookup lookup = FindCrashDump(log.path);
    if (lookup.problem == DumpProblem::kNone) package.dump = std::move(lookup.dump);
    if (dump_problem) *dump_problem = lookup.problem;
  }
  return package;
}

IncidentPackage SentReportOf(std::string_view report_json) {
  const std::optional<json::Value> root = json::Parse(report_json);
  return ReportOf(root && root->IsObject() ? root->Find("report") : nullptr);
}

std::string IncidentPreviewText(const IncidentPackage& package) {
  std::string out;
  for (const IncidentField& field : package.fields) {
    if (!SentTo(field, package.service)) continue;
    const std::string label = Tr(std::string(field.label));
    if (field.key == kDescriptionKey || field.key == kLogTextKey) {
      out += (out.empty() ? "" : "\n") + label + ":\n" + field.value + "\n";
      if (field.key == kDescriptionKey) out += "\n";
    } else {
      out += label + ": " + (field.value.empty() ? "-" : field.value) + "\n";
    }
  }
  if (package.dump && package.service.dump) {
    out += "\n" + std::string(Tr("Crash report")) + ": " + package.dump->file + " (" + LogSizeText(package.dump->bytes) + ")\n";
    out += std::string(Tr("A crash report holds program memory and a list of loaded files. It is not privacy-filtered and is sent only because you chose to.")) + "\n";
  } else if (package.dump) {
    out += "\n" + std::string(Tr("The online service cannot take crash reports yet, so the crash report will not be sent.")) + "\n";
  }
  return out;
}

bool SameReportContent(const IncidentPackage& package, const ServiceCapabilities& a, const ServiceCapabilities& b) {
  return HasFacts(a) == HasFacts(b) && (!package.dump || a.dump == b.dump);
}

std::string IncidentRequestFields(const IncidentPackage& package, const ServiceCapabilities& service) {
  std::string body;
  for (const IncidentField& field : package.fields) {
    if (!SentTo(field, service)) continue;
    if (!body.empty()) body += ',';
    body += JsonQuote(field.key) + ':' + JsonQuote(field.value);
  }
  if (service.idempotent && !package.request_id.empty()) body += ",\"request_id\":" + JsonQuote(package.request_id);
  if (service.dump && package.dump) {
    body += ",\"dump_file\":" + JsonQuote(package.dump->file);
    body += ",\"dump_bytes\":" + std::to_string(package.dump->bytes);
    body += ",\"dump_sha256\":" + JsonQuote(package.dump->sha256);
  }
  return "," + body;
}

IncidentOutcome IncidentOutcomeOf(const std::string& code) {
  if (code == "ok") return IncidentOutcome::kSent;
  if (code == "incident_hourly_limit" || code == "limit") return IncidentOutcome::kRecentLimit;
  if (code == "incident_daily_limit") return IncidentOutcome::kDailyLimit;
  if (code == "bad_request" || code == "too_large") return IncidentOutcome::kRefused;
  if (code == "link_lost" || code == "unreachable" || code == "timeout") return IncidentOutcome::kUnreachable;
  if (code == "cancelled") return IncidentOutcome::kCancelled;
  if (code == "request_conflict") return IncidentOutcome::kRefused;
  return IncidentOutcome::kServiceError;
}

const char* IncidentLimitTitle(IncidentOutcome outcome) {
  if (outcome == IncidentOutcome::kRecentLimit) return "Too many reports were sent recently";
  if (outcome == IncidentOutcome::kDailyLimit) return "Daily report limit reached";
  return nullptr;
}

bool IsIncidentTicket(std::string_view text) {
  constexpr std::string_view kPrefix = "IM2-";
  constexpr std::string_view kAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  if (!text.starts_with(kPrefix) || text.size() != kPrefix.size() + 6) return false;
  return std::all_of(text.begin() + kPrefix.size(), text.end(),
                     [&](char c) { return kAlphabet.find(c) != std::string_view::npos; });
}

bool IsIncidentReceipt(std::string_view text) {
  return text.size() == kReceiptHexDigits &&
         std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

TrackedReport TrackedReportOf(const IncidentPackage& package, const IncidentReceipt& receipt) {
  TrackedReport report;
  report.ticket = receipt.ticket;
  report.receipt = receipt.credential;
  report.submitted_at = receipt.submitted_at;
  report.status_updated_at = receipt.submitted_at;
  report.description = package.Value(kDescriptionKey);
  report.log_file = package.Value("log_file");
  report.launcher_version = package.Value("launcher_version");
  report.guest = package.Value("guest");
  report.platform = package.Value("platform");
  report.operating_system = package.Value("operating_system");
  return report;
}

std::string IncidentStatusRequest(const std::vector<TrackedReport>& reports) {
  std::string list;
  for (size_t i = 0; i < std::min<size_t>(reports.size(), kMostTrackedReports); ++i) {
    if (!list.empty()) list += ',';
    list += "{\"ticket\":" + JsonQuote(reports[i].ticket) + ",\"receipt\":" + JsonQuote(reports[i].receipt) + "}";
  }
  return ",\"reports\":[" + list + "]";
}

std::string IncidentReadRequest(const TrackedReport& report) {
  return ",\"ticket\":" + JsonQuote(report.ticket) + ",\"receipt\":" + JsonQuote(report.receipt);
}

std::string IncidentFileMessage(int seq, const IncidentPackage& package, const ServiceCapabilities& service) {
  return Envelope(kIncidentOperation, seq, IncidentRequestFields(package, service));
}

std::string IncidentStatusMessage(int seq, const std::vector<TrackedReport>& reports) {
  return Envelope(kIncidentStatusOperation, seq, IncidentStatusRequest(reports));
}

std::string IncidentReadMessage(int seq, const TrackedReport& report) {
  return Envelope(kIncidentReadOperation, seq, IncidentReadRequest(report));
}

std::vector<ReportStatus> ReadReportStatuses(std::string_view answer) {
  const std::optional<json::Value> root = json::Parse(answer);
  return root && root->IsObject() ? StatusesOf(*root) : std::vector<ReportStatus>{};
}

IncidentServiceConfig ConfiguredIncidentService() {
  IncidentServiceConfig config;
  std::string url;
#ifdef IM2_BUG_REPORT_URL
  url = IM2_BUG_REPORT_URL;
#endif
#ifdef IM2_TEST_BUILD
  // Tests never reach the published service: only the loopback service tools/test.ps1 starts.
#if defined(_WIN32)
  char* value = nullptr;
  size_t value_size = 0;
  if (_dupenv_s(&value, &value_size, "IM2_TEST_REPORT_SERVICE") == 0 && value) {
    url = value;
    std::free(value);
  } else {
    url.clear();
  }
#else
  const char* test_service = std::getenv("IM2_TEST_REPORT_SERVICE");
  url = test_service ? test_service : "";
#endif
#endif
  if (url.empty() || IsSecureReportServiceUrl(url)) config.url = std::move(url);
  return config;
}

bool IsSecureReportServiceUrl(std::string_view url) {
  if (url.find_first_of("@?# \t\r\n\\") != std::string_view::npos) return false;
  online::WsUrl parts;
  if (!online::parse_ws_url(std::string(url), parts, nullptr)) return false;
  return parts.tls || parts.host == "localhost" || parts.host == "127.0.0.1";
}

bool IsReportFieldKey(std::string_view key) {
  return std::any_of(std::begin(kFieldNames), std::end(kFieldNames), [&](const FieldName& name) { return name.key == key; });
}

PendingReport PendingOf(const IncidentPackage& package) {
  PendingReport pending;
  pending.request_id = package.request_id;
  for (const IncidentField& field : package.fields) pending.fields.emplace_back(std::string(field.key), field.value);
  pending.schema = package.service.schema;
  pending.dump_capable = package.service.dump;
  pending.idempotent = package.service.idempotent;
  pending.negotiated = package.negotiated;
  pending.log_path = Utf8(package.log_path);
  if (package.dump) {
    pending.has_dump = true;
    pending.dump_path = Utf8(package.dump->path);
    pending.dump_file = package.dump->file;
    pending.dump_bytes = package.dump->bytes;
    pending.dump_sha256 = package.dump->sha256;
  }
  return pending;
}

std::optional<IncidentPackage> PackageOf(const PendingReport& pending) {
  if (pending.request_id.empty()) return std::nullopt;
  IncidentPackage package;
  for (const FieldName& name : kFieldNames) {
    const auto found = std::find_if(pending.fields.begin(), pending.fields.end(), [&](const auto& field) { return field.first == name.key; });
    package.fields.push_back({name.key, name.label, found == pending.fields.end() ? std::string() : found->second});
  }
  package.request_id = pending.request_id;
  package.log_path = PathFromUtf8(pending.log_path);
  package.service = CurrentCapabilities();
  package.service.schema = pending.schema;
  package.service.dump = pending.dump_capable;
  package.service.idempotent = pending.idempotent;
  package.negotiated = pending.negotiated;
  if (pending.has_dump) {
    package.dump = CrashDump{PathFromUtf8(pending.dump_path), pending.dump_file, pending.dump_bytes, pending.dump_sha256};
  }
  return package;
}

namespace {

ServiceCapabilities CapabilitiesOf(const json::Value& greeted) {
  ServiceCapabilities service;
  const json::Value* capabilities = greeted.Find("capabilities");
  if (!capabilities || !capabilities->IsObject()) return service;
  service.bug_reports = BoolOf(capabilities->Find("bug_reports"), false);
  const int64_t schema = Int64Of(capabilities->Find("report_schema"));
  service.schema = schema >= 2 ? int(std::min<int64_t>(schema, 2)) : 1;
  service.feedback = BoolOf(capabilities->Find("incident_feedback"), false);
  service.dump = BoolOf(capabilities->Find("incident_dump"), false);
  service.idempotent = BoolOf(capabilities->Find("incident_idempotent"), false);
  const int64_t chunk = Int64Of(capabilities->Find("dump_chunk_bytes"));
  if (chunk > 0) service.chunk_bytes = size_t(std::min<int64_t>(chunk, int64_t(kCrashDumpChunkBytes)));
  return service;
}

// Connects and signs in. The outcome says why not; `service` holds what the service announced.
IncidentOutcome OpenSession(const IncidentServiceConfig& config, const fs::path& user_dir, const IncidentCallOptions& options,
                            ServiceSession& session, ServiceCapabilities& service) {
  if (config.url.empty()) return IncidentOutcome::kNotSupported;
  if (options.cancel && options.cancel->Cancelled()) return IncidentOutcome::kCancelled;
  const online::Identity identity = online::LoadOrCreateIdentity(user_dir);
  if (!identity.ok()) {
    Say(config, "Bug report: no online identity (" + identity.error + ")");
    return IncidentOutcome::kServiceError;
  }
  std::string error, code;
  if (!session.Connect(config.url, &error, options.cancel)) {
    Say(config, "Bug report: no session: " + error);
    return session.Cancelled() ? IncidentOutcome::kCancelled : IncidentOutcome::kUnreachable;
  }
  const std::optional<json::Value> greeted = session.Call("hello", HelloBody(identity), &code);
  if (!greeted) {
    Say(config, "Bug report: no session: " + code);
    return IncidentOutcomeOf(code);
  }
  if (code != "ok") {
    Say(config, "Bug report: session refused (" + code + ")");
    return IncidentOutcomeOf(code);
  }
  service = CapabilitiesOf(*greeted);
  if (!service.bug_reports) {
    Say(config, "Bug report: the service takes no reports");
    return IncidentOutcome::kNotSupported;
  }
  return IncidentOutcome::kSent;
}

struct DumpPass {
  bool retry = false;
  DumpUpload result = DumpUpload::kFailed;
};

std::string DumpClaimFields(const std::string& ticket, const std::string& receipt) {
  return ",\"ticket\":" + JsonQuote(ticket) + ",\"receipt\":" + JsonQuote(receipt);
}

std::vector<uint8_t> DumpFrame(uint64_t offset, const std::vector<char>& data, size_t size) {
  std::vector<uint8_t> frame(kDumpFrameHeaderBytes + size);
  frame[0] = 'D';
  frame[1] = 'I';
  frame[2] = 2;
  frame[3] = 1;
  for (int i = 0; i < 8; ++i) frame[4 + i] = uint8_t(offset >> (56 - 8 * i));
  std::memcpy(frame.data() + kDumpFrameHeaderBytes, data.data(), size);
  return frame;
}

// One pass over an open upload: asks where the service is, sends from there, finishes. `retry` asks for another pass on a new
// connection, which is what a lost link calls for.
DumpPass UploadPass(ServiceSession& session, const ServiceCapabilities& service, const IncidentCallOptions& options,
                    const fs::path& log_path, const CrashDump& dump, const std::string& ticket, const std::string& receipt) {
  if (RecheckCrashDump(log_path, dump) != DumpProblem::kNone) return {false, DumpUpload::kChanged};
  const auto progress = [&](uint64_t sent) {
    if (options.progress) options.progress(sent, dump.bytes);
  };
  std::string code;
  const std::optional<json::Value> opened = session.Call(kIncidentDumpOperation, DumpClaimFields(ticket, receipt), &code);
  if (!opened) return {!session.Cancelled(), session.Cancelled() ? DumpUpload::kCancelled : DumpUpload::kFailed};
  if (code != "ok") return {false, DumpUpload::kFailed};
  if (StringOf(opened->Find("state")) == "stored") {
    progress(dump.bytes);
    return {false, DumpUpload::kStored};
  }
  uint64_t offset = uint64_t(std::max<int64_t>(Int64Of(opened->Find("offset")), 0));
  if (offset > dump.bytes) return {false, DumpUpload::kFailed};
  const size_t chunk = std::clamp<size_t>(service.chunk_bytes, 1, kCrashDumpChunkBytes);
  std::ifstream in(dump.path, std::ios::binary);
  if (!in) return {false, DumpUpload::kChanged};
  std::vector<char> data(chunk);
  int resyncs = 0;
  progress(offset);
  while (offset < dump.bytes) {
    if (session.Cancelled()) return {false, DumpUpload::kCancelled};
    const size_t size = size_t(std::min<uint64_t>(chunk, dump.bytes - offset));
    in.clear();
    in.seekg(std::streamoff(offset));
    in.read(data.data(), std::streamsize(size));
    if (size_t(in.gcount()) != size) return {false, DumpUpload::kChanged};
    const std::optional<json::Value> ack = session.CallBinary(DumpFrame(offset, data, size), &code);
    if (!ack) return {!session.Cancelled(), session.Cancelled() ? DumpUpload::kCancelled : DumpUpload::kFailed};
    const uint64_t held = uint64_t(std::max<int64_t>(Int64Of(ack->Find("offset")), 0));
    if (code == "wrong_offset" && resyncs++ < kMostResyncs && held <= dump.bytes) {
      offset = held;
      progress(offset);
      continue;
    }
    if (code != "ok" || held != offset + size) return {false, DumpUpload::kFailed};
    offset = held;
    progress(offset);
  }
  const std::optional<json::Value> ended = session.Call(kIncidentDumpEndOperation, DumpClaimFields(ticket, receipt), &code);
  if (!ended) return {!session.Cancelled(), session.Cancelled() ? DumpUpload::kCancelled : DumpUpload::kFailed};
  if (code == "ok") return {false, DumpUpload::kStored};
  if (code == "dump_incomplete") return {true, DumpUpload::kFailed};
  if (code == "dump_corrupt" || code == "not_minidump") return {false, DumpUpload::kChanged};
  return {false, DumpUpload::kFailed};
}

// Sends the dump over `session`, then over new connections for as long as the attempts last. Never files a report.
DumpUpload UploadDump(const IncidentServiceConfig& config, const fs::path& user_dir, const IncidentCallOptions& options,
                      ServiceSession& session, const ServiceCapabilities& first_service, const fs::path& log_path,
                      const CrashDump& dump, const std::string& ticket, const std::string& receipt) {
  ServiceCapabilities service = first_service;
  for (int attempt = 0; attempt < kDumpAttempts; ++attempt) {
    if (options.cancel && options.cancel->Cancelled()) return DumpUpload::kCancelled;
    if (attempt > 0) {
      session.Close();
      const IncidentOutcome opened = OpenSession(config, user_dir, options, session, service);
      if (opened == IncidentOutcome::kCancelled) return DumpUpload::kCancelled;
      if (opened != IncidentOutcome::kSent) continue;
      if (!service.dump) return DumpUpload::kNotSupported;
    }
    const DumpPass pass = UploadPass(session, service, options, log_path, dump, ticket, receipt);
    if (!pass.retry) {
      Say(config, pass.result == DumpUpload::kStored ? "Bug report: crash report stored" : "Bug report: crash report not stored");
      return pass.result;
    }
  }
  Say(config, "Bug report: crash report not stored");
  return DumpUpload::kFailed;
}

}  // namespace

const char* TestResultName(TestResult result) { return result == TestResult::kFixed ? "fixed" : "not_fixed"; }

FeedbackOutcome FeedbackOutcomeOf(const std::string& code) {
  if (code == "ok") return FeedbackOutcome::kRecorded;
  if (code == "stale_request") return FeedbackOutcome::kStale;
  if (code == "already_answered") return FeedbackOutcome::kAlreadyAnswered;
  if (code == "not_found") return FeedbackOutcome::kNotFound;
  // A service from before the feedback request does not know its operation.
  if (code == "bad_request") return FeedbackOutcome::kNotSupported;
  if (code == "link_lost" || code == "unreachable" || code == "timeout" || code == "cancelled") return FeedbackOutcome::kUnreachable;
  return FeedbackOutcome::kServiceError;
}

std::string IncidentFeedbackMessage(int seq, const TrackedReport& report, TestResult result, const ReportFacts& facts) {
  std::string fields = ",\"ticket\":" + JsonQuote(report.ticket) + ",\"receipt\":" + JsonQuote(report.receipt);
  fields += ",\"revision\":" + std::to_string(report.status_updated_at);
  fields += ",\"result\":" + JsonQuote(TestResultName(result));
  fields += ",\"launcher_version\":" + JsonQuote(SafeVersion(facts.launcher_version));
  fields += ",\"game_build\":" + JsonQuote(Clamped(facts.game_build));
  return Envelope(kIncidentFeedbackOperation, seq, fields);
}

FeedbackReceipt SendTestFeedback(const IncidentServiceConfig& config, const TrackedReport& report, TestResult result,
                                 const ReportFacts& facts, const IncidentCallOptions& options) {
  FeedbackReceipt receipt;
  if (config.url.empty()) {
    receipt.outcome = FeedbackOutcome::kNotSupported;
    return receipt;
  }
  ServiceSession session;
  std::string error, code;
  if (!session.Connect(config.url, &error, options.cancel)) {
    receipt.outcome = FeedbackOutcome::kUnreachable;
    return receipt;
  }
  const int seq = session.TakeSeq();
  const std::optional<json::Value> answer = session.CallRaw(IncidentFeedbackMessage(seq, report, result, facts), seq, &code);
  session.Close();
  receipt.outcome = FeedbackOutcomeOf(code);
  if (answer && receipt.outcome == FeedbackOutcome::kRecorded) {
    const json::Value* state = answer->Find("state");
    receipt.test_feedback = state && state->IsObject() ? StringOf(state->Find("test_feedback")) : std::string();
    if (receipt.test_feedback != "fixed" && receipt.test_feedback != "not_fixed") receipt.outcome = FeedbackOutcome::kServiceError;
  }
  Say(config, receipt.outcome == FeedbackOutcome::kRecorded ? "Bug report: test answer recorded"
                                                              : "Bug report: test answer not recorded (" + code + ")");
  return receipt;
}

IncidentReceipt FileIncident(const IncidentServiceConfig& config, const fs::path& user_dir, const IncidentPackage& package,
                             const IncidentCallOptions& options) {
  if (config.url.empty()) return NotSent(IncidentOutcome::kNotSupported);
  if (package.dump && RecheckCrashDump(package.log_path, *package.dump) != DumpProblem::kNone) {
    // The player agreed to this exact file; another one needs a new preview.
    IncidentReceipt receipt = NotSent(IncidentOutcome::kRefused);
    receipt.dump = DumpUpload::kChanged;
    return receipt;
  }
  ServiceSession session;
  ServiceCapabilities service;
  const IncidentOutcome opened = OpenSession(config, user_dir, options, session, service);
  if (opened != IncidentOutcome::kSent) return NotSent(opened);
  if (!SameReportContent(package, package.service, service)) {
    Say(config, "Bug report: the service accepts something other than what was previewed; nothing was sent");
    IncidentReceipt receipt = NotSent(IncidentOutcome::kRefused);
    receipt.capabilities_changed = true;
    return receipt;
  }
  const int seq = session.TakeSeq();
  const std::string message = IncidentFileMessage(seq, package, service);
  const std::optional<json::Value> parsed = json::Parse(message);
  if (!parsed || !parsed->IsObject()) {
    Say(config, "Bug report: the report request was not valid JSON");
    return NotSent(IncidentOutcome::kServiceError);
  }
  std::string code;
  const std::optional<json::Value> answer = session.CallRaw(message, seq, &code);
  if (!answer || code != "ok") {
    Say(config, "Bug report: not accepted (" + code + ")");
    return NotSent(IncidentOutcomeOf(code));
  }
  const std::string ticket = StringOf(answer->Find("ticket"));
  if (!IsIncidentTicket(ticket)) {
    Say(config, "Bug report: the service sent no valid report id");
    return NotSent(IncidentOutcome::kServiceError);
  }
  const std::string credential = StringOf(answer->Find("receipt"));
  if (!IsIncidentReceipt(credential)) {
    Say(config, "Bug report: the service sent no valid receipt");
    return NotSent(IncidentOutcome::kServiceError);
  }
  IncidentReceipt receipt{IncidentOutcome::kSent, ticket, credential, Int64Of(answer->Find("submitted_at"))};
  receipt.replayed = BoolOf(answer->Find("replayed"), false);
  Say(config, "Bug report: sent as " + ticket);
  if (options.on_filed) options.on_filed(ticket, credential, receipt.submitted_at);
  if (package.dump) {
    if (!service.dump) {
      receipt.dump = DumpUpload::kNotSupported;
    } else if (StringOf(answer->Find("dump_status")) == "stored") {
      receipt.dump = DumpUpload::kStored;
    } else {
      receipt.dump = UploadDump(config, user_dir, options, session, service, package.log_path, *package.dump, ticket, credential);
    }
  }
  session.Close();
  return receipt;
}

DumpUpload SendCrashDump(const IncidentServiceConfig& config, const fs::path& user_dir, const IncidentPackage& package,
                         const TrackedReport& report, const IncidentCallOptions& options) {
  if (!package.dump || report.ticket.empty()) return DumpUpload::kNotRequested;
  ServiceSession session;
  ServiceCapabilities service;
  const IncidentOutcome opened = OpenSession(config, user_dir, options, session, service);
  if (opened == IncidentOutcome::kCancelled) return DumpUpload::kCancelled;
  if (opened != IncidentOutcome::kSent) return DumpUpload::kFailed;
  if (!service.dump) return DumpUpload::kNotSupported;
  const DumpUpload result = UploadDump(config, user_dir, options, session, service, package.log_path, *package.dump, report.ticket,
                                       report.receipt);
  session.Close();
  return result;
}

IncidentReceipt FileIncidentDurably(const IncidentServiceConfig& config, const fs::path& user_dir, const PendingReportStore& store,
                                    const IncidentPackage& package, const IncidentCallOptions& options) {
  PendingReport pending = PendingOf(package);
  store.Save(pending);
  IncidentCallOptions durable = options;
  durable.on_filed = [&](const std::string& ticket, const std::string& receipt, int64_t submitted_at) {
    pending.ticket = ticket;
    pending.receipt = receipt;
    pending.submitted_at = submitted_at;
    store.Save(pending);
    if (options.on_filed) options.on_filed(ticket, receipt, submitted_at);
  };
  const IncidentReceipt receipt = FileIncident(config, user_dir, package, durable);
  switch (receipt.outcome) {
    case IncidentOutcome::kSent:
      if (receipt.dump != DumpUpload::kFailed && receipt.dump != DumpUpload::kCancelled) store.Clear();
      break;
    case IncidentOutcome::kUnreachable:
    case IncidentOutcome::kCancelled:
    case IncidentOutcome::kServiceError:
    case IncidentOutcome::kRecentLimit:
    case IncidentOutcome::kDailyLimit:
      break;
    case IncidentOutcome::kRefused:
    case IncidentOutcome::kNotSupported:
      store.Clear();
      break;
  }
  return receipt;
}

DumpUpload SendCrashDumpDurably(const IncidentServiceConfig& config, const fs::path& user_dir, const PendingReportStore& store,
                                const IncidentPackage& package, const TrackedReport& report, const IncidentCallOptions& options) {
  const DumpUpload result = SendCrashDump(config, user_dir, package, report, options);
  if (result != DumpUpload::kFailed && result != DumpUpload::kCancelled) store.Clear();
  return result;
}

std::optional<ServiceCapabilities> ProbeServiceCapabilities(const IncidentServiceConfig& config, const fs::path& user_dir,
                                                            const IncidentCallOptions& options) {
  ServiceSession session;
  ServiceCapabilities service;
  if (OpenSession(config, user_dir, options, session, service) != IncidentOutcome::kSent) return std::nullopt;
  session.Close();
  return service;
}

std::optional<std::vector<ReportStatus>> FetchReportStatuses(const IncidentServiceConfig& config,
                                                             const std::vector<TrackedReport>& reports,
                                                             const IncidentCallOptions& options) {
  if (config.url.empty()) return std::nullopt;
  ServiceSession session;
  std::string error, code;
  if (!session.Connect(config.url, &error, options.cancel)) return std::nullopt;
  const int seq = session.TakeSeq();
  const std::optional<json::Value> answer = session.CallRaw(IncidentStatusMessage(seq, reports), seq, &code);
  session.Close();
  if (!answer || code != "ok") return std::nullopt;
  const json::Value* list = answer->Find("reports");
  if (!list || !list->IsArray()) return std::nullopt;
  return StatusesOf(*answer);
}

std::optional<IncidentPackage> FetchSentReport(const IncidentServiceConfig& config, const TrackedReport& report,
                                               const IncidentCallOptions& options) {
  if (config.url.empty()) return std::nullopt;
  ServiceSession session;
  std::string error, code;
  if (!session.Connect(config.url, &error, options.cancel)) return std::nullopt;
  const int seq = session.TakeSeq();
  const std::optional<json::Value> answer = session.CallRaw(IncidentReadMessage(seq, report), seq, &code);
  session.Close();
  if (!answer || code != "ok") return std::nullopt;
  const json::Value* report_json = answer->Find("report");
  if (!report_json || !report_json->IsObject()) return std::nullopt;
  return ReportOf(report_json);
}

}  // namespace iron_man_2
