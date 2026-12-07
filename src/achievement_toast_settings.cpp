#include "achievement_toast_settings.h"

#include <rex/ui/achievement_toast_text.h>

#include "localization/ui_text.h"

namespace iron_man_2 {

AchievementToastSettings ResolveAchievementToastSettings(bool enabled) {
  return {enabled, Tr("Achievement Unlocked")};
}

void ApplyAchievementToastSettings(bool enabled) {
  const AchievementToastSettings settings = ResolveAchievementToastSettings(enabled);
  rex::ui::SetAchievementToastsEnabled(settings.enabled);
  rex::ui::SetAchievementToastHeading(settings.heading);
}

}  // namespace iron_man_2
