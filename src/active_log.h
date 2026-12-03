#pragma once

#include <filesystem>

namespace iron_man_2 {

// The log file this run is writing: the configured `log_file`, or the target of the logger's file
// sink. Empty when file logging is not active.
std::filesystem::path ActiveLogFile();

}  // namespace iron_man_2
