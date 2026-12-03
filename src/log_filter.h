#pragma once

#include <string_view>

#include <spdlog/spdlog.h>

namespace iron_man_2 {

// Minimal mode keeps warnings, errors and the lines in log_policy.h; it drops the ordinary runtime chatter.
bool ShouldLogInMinimalMode(spdlog::level::level_enum level, std::string_view message);

// The `detailed_logging` setting in effect now: true unless it is explicitly off.
bool DetailedLoggingEnabled();

// `iron_man_2_discard_normal_logs`: whether a normal exit deletes the log of a session without Detailed logging.
bool DiscardNormalLogs();

// Adds the Minimal filter to the file sink, or removes it, to match the setting. Call it again
// after the launcher applies the player's choice; the runtime is not started while it changes.
void ApplyDetailedLogging();

bool MinimalLogFilterInstalled();

// Drops the Minimal filter and the reference it holds to the file sink, so the sink's file can be
// closed by ShutdownLogging. Only used on the way out.
void ReleaseMinimalLogFilter();

// Closes the file behind the log sink and stops it accepting messages, while every logger stays
// valid for threads that still log. False when no file sink exists.
bool CloseLogFile();

// The sink a logger actually writes to, looking through the log filters.
spdlog::sink_ptr UnwrapLogSink(const spdlog::sink_ptr& sink);

}  // namespace iron_man_2
