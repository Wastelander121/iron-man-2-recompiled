#pragma once

#include <string>

namespace iron_man_2 {

struct AchievementToastSettings {
  bool enabled = true;
  std::string heading;
};

// The notification switch and the heading in the selected UI language.
AchievementToastSettings ResolveAchievementToastSettings(bool enabled);

// Hands the resolved settings to the SDK's toast; an unlock is recorded whether or not the toast shows.
void ApplyAchievementToastSettings(bool enabled);

}  // namespace iron_man_2
