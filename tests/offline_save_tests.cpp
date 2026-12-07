#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <rex/xam/user_profile.h>

#include "xam/achievement_manager.h"

#include "test_isolation.h"

using rex::xam::AchievementManager;
using rex::xam::AchievementNotification;
using rex::xam::AchievementUnlockResult;
using rex::xam::X_USER_PROFILE_SETTING;

namespace {

int g_failures = 0;
int g_checks = 0;

template <typename T>
T LoadBE(const uint8_t* base, uint32_t addr) {
  T v;
  std::memcpy(&v, base + addr, sizeof(v));
  return std::byteswap(v);
}

void Check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

// X_USER_PROFILE_SETTING layout (big-endian, 40 bytes):
//   off 0:  from        (source)
//   off 4:  unk04
//   off 8:  xuid        (uint64 BE)
//   off 16: setting_id
//   off 20: unk14
//   off 24: data (16 bytes)
//     off 24: type
//     off 32: binary.size
//     off 36: binary.ptr

void TestProfileSettingLayout() {
  X_USER_PROFILE_SETTING s{};
  s.from = 0u;
  s.xuid = 0x1234567890ABCDEULL;
  s.setting_id = 0x00003F01u;
  s.data.type = 6;  // BINARY

  uint8_t raw[40];
  std::memcpy(raw, &s, sizeof(s));

  // from at offset 0
  Check(LoadBE<uint32_t>(raw, 0) == 0, "from field at offset 0");

  // xuid at offset 8
  Check(LoadBE<uint64_t>(raw, 8) == 0x1234567890ABCDEULL, "xuid field at offset 8");

  // setting_id at offset 16
  Check(LoadBE<uint32_t>(raw, 16) == 0x00003F01, "setting_id field at offset 16");

  // Title-specific detection: (setting_id & 0x3F00) == 0x3F00
  Check((0x00003F01 & 0x3F00) == 0x3F00, "title-specific bitmask for 0x00003F01");
  Check((0x00000001 & 0x3F00) != 0x3F00, "non-title-specific for 0x00000001");

  // data.type at offset 24
  Check(raw[24] == 6, "data.type at offset 24");

  // data.binary.size at offset 32, data.binary.ptr at offset 36
  Check(LoadBE<uint32_t>(raw, 32) == 0, "binary.size at offset 32");
  Check(LoadBE<uint32_t>(raw, 36) == 0, "binary.ptr at offset 36");
}

void TestAchievementUnlockAndPersistence() {
  AchievementManager manager;

  // Register achievements (simulating XDBF metadata).
  const rex::Achievement a1{1, "Complete Mission 1", "Finish the first mission", "", "", 0, 50, 0};
  const rex::Achievement a2{2, "Complete Campaign", "Finish the campaign", "", "", 0, 200, 0};
  Check(manager.RegisterAchievement(a1).has_value(), "achievement 1 accepted");
  Check(manager.RegisterAchievement(a2).has_value(), "achievement 2 accepted");
  Check(!manager.RegisterAchievement(rex::Achievement{}).has_value(), "id 0 is refused");

  Check(manager.ListAchievements().size() == 2, "both achievements listed");
  Check(!manager.IsUnlocked(1), "achievement 1 not unlocked initially");
  Check(!manager.IsUnlocked(2), "achievement 2 not unlocked initially");

  // Unlock achievement 1.
  auto r1 = manager.UnlockAchievement(1, AchievementNotification::kSuppress);
  Check(r1 == AchievementUnlockResult::kUnlocked, "achievement 1 unlock returns kUnlocked");
  Check(manager.IsUnlocked(1), "achievement 1 is unlocked");
  Check(manager.GetUnlockTime(1).value_or(0) > 0, "achievement 1 has unlock time");

  // Re-unlocking should return kAlreadyUnlocked.
  auto r1b = manager.UnlockAchievement(1, AchievementNotification::kSuppress);
  Check(r1b == AchievementUnlockResult::kAlreadyUnlocked, "re-unlock returns kAlreadyUnlocked");

  // Unknown achievement.
  auto r2 = manager.UnlockAchievement(999, AchievementNotification::kSuppress);
  Check(r2 == AchievementUnlockResult::kUnknownAchievement, "unknown achievement returns kUnknownAchievement");
  Check(!manager.IsUnlocked(999), "unknown achievement not unlocked");

  // Persistence: save and reload unlock state.
  // SetUnlockSavePath clears state, so set path before unlocking.
  iron_man_2::test_isolation::TestSandbox sandbox;
  const std::filesystem::path tmp_path = sandbox.NewDir("im2_offline_save") / "unlocks.bin";
  manager.SetUnlockSavePath(tmp_path);
  auto r1p = manager.UnlockAchievement(1, AchievementNotification::kSuppress);
  Check(r1p == AchievementUnlockResult::kUnlocked, "achievement 1 unlock after set path");
  manager.SaveUnlockState();

  AchievementManager manager2;
  (void)manager2.RegisterAchievement(a1);
  (void)manager2.RegisterAchievement(a2);
  manager2.SetUnlockSavePath(tmp_path);
  manager2.LoadUnlockState();

  Check(manager2.IsUnlocked(1), "achievement 1 persists after save/load");
  Check(!manager2.IsUnlocked(2), "achievement 2 remains locked after save/load");
  Check(manager2.GetUnlockTime(1).value_or(0) > 0, "achievement 1 unlock time persists");

  Check(sandbox.CleanupAll(), "temporary unlock state removed");
}

}  // namespace

int main() {
  TestProfileSettingLayout();
  TestAchievementUnlockAndPersistence();

  std::printf("Offline save tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
