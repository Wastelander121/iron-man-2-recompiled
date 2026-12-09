// Portuguese (Brazil) achievement text (localization/pt-BR/achievements.tsv, the format of Odin Sphere's trophies.tsv).
// Display only: ids, gamerscore, icons and unlocks are the game's, and a row is used only while the game's English
// still hashes to the row's source_sha256.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <rex/title.h>
#include <rex/xam/achievement_manager.h>

namespace iron_man_2::localization {

struct AchievementTextRow {
  uint32_t id = 0;
  std::string source_sha256;
  std::string name;
  std::string detail;
};

struct AchievementTextTable {
  std::vector<AchievementTextRow> rows;
  std::vector<std::string> errors;

  const AchievementTextRow* Find(uint32_t id) const;
};

inline constexpr char kAchievementTextHeader[] = "id\tsource_sha256\tname_pt\tdetail_pt";

AchievementTextTable ParseAchievementTextTable(std::string_view tsv);

// SHA-256 (lowercase hex) of the UTF-8 label + "\n" + description.
std::string AchievementSourceSha256(std::string_view label, std::string_view description);

const AchievementTextTable& PortugueseBrazilAchievementText();

// The achievement with its text from `table` when the English matches; a locked text of its own stays English.
rex::Achievement TranslateAchievement(const rex::Achievement& achievement, const AchievementTextTable& table);

// TranslateAchievement with the embedded table while Portuguese (Brazil) is selected, otherwise unchanged.
rex::Achievement LocalizedAchievement(const rex::Achievement& achievement);

struct AchievementCatalogTranslation {
  size_t total = 0;
  size_t translated = 0;
  bool failed = false;
};

// Translates the runtime's catalog in place (Crackdown's TranslateAchievementCatalog), the source of the unlock
// notification and the F7 list. Unlock state is kept by the manager apart from the catalog.
AchievementCatalogTranslation TranslateAchievementCatalog(rex::xam::IAchievementManager& manager,
                                                          const AchievementTextTable& table);

}  // namespace iron_man_2::localization
