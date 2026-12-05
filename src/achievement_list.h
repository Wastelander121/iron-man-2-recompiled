#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <rex/system/achievement_store.h>

#include "overlay_rules.h"

namespace iron_man_2 {

struct AchievementEntry {
  rex::system::AchievementInfo info;
  bool unlocked = false;
};

// Lists the game's achievement records and local unlock state.
template <typename Manager>
std::vector<AchievementEntry> ListAchievements(const Manager& manager) {
  std::vector<AchievementEntry> entries;
  for (auto& info : manager.ListAchievements()) {
    const bool unlocked = manager.IsUnlocked(info.id);
    entries.push_back({std::move(info), unlocked});
  }
  std::stable_sort(entries.begin(), entries.end(), [](const AchievementEntry& a, const AchievementEntry& b) {
    return a.info.id < b.info.id;
  });
  return entries;
}

inline AchievementSummary Summarize(const std::vector<AchievementEntry>& entries) {
  std::vector<uint32_t> gamerscores;
  std::vector<bool> unlocked;
  for (const AchievementEntry& entry : entries) {
    gamerscores.push_back(entry.info.gamerscore);
    unlocked.push_back(entry.unlocked);
  }
  return Summarize(gamerscores, unlocked);
}

inline constexpr uint32_t kAchievementTypeMask = 0x7;
inline constexpr uint32_t kAchievementShowUnachieved = 0x8;
inline constexpr char kSecretAchievementText[] = "Secret achievement";

// XDBF keeps the text of an achievement with a type and no show-unachieved flag hidden until it is earned.
inline bool IsSecretLocked(const AchievementEntry& entry) {
  return !entry.unlocked && (entry.info.flags & kAchievementTypeMask) != 0 &&
         (entry.info.flags & kAchievementShowUnachieved) == 0;
}

// The earned description once unlocked, the locked one before. Without locked text a secret achievement shows the
// placeholder and any other falls back to the earned description.
inline const std::string& EntryDescription(const AchievementEntry& entry) {
  static const std::string secret = kSecretAchievementText;
  if (entry.unlocked) {
    return entry.info.description;
  }
  if (!entry.info.unachieved_description.empty()) {
    return entry.info.unachieved_description;
  }
  return IsSecretLocked(entry) ? secret : entry.info.description;
}

}  // namespace iron_man_2
