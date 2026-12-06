#include "pending_report.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

#include "incident_json.h"
#include "incident_report.h"
#include "report_history.h"
#include "updater/json.h"

namespace iron_man_2 {
namespace fs = std::filesystem;
namespace json = trg::update::json;
namespace {

constexpr int kPendingVersion = 1;
constexpr size_t kMostFieldBytes = kMostLogBytes * 2;
constexpr size_t kRequestIdDigits = 64;

std::string StringOf(const json::Value* value) { return value && value->IsString() ? value->AsString() : std::string(); }
bool BoolOf(const json::Value* value, bool fallback) { return value && value->IsBool() ? value->AsBool() : fallback; }
int64_t IntOf(const json::Value* value) {
  const auto number = value && value->IsNumber() ? value->AsInt64() : std::nullopt;
  return number ? *number : 0;
}

bool IsHex(std::string_view text, size_t size) {
  return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

void Member(std::string& out, std::string_view key, std::string_view value) {
  out += JsonQuote(key) + ':' + JsonQuote(value) + ',';
}

std::string ToJson(const PendingReport& pending) {
  std::string out = "{\"version\":" + std::to_string(kPendingVersion) + ",";
  Member(out, "request_id", pending.request_id);
  out += "\"fields\":{";
  for (size_t i = 0; i < pending.fields.size(); ++i) {
    if (i) out += ',';
    out += JsonQuote(pending.fields[i].first) + ':' + JsonQuote(pending.fields[i].second);
  }
  out += "},\"schema\":" + std::to_string(pending.schema);
  out += std::string(",\"dump_capable\":") + (pending.dump_capable ? "true" : "false");
  out += std::string(",\"idempotent\":") + (pending.idempotent ? "true" : "false");
  out += std::string(",\"negotiated\":") + (pending.negotiated ? "true" : "false") + ',';
  Member(out, "log_path", pending.log_path);
  if (pending.has_dump) {
    Member(out, "dump_path", pending.dump_path);
    Member(out, "dump_file", pending.dump_file);
    out += "\"dump_bytes\":" + std::to_string(pending.dump_bytes) + ',';
    Member(out, "dump_sha256", pending.dump_sha256);
  }
  Member(out, "ticket", pending.ticket);
  Member(out, "receipt", pending.receipt);
  out += "\"submitted_at\":" + std::to_string(pending.submitted_at) + "}";
  return out;
}

std::optional<PendingReport> FromJson(const json::Value& root) {
  if (!root.IsObject() || IntOf(root.Find("version")) != kPendingVersion) return std::nullopt;
  PendingReport pending;
  pending.request_id = StringOf(root.Find("request_id"));
  if (!IsHex(pending.request_id, kRequestIdDigits)) return std::nullopt;
  const json::Value* fields = root.Find("fields");
  if (!fields || !fields->IsObject()) return std::nullopt;
  for (const auto& [key, value] : fields->AsObject()) {
    if (!value.IsString() || value.AsString().size() > kMostFieldBytes || !IsReportFieldKey(key)) return std::nullopt;
    pending.fields.emplace_back(key, value.AsString());
  }
  const auto has = [&](std::string_view key) {
    return std::any_of(pending.fields.begin(), pending.fields.end(), [&](const auto& field) { return field.first == key && !field.second.empty(); });
  };
  if (!has("description") || !has("log_text")) return std::nullopt;
  pending.schema = IntOf(root.Find("schema")) >= 2 ? 2 : 1;
  pending.dump_capable = BoolOf(root.Find("dump_capable"), false);
  pending.idempotent = BoolOf(root.Find("idempotent"), false);
  pending.negotiated = BoolOf(root.Find("negotiated"), false);
  pending.log_path = StringOf(root.Find("log_path"));
  pending.dump_path = StringOf(root.Find("dump_path"));
  pending.has_dump = !pending.dump_path.empty();
  if (pending.has_dump) {
    pending.dump_file = StringOf(root.Find("dump_file"));
    pending.dump_bytes = uint64_t(std::max<int64_t>(IntOf(root.Find("dump_bytes")), 0));
    pending.dump_sha256 = StringOf(root.Find("dump_sha256"));
    if (pending.dump_file.empty() || pending.log_path.empty() || !IsHex(pending.dump_sha256, 64) ||
        pending.dump_bytes < kFewestCrashDumpBytes || pending.dump_bytes > kMostCrashDumpBytes) {
      return std::nullopt;
    }
  }
  pending.ticket = StringOf(root.Find("ticket"));
  pending.receipt = StringOf(root.Find("receipt"));
  pending.submitted_at = IntOf(root.Find("submitted_at"));
  if (pending.Filed() && (!IsIncidentTicket(pending.ticket) || !IsIncidentReceipt(pending.receipt))) return std::nullopt;
  if (!pending.Filed() && !pending.receipt.empty()) return std::nullopt;
  return pending;
}

void SetAside(const fs::path& file) {
  fs::path damaged = file;
  damaged += ".damaged";
  std::error_code ec;
  fs::rename(file, damaged, ec);
  std::printf("Bug report: %s is damaged; the unfinished report is not resumed\n", file.filename().string().c_str());
}

}  // namespace

std::optional<PendingReport> PendingReportStore::Load() const {
  std::error_code ec;
  if (file_.empty() || !fs::is_regular_file(file_, ec)) return std::nullopt;
  std::string text;
  {
    std::ifstream in(file_, std::ios::binary);
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  const std::optional<json::Value> root = json::Parse(text);
  std::optional<PendingReport> pending = root ? FromJson(*root) : std::nullopt;
  if (!pending) SetAside(file_);
  return pending;
}

bool PendingReportStore::Save(const PendingReport& pending) const {
  return !file_.empty() && WriteFileAtomically(file_, ToJson(pending));
}

void PendingReportStore::Clear() const {
  if (file_.empty() || file_.filename() != kPendingReportFile) return;
  std::error_code ec;
  fs::remove(file_, ec);
}

}  // namespace iron_man_2
