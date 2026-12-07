#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <vector>

#include <imgui.h>

#include <rex/filesystem/xdbf.h>

#include "achievement_icons.h"
#include "achievement_list.h"

namespace iron_man_2 {

// Builds the entries of an XDBF reader in `requested_language`, filling `icons`. `unlocked` answers per achievement id.
std::vector<AchievementEntry> ReadAchievementEntries(const rex::filesystem::IXDBFTitleData& xdbf,
                                                     uint32_t requested_language,
                                                     const std::function<bool(uint32_t)>& unlocked,
                                                     AchievementIconCache* icons, uint32_t* resolved_language,
                                                     int* icons_available);

// The achievements as the game's XDBF holds them and the player's unlock file records them, read for the launcher
// without starting a runtime. Create and destroy it, and call Icon, on the UI thread inside a dialog's Draw.
class LauncherAchievements {
 public:
  // `language` is the XLanguage the strings are read in (LanguageSetting::xbox_language).
  LauncherAchievements(const std::filesystem::path& game_dir, const std::filesystem::path& user_dir, uint32_t language);
  ~LauncherAchievements();

  bool ok() const { return ok_; }
  uint32_t language() const { return language_; }
  const std::vector<AchievementEntry>& entries() const { return entries_; }
  ImTextureID Icon(const rex::Achievement& info);

 private:
  AchievementIconCache icons_;
  std::vector<AchievementEntry> entries_;
  uint32_t language_ = 0;
  bool ok_ = false;
};

}  // namespace iron_man_2
