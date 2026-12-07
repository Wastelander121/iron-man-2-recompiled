#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "relaunch_command.h"

namespace iron_man_2 {

inline bool IsLauncherVisibilityArgument(std::string_view argument) {
  return IsTransientLauncherArgument(argument);
}

// The updated program opens the launcher again, whatever the player's launcher setting or the original command line.
inline std::vector<std::string> UpdateRestartArguments(std::vector<std::string> arguments) {
  std::vector<std::string> cleaned = StripTransientLauncherArguments(arguments);
  cleaned.emplace_back(kCanonicalLauncherArg);
  return cleaned;
}

}  // namespace iron_man_2
