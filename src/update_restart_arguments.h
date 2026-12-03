#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace iron_man_2 {

inline bool IsLauncherVisibilityArgument(std::string_view argument) {
  for (const std::string_view name : {"--iron_man_2_skip_launcher", "--iron_man_2_launcher"}) {
    if (argument == name || (argument.starts_with(name) && argument[name.size()] == '=')) {
      return true;
    }
  }
  return false;
}

// The updated program opens the launcher again, whatever the player's launcher setting or the original command line.
inline std::vector<std::string> UpdateRestartArguments(std::vector<std::string> arguments) {
  arguments.erase(std::remove_if(arguments.begin(), arguments.end(), IsLauncherVisibilityArgument), arguments.end());
  arguments.emplace_back("--iron_man_2_launcher=true");
  return arguments;
}

}  // namespace iron_man_2
