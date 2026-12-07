#pragma once

#include <filesystem>

namespace iron_man_2 {

// The session log file this run is writing. Empty when none is attached.
std::filesystem::path ActiveLogFile();

}  // namespace iron_man_2
