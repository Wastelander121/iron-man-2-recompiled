#include "incident_dump.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <string_view>
#include <fstream>
#include <system_error>
#include <vector>

#include "updater/sha256.h"

namespace iron_man_2 {
namespace fs = std::filesystem;
namespace {

constexpr uint32_t kMinidumpHeaderBytes = 32;
constexpr uint32_t kMostStreams = 4096;
constexpr uint32_t kDirectoryEntryBytes = 12;
constexpr uint32_t kCommentStreamA = 10;
constexpr uint32_t kMostCommentBytes = 4096;
constexpr int kMostDumpAttempts = 16;
constexpr size_t kSessionScanBytes = 256 * 1024;

uint32_t ReadU32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

bool ReadAt(std::ifstream& in, uint64_t offset, void* out, size_t size) {
  in.clear();
  in.seekg(std::streamoff(offset));
  in.read(static_cast<char*>(out), std::streamsize(size));
  return size_t(in.gcount()) == size;
}

std::string LowerHex(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}

std::string FieldOf(std::string_view comment, std::string_view key) {
  const size_t at = comment.find(key);
  if (at == std::string_view::npos) return {};
  std::string_view rest = comment.substr(at + key.size());
  const size_t end = rest.find(" |");
  if (end != std::string_view::npos) rest = rest.substr(0, end);
  while (!rest.empty() && (rest.back() == '\0' || rest.back() == ' ')) rest.remove_suffix(1);
  return std::string(rest);
}

}  // namespace

std::string LogSessionId(const fs::path& log) {
  std::ifstream in(log, std::ios::binary);
  if (!in) return {};
  std::string head(kSessionScanBytes, '\0');
  in.read(head.data(), std::streamsize(head.size()));
  head.resize(size_t(std::max<std::streamsize>(in.gcount(), 0)));
  constexpr std::string_view kMark = "Session ID: ";
  const size_t at = head.find(kMark);
  if (at == std::string::npos) return {};
  size_t end = at + kMark.size();
  while (end < head.size() && head[end] != '\r' && head[end] != '\n' && head[end] != ' ') ++end;
  return head.substr(at + kMark.size(), end - at - kMark.size());
}

std::string MinidumpSession(const fs::path& file, uint64_t size, bool* ok) {
  if (ok) *ok = false;
  std::ifstream in(file, std::ios::binary);
  if (!in || size < kMinidumpHeaderBytes) return {};
  std::array<uint8_t, kMinidumpHeaderBytes> header{};
  if (!ReadAt(in, 0, header.data(), header.size()) || std::memcmp(header.data(), "MDMP", 4) != 0) return {};
  const uint32_t streams = ReadU32(header.data() + 8);
  const uint32_t directory = ReadU32(header.data() + 12);
  if (streams < 1 || streams > kMostStreams || directory < kMinidumpHeaderBytes) return {};
  if (uint64_t(directory) + uint64_t(streams) * kDirectoryEntryBytes > size) return {};
  if (ok) *ok = true;
  std::vector<uint8_t> entries(size_t(streams) * kDirectoryEntryBytes);
  if (!ReadAt(in, directory, entries.data(), entries.size())) return {};
  for (uint32_t i = 0; i < streams; ++i) {
    const uint8_t* entry = entries.data() + size_t(i) * kDirectoryEntryBytes;
    if (ReadU32(entry) != kCommentStreamA) continue;
    const uint32_t length = ReadU32(entry + 4);
    const uint32_t rva = ReadU32(entry + 8);
    if (length == 0 || length > kMostCommentBytes || uint64_t(rva) + length > size) return {};
    std::string comment(length, '\0');
    if (!ReadAt(in, rva, comment.data(), comment.size())) return {};
    return FieldOf(comment, "session=");
  }
  return {};
}

namespace {

fs::path DumpPath(const fs::path& log, int attempt) {
  fs::path stem = log;
  stem.replace_extension();
  std::string name = stem.filename().string();
  if (attempt >= 2) name += "_" + std::to_string(attempt);
  return log.parent_path() / (name + ".dmp");
}

DumpLookup Inspect(const fs::path& path, std::string_view session) {
  DumpLookup lookup;
  std::error_code ec;
  const fs::file_status link = fs::symlink_status(path, ec);
  if (ec || !fs::exists(link)) return lookup;
  if (!fs::is_regular_file(link) || fs::is_symlink(link)) {
    lookup.problem = DumpProblem::kNotRegular;
    return lookup;
  }
  const uint64_t size = fs::file_size(path, ec);
  if (ec) {
    lookup.problem = DumpProblem::kUnreadable;
    return lookup;
  }
  if (size < kFewestCrashDumpBytes) {
    lookup.problem = DumpProblem::kTooSmall;
    return lookup;
  }
  if (size > kMostCrashDumpBytes) {
    lookup.problem = DumpProblem::kTooLarge;
    return lookup;
  }
  bool sound = false;
  const std::string dump_session = MinidumpSession(path, size, &sound);
  if (!sound) {
    lookup.problem = DumpProblem::kNotMinidump;
    return lookup;
  }
  if (session.empty() || dump_session != session) {
    lookup.problem = DumpProblem::kWrongSession;
    return lookup;
  }
  std::string error;
  const std::string digest = trg::update::Sha256FileHex(path, error);
  if (digest.empty()) {
    lookup.problem = DumpProblem::kUnreadable;
    return lookup;
  }
  lookup.problem = DumpProblem::kNone;
  lookup.dump = {path, path.filename().string(), size, LowerHex(digest)};
  return lookup;
}

}  // namespace

DumpLookup FindCrashDump(const fs::path& log, std::string_view session_id) {
  const std::string session = session_id.empty() ? LogSessionId(log) : std::string(session_id);
  DumpLookup first_problem;
  for (int attempt = 1; attempt <= kMostDumpAttempts; ++attempt) {
    DumpLookup lookup = Inspect(DumpPath(log, attempt), session);
    if (lookup.problem == DumpProblem::kNone) return lookup;
    if (lookup.problem != DumpProblem::kNoDump && first_problem.problem == DumpProblem::kNoDump) first_problem = lookup;
  }
  return first_problem;
}

DumpProblem RecheckCrashDump(const fs::path& log, const CrashDump& expected) {
  const DumpLookup now = FindCrashDump(log);
  if (now.problem != DumpProblem::kNone) return now.problem == DumpProblem::kNoDump ? DumpProblem::kChanged : now.problem;
  return now.dump.file == expected.file && now.dump.bytes == expected.bytes && now.dump.sha256 == expected.sha256 ? DumpProblem::kNone
                                                                                                                  : DumpProblem::kChanged;
}

const char* DumpProblemText(DumpProblem problem) {
  switch (problem) {
    case DumpProblem::kNone: return nullptr;
    case DumpProblem::kNoDump: return "No crash report was written for this session.";
    case DumpProblem::kNotRegular: return "The crash report is not a regular file and was not used.";
    case DumpProblem::kTooLarge: return "The crash report is larger than 8 MB and cannot be sent.";
    case DumpProblem::kTooSmall: return "The crash report is too small to be valid.";
    case DumpProblem::kNotMinidump: return "The file is not a valid crash report.";
    case DumpProblem::kWrongSession: return "The crash report belongs to another session.";
    case DumpProblem::kUnreadable: return "The crash report could not be read.";
    case DumpProblem::kChanged: return "The crash report changed after the preview. Open the preview again.";
  }
  return nullptr;
}

}  // namespace iron_man_2
