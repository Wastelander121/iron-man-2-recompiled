#pragma once

#include <filesystem>
#include <string_view>

#include <rex/logging/log_category.h>

namespace iron_man_2 {

// Minimal mode keeps warnings, errors and the lines in log_policy.h; it drops the ordinary runtime chatter.
bool ShouldLogInMinimalMode(rex::log::Level level, std::string_view message);

// The `iron_man_2.detailed_logging` setting in effect now.
bool DetailedLoggingEnabled();

// `iron_man_2.discard_normal_logs`: whether a normal exit deletes the log of a session without Detailed logging.
bool DiscardNormalLogs();

// Opens `file` as the session log and registers it with the process logger, which replays the lines it kept so far. The
// app turns the SDK's own log file off, so this is the only one. False when the file cannot be opened or a session log
// is already attached.
bool AttachSessionLog(const std::filesystem::path& file);

// Switches the attached session log between Detailed and Minimal to match the setting. Safe from any thread and before
// AttachSessionLog, whose file takes the mode then.
void ApplyDetailedLogging();

// True while a session log is attached and Minimal mode is filtering it.
bool MinimalLogFilterInstalled();

// Flushes, unregisters and closes the session log while every logger stays valid for threads that still log. Never call
// it from inside a sink. False when no session log was attached.
bool CloseLogFile();

// The session log file, empty when none is attached.
std::filesystem::path SessionLogFile();

}  // namespace iron_man_2
