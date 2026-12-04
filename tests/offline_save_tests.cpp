#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <rex/system/achievement_manager.h>
#include <rex/system/achievement_store.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/user_profile.h>

#include "test_isolation.h"

using namespace rex::system;
using namespace rex::system::xam;
using AchievementInfo = rex::system::AchievementInfo;

namespace {

int g_failures = 0;
int g_checks = 0;

template <typename T>
T LoadBE(const uint8_t* base, uint32_t addr) {
  T v;
  std::memcpy(&v, base + addr, sizeof(v));
  return std::byteswap(v);
}

template <typename T>
void StoreBE(uint8_t* base, uint32_t addr, T v) {
  v = std::byteswap(v);
  std::memcpy(base + addr, &v, sizeof(v));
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
  s.from = 0;
  s.xuid = 0x1234567890ABCDEULL;
  s.setting_id = 0x00003F01;
  s.data.type = 6;  // BINARY

  // Verify field offsets match the hook's expectations.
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

void TestProfileFixSourceConversion() {
  // Simulate a settings buffer with one title-specific unset setting.
  uint8_t buffer[8 + 40];  // count(4) + settings_ptr(4) + 1 setting(40)
  std::memset(buffer, 0, sizeof(buffer));

  StoreBE<uint32_t>(buffer, 0, 1);  // count = 1
  StoreBE<uint32_t>(buffer, 4, 8);   // settings pointer = offset 8

  uint8_t* settings = buffer + 8;
  StoreBE<uint32_t>(settings, 0, 0);        // from = XSOURCE_NO_VALUE
  StoreBE<uint32_t>(settings, 4, 0);        // unk04
  StoreBE<uint64_t>(settings, 8, 0);        // xuid = 0 (unset)
  StoreBE<uint32_t>(settings, 16, 0x00003F01); // title-specific setting_id
  StoreBE<uint32_t>(settings, 20, 0);       // unk14
  settings[24] = 0;                         // data.type = UNSET
  StoreBE<uint32_t>(settings, 32, 0);       // data.binary.size
  StoreBE<uint32_t>(settings, 36, 0);       // data.binary.ptr

  // Apply the same logic as the profile_fix hook.
  const uint32_t kSourceNoValue = 0;
  const uint32_t kSourceDefault = 1;
  const uint64_t kTestXuid = 0xDEADBEEFCAFEF00ULL;

  const uint32_t count = LoadBE<uint32_t>(buffer, 0);
  const uint32_t settings_ptr = LoadBE<uint32_t>(buffer, 4);
  const uint32_t entry = settings_ptr;

  const uint32_t source = LoadBE<uint32_t>(buffer, entry);
  const bool title_specific = (LoadBE<uint32_t>(buffer, entry + 16) & 0x3F00) == 0x3F00;

  Check(count == 1, "profile buffer count parsed correctly");
  Check(title_specific, "setting detected as title-specific");
  Check(source == kSourceNoValue, "source starts as XSOURCE_NO_VALUE");

  // Fix: convert source to default
  if (source == kSourceNoValue && title_specific) {
    StoreBE<uint32_t>(buffer, entry, kSourceDefault);
  }
  Check(LoadBE<uint32_t>(buffer, entry) == kSourceDefault, "source converted to XSOURCE_DEFAULT");

  // Fix: fill XUID
  if (LoadBE<uint64_t>(buffer, entry + 8) == 0) {
    StoreBE<uint64_t>(buffer, entry + 8, kTestXuid);
  }
  Check(LoadBE<uint64_t>(buffer, entry + 8) == kTestXuid, "xuid filled for unset setting");
}

void TestProfileFixPreservesValidSettings() {
  // Simulate a settings buffer with a valid (already set) title-specific setting.
  uint8_t buffer[8 + 40];
  std::memset(buffer, 0, sizeof(buffer));

  StoreBE<uint32_t>(buffer, 0, 1);
  StoreBE<uint32_t>(buffer, 4, 8);

  uint8_t* settings = buffer + 8;
  StoreBE<uint32_t>(settings, 0, 1);        // from = XSOURCE_DEFAULT (already valid)
  StoreBE<uint64_t>(settings, 8, 0x1122334455667788ULL); // xuid already set
  StoreBE<uint32_t>(settings, 16, 0x00003F02); // title-specific setting_id
  settings[24] = 1;  // data.type = INT32
  StoreBE<uint32_t>(settings, 32, 4);  // data.binary.size = 4
  StoreBE<uint32_t>(settings, 36, 0x1000);  // data.binary.ptr = 0x1000

  const uint32_t kSourceNoValue = 0;
  const uint32_t kSourceDefault = 1;
  const uint32_t entry = 8;

  const uint32_t source = LoadBE<uint32_t>(buffer, entry);
  const bool title_specific = (LoadBE<uint32_t>(buffer, entry + 16) & 0x3F00) == 0x3F00;

  Check(source == kSourceDefault, "valid setting already has XSOURCE_DEFAULT");
  Check(title_specific, "setting is title-specific");

  // The fix should NOT modify valid settings.
  if (source == kSourceNoValue && title_specific) {
    StoreBE<uint32_t>(buffer, entry, kSourceDefault);
  }
  Check(LoadBE<uint32_t>(buffer, entry) == kSourceDefault, "valid setting source unchanged");
  Check(LoadBE<uint64_t>(buffer, entry + 8) == 0x1122334455667788ULL, "valid setting xuid unchanged");
  Check(settings[24] == 1, "valid setting type unchanged");
  Check(LoadBE<uint32_t>(settings, 32) == 4, "valid setting size unchanged");
}

void TestAchievementUnlockAndPersistence() {
  AchievementManager manager;

  // Register achievements (simulating XDBF metadata).
  AchievementInfo a1{1, "Complete Mission 1", "Finish the first mission", "", "", 0, 50, 0};
  AchievementInfo a2{2, "Complete Campaign", "Finish the campaign", "", "", 0, 200, 0};
  manager.RegisterAchievement(a1);
  manager.RegisterAchievement(a2);

  Check(manager.FindAchievement(1).has_value(), "achievement 1 registered");
  Check(manager.FindAchievement(2).has_value(), "achievement 2 registered");
  Check(!manager.IsUnlocked(1), "achievement 1 not unlocked initially");
  Check(!manager.IsUnlocked(2), "achievement 2 not unlocked initially");

  // Unlock achievement 1.
  auto r1 = manager.UnlockAchievement(1, AchievementNotification::kSuppress);
  Check(r1 == AchievementUnlockResult::kUnlocked, "achievement 1 unlock returns kUnlocked");
  Check(manager.IsUnlocked(1), "achievement 1 is unlocked");
  Check(manager.GetUnlockTime(1) > 0, "achievement 1 has unlock time");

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
  manager2.RegisterAchievement(a1);
  manager2.RegisterAchievement(a2);
  manager2.SetUnlockSavePath(tmp_path);
  manager2.LoadUnlockState();

  Check(manager2.IsUnlocked(1), "achievement 1 persists after save/load");
  Check(!manager2.IsUnlocked(2), "achievement 2 remains locked after save/load");
  Check(manager2.GetUnlockTime(1) > 0, "achievement 1 unlock time persists");

  Check(sandbox.CleanupAll(), "temporary unlock state removed");
}

}  // namespace

int main() {
  TestProfileSettingLayout();
  TestProfileFixSourceConversion();
  TestProfileFixPreservesValidSettings();
  TestAchievementUnlockAndPersistence();

  std::printf("Offline save tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
