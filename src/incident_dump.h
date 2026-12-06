// The crash dump a Bug Report may carry: found for the exact session of the selected log, checked, and described to the
// player before anything is sent. The dump itself is read only when the player has agreed.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace iron_man_2 {

inline constexpr uint64_t kMostCrashDumpBytes = 8ull * 1024 * 1024;
inline constexpr uint64_t kFewestCrashDumpBytes = 32;
inline constexpr size_t kCrashDumpChunkBytes = 64 * 1024;

struct CrashDump {
  std::filesystem::path path;
  std::string file;
  uint64_t bytes = 0;
  // Lowercase hex, as the service compares it.
  std::string sha256;
};

enum class DumpProblem {
  kNone,
  kNoDump,
  kNotRegular,
  kTooLarge,
  kTooSmall,
  kNotMinidump,
  kWrongSession,
  kUnreadable,
  kChanged,
};

struct DumpLookup {
  DumpProblem problem = DumpProblem::kNoDump;
  CrashDump dump;
};

// The id on the log's "Session ID:" line, or empty.
std::string LogSessionId(const std::filesystem::path& log);

// The dump a crash of this log's own session left beside it: `<stem>.dmp`, then `<stem>_2.dmp` to `<stem>_16.dmp`. Never the
// newest dump of the folder. A dump is taken only when it is a regular file that is not a link, is the allowed size, begins
// like a minidump whose stream directory fits, and its comment names the log's session.
DumpLookup FindCrashDump(const std::filesystem::path& log, std::string_view session_id = {});

// Checks the dump again just before it is sent: the same file, size and contents as when the player looked at it.
DumpProblem RecheckCrashDump(const std::filesystem::path& log, const CrashDump& expected);

// English, for Tr; nullptr for kNone.
const char* DumpProblemText(DumpProblem problem);

// The session a minidump's comment names, or empty. `ok` is false when the header or directory is not sound.
std::string MinidumpSession(const std::filesystem::path& file, uint64_t size, bool* ok);

}  // namespace iron_man_2
