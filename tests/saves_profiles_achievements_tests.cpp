// Saves, profiles, achievements and user data on the v0.13 SDK, headless. Every file lives in an isolated temporary
// folder; the only game file read is the analysis image, for its achievement database. The content manager and the
// guest-facing XAM exports are covered by the SDK; this suite checks the port-level behavior and the patches that
// the port carries for them.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <rex/filesystem/xdbf.h>
#include <rex/kernel/types/content.h>
#include <rex/title.h>

#include "filesystem/xdbf_title_data.h"
#include "xam/achievement_manager.h"

#include "achievement_list.h"
#include "achievement_notice.h"
#include "overlay_rules.h"
#include "save_persistence_tests.h"
#include "saves_test_support.h"
#include "test_isolation.h"
#include "test_process.h"
#include "user_data.h"

namespace fs = std::filesystem;
using rex::Achievement;
using rex::filesystem::XDBFBlock;
using rex::filesystem::XDBFSection;
using rex::filesystem::XDBFTitleData;
using rex::kernel::XLanguage;
using rex::xam::AchievementEvent;
using rex::xam::AchievementManager;
using rex::xam::AchievementNotification;
using rex::xam::AchievementUnlockResult;
using namespace iron_man_2;
using namespace saves_test;

namespace {

constexpr int kAchievementCount = 50;
constexpr int kTotalGamerscore = 1000;

std::vector<uint8_t> ReadImage() {
  std::ifstream in(fs::path(IM2_IMAGE_FILE), std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

size_t FindXdbf(const std::vector<uint8_t>& image) {
  static constexpr uint8_t kMagic[] = {'X', 'D', 'B', 'F'};
  for (auto it = std::search(image.begin(), image.end(), std::begin(kMagic), std::end(kMagic)); it != image.end();
       it = std::search(it + 1, image.end(), std::begin(kMagic), std::end(kMagic))) {
    const size_t offset = size_t(it - image.begin());
    if (XDBFTitleData(image.data() + offset, image.size() - offset).GetAchievements().size() > 0) {
      return offset;
    }
  }
  return std::string::npos;
}

bool IsPng(const XDBFBlock& block) {
  static constexpr uint8_t kPng[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  return block && block.size > sizeof(kPng) && std::memcmp(block.buffer, kPng, sizeof(kPng)) == 0;
}

std::vector<Achievement> ReadAchievements(const XDBFTitleData& db, XLanguage wanted) {
  const XLanguage language = db.GetSupportedLanguage(wanted);
  std::vector<Achievement> list;
  for (const auto& entry : db.GetAchievements()) {
    Achievement info;
    info.id = entry.id;
    info.label = db.GetStringTableEntry(language, entry.label_id);
    info.description = db.GetStringTableEntry(language, entry.description_id);
    info.unachieved_description = db.GetStringTableEntry(language, entry.unachieved_id);
    info.image_id = entry.image_id;
    info.gamerscore = entry.gamerscore;
    info.flags = entry.flags;
    list.push_back(std::move(info));
  }
  return list;
}

std::vector<Achievement> TestRealXdbf(const std::vector<uint8_t>& image) {
  Section("the game's achievement database: 50 achievements worth 1000G, icons and languages");
  const size_t offset = FindXdbf(image);
  CHECK(offset != std::string::npos);
  if (offset == std::string::npos) {
    return {};
  }
  const XDBFTitleData db(image.data() + offset, image.size() - offset);
  CHECK(db.IsValid());
  CHECK(!db.GetTitle().empty());
  CHECK(IsPng(db.GetIcon()));

  const auto english = ReadAchievements(db, XLanguage::kEnglish);
  CHECK(int(english.size()) == kAchievementCount);
  std::set<uint32_t> ids;
  int gamerscore = 0;
  int secret = 0;
  for (const Achievement& info : english) {
    ids.insert(info.id);
    gamerscore += int(info.gamerscore);
    CHECK(!info.label.empty());
    CHECK(info.gamerscore > 0);
    CHECK((info.flags & kAchievementTypeMask) != 0);
    CHECK(IsPng(db.GetEntry(XDBFSection::kImage, info.image_id)));
    const AchievementEntry locked{info, false};
    if (IsSecretLocked(locked)) {
      ++secret;
      CHECK(!EntryDescription(locked).empty());
      CHECK(info.unachieved_description.empty() || EntryDescription(locked) == info.unachieved_description);
    }
    const AchievementEntry earned{info, true};
    CHECK(!IsSecretLocked(earned));
    CHECK(EntryDescription(earned) == info.description);
  }
  CHECK(int(ids.size()) == kAchievementCount);
  CHECK(gamerscore == kTotalGamerscore);
  std::printf("  %zu achievements, %dG, %d secret, title \"%s\"\n", english.size(), gamerscore, secret,
              db.GetTitle().c_str());

  for (XLanguage language : {XLanguage::kFrench, XLanguage::kGerman, XLanguage::kSpanish, XLanguage::kItalian}) {
    CHECK(db.GetSupportedLanguage(language) == language);
    const auto localized = ReadAchievements(db, language);
    CHECK(localized.size() == english.size());
    CHECK(localized.size() > 0 && localized[0].label != english[0].label);
  }
  CHECK(db.GetSupportedLanguage(XLanguage::kKorean) == db.GetDefaultLanguage());
  return english;
}

void TestMalformedXdbf(const std::vector<uint8_t>& image) {
  Section("truncated, damaged and synthetic databases are read without crossing their bounds");
  const size_t offset = FindXdbf(image);
  if (offset == std::string::npos) {
    CHECK(false);
    return;
  }
  for (size_t length : {size_t(0), size_t(4), size_t(23), size_t(24), size_t(64), size_t(512), size_t(4096)}) {
    std::vector<uint8_t> cut(image.begin() + offset, image.begin() + offset + length);
    const XDBFTitleData db(cut.data(), cut.size());
    const auto achievements = db.GetAchievements();
    CHECK(length > 64 || achievements.empty());
    CHECK(achievements.empty() || achievements.size() == size_t(kAchievementCount));
    (void)db.GetTitle();
    const auto icon = db.GetIcon();
    CHECK(!icon || (icon.buffer >= cut.data() && icon.buffer + icon.size <= cut.data() + cut.size()));
  }

  std::vector<uint8_t> damaged(image.begin() + offset, image.begin() + offset + 0x20000);
  damaged[8] = damaged[9] = damaged[10] = damaged[11] = 0xFF;
  const XDBFTitleData huge(damaged.data(), damaged.size());
  CHECK(huge.GetAchievements().size() <= size_t(kAchievementCount));

  std::vector<uint8_t> garbage(4096);
  for (size_t i = 0; i < garbage.size(); ++i) {
    garbage[i] = uint8_t(i * 131 + 7);
  }
  std::memcpy(garbage.data(), "XDBF", 4);
  const XDBFTitleData noise(garbage.data(), garbage.size());
  (void)noise.GetAchievements();
  (void)noise.GetTitle();
  CHECK(!noise.GetEntry(XDBFSection::kImage, 1) || noise.GetEntry(XDBFSection::kImage, 1).size <= garbage.size());
}

AchievementManager& Register(AchievementManager& manager, const std::vector<Achievement>& achievements,
                             const fs::path& store) {
  CHECK(manager.RegisterAchievements(achievements).has_value());
  manager.SetUnlockSavePath(store);
  manager.LoadUnlockState();
  return manager;
}

void TestUnlockAndPersist(const std::vector<Achievement>& achievements) {
  Section("an unlock happens once, notifies once when asked and persists per title");
  if (achievements.size() < 3) {
    CHECK(false);
    return;
  }
  const fs::path user = g_sandbox.NewDir("im2_spa_unlock");
  const fs::path store = user / "achievements" / "53450836.toml";
  CHECK(g_sandbox.Owns(store));
  AchievementManager manager;
  Register(manager, achievements, store);
  CHECK(!manager.IsUnlocked(achievements[0].id));

  std::vector<uint32_t> notices;
  AchievementNoticeFilter filter;
  std::vector<uint32_t> toasts;
  const auto listener = manager.RegisterNotificationCallback([&](const AchievementEvent& event) {
    notices.push_back(event.achievement.id);
    if (filter.Accept(event.achievement.id, true, toasts.size())) {
      toasts.push_back(event.achievement.id);
    }
  });

  CHECK(manager.UnlockAchievement(achievements[0].id, AchievementNotification::kShow) ==
        AchievementUnlockResult::kUnlocked);
  CHECK(manager.IsUnlocked(achievements[0].id));
  CHECK(manager.GetUnlockTime(achievements[0].id).value_or(0) > 0);
  CHECK(manager.UnlockAchievement(achievements[0].id, AchievementNotification::kShow) ==
        AchievementUnlockResult::kAlreadyUnlocked);
  CHECK(manager.UnlockAchievement(0xFFFFu, AchievementNotification::kShow) ==
        AchievementUnlockResult::kUnknownAchievement);
  CHECK(!manager.IsUnlocked(0xFFFFu));
  CHECK(manager.UnlockAchievement(achievements[1].id, AchievementNotification::kShow) ==
        AchievementUnlockResult::kUnlocked);
  CHECK(manager.UnlockAchievement(achievements[2].id, AchievementNotification::kSuppress) ==
        AchievementUnlockResult::kUnlocked);
  CHECK(notices == (std::vector<uint32_t>{achievements[0].id, achievements[1].id}));
  CHECK(toasts == notices);

  CHECK(fs::is_regular_file(store));
  AchievementManager reloaded;
  Register(reloaded, achievements, store);
  for (size_t i = 0; i < achievements.size(); ++i) {
    CHECK(reloaded.IsUnlocked(achievements[i].id) == (i < 3));
  }
  CHECK(reloaded.GetUnlockTime(achievements[0].id) == manager.GetUnlockTime(achievements[0].id));

  AchievementManager other_title;
  Register(other_title, achievements, user / "achievements" / "4D5307E6.toml");
  CHECK(!other_title.IsUnlocked(achievements[0].id));

  const AchievementSummary summary = Summarize(ListAchievements(reloaded));
  CHECK(summary.total == kAchievementCount && summary.unlocked == 3);
  CHECK(summary.total_gamerscore == kTotalGamerscore);
  CHECK(UnlockPercent(summary) == 6);
}

void TestDamagedUnlockStore(const std::vector<Achievement>& achievements) {
  Section("a damaged unlock file loads as nothing earned and is never read as an unlock");
  const fs::path store = g_sandbox.NewDir("im2_spa_damaged") / "achievements" / "damaged.toml";
  for (const std::string& text : {std::string(), std::string("\x00\xFF garbage [[[", 14),
                                  std::string("[unlocks]\n\"x\" = \"y\"\n")}) {
    CHECK(Write(store, text));
    AchievementManager manager;
    Register(manager, achievements, store);
    CHECK(std::none_of(achievements.begin(), achievements.end(),
                       [&](const Achievement& info) { return manager.IsUnlocked(info.id); }));
  }
}

bool PatchListed(std::string_view patch) {
  const std::string list = ReadText(fs::path(IM2_REPO_ROOT) / "patches" / "rexglue-sdk-v0.13" / "patches.txt");
  return list.find(patch) != std::string::npos;
}

void TestContentContracts() {
  Section("the save replacement and the content change contract come from the SDK and its patch stack");
  const std::string manager = ReadText(fs::path(IM2_SDK_SOURCE_DIR) / "src" / "xam" / "content_manager.h");
  CHECK(manager.find("Result<void> ReplaceContent(") != std::string::npos);
  CHECK(manager.find("bool ReleaseRootForReplace(") != std::string::npos);
  CHECK(manager.find("bool AbandonReplace(") != std::string::npos);
  CHECK(PatchListed("0191"));
  const std::string content = ReadText(fs::path(IM2_SDK_SOURCE_DIR) / "include" / "rex" / "xam" / "content_manager.h");
  CHECK(content.find("OnContentChanged(") != std::string::npos);
  CHECK(content.find("ListContent(") != std::string::npos);
}

void TestNoticeFilter() {
  Section("unlock notices: off when disabled, once per achievement, and a bounded queue");
  AchievementNoticeFilter filter;
  CHECK(!filter.Accept(1, false, 0));
  CHECK(filter.Accept(1, true, 0));
  CHECK(!filter.Accept(1, true, 0));
  CHECK(filter.Accept(2, true, 1));
  CHECK(!filter.Accept(3, true, AchievementNoticeFilter::kMaxQueued));
  CHECK(filter.Accept(3, true, AchievementNoticeFilter::kMaxQueued - 1));
  size_t queued = 0;
  for (uint32_t id = 100; id < 200; ++id) {
    queued += filter.Accept(id, true, queued) ? 1 : 0;
  }
  CHECK(queued == AchievementNoticeFilter::kMaxQueued);
}

void TestSummaryAndSecret() {
  Section("progress and secret achievements on the launcher page and the overlay");
  CHECK(UnlockPercent({}) == 0);
  CHECK(UnlockPercent({1, 3, 10, 30}) == 33);
  CHECK(UnlockPercent({50, 50, 1000, 1000}) == 100);
  CHECK(UnlockPercent({49, 50, 990, 1000}) == 98);

  Achievement hidden;
  hidden.description = "Earned text";
  hidden.flags = 1;
  CHECK(IsSecretLocked({hidden, false}));
  CHECK(EntryDescription({hidden, false}) == kSecretAchievementText);
  CHECK(EntryDescription({hidden, true}) == "Earned text");
  hidden.unachieved_description = "Locked text";
  CHECK(EntryDescription({hidden, false}) == "Locked text");

  Achievement shown = hidden;
  shown.unachieved_description.clear();
  shown.flags = 1 | kAchievementShowUnachieved;
  CHECK(!IsSecretLocked({shown, false}));
  CHECK(EntryDescription({shown, false}) == "Earned text");
  shown.flags = 0;
  CHECK(!IsSecretLocked({shown, false}));
}

// --- user_data: the portable folder, copied from the system one, which is never changed ---

struct Site {
  fs::path root;
  fs::path port;
  fs::path system;
  fs::path portable;
  fs::path staging;
  UserDataRequest request() const { return {port, system, false}; }
};

Site FreshSite(const char* name, const fs::path& port_name = "app") {
  Site site;
  site.root = g_sandbox.NewDir(std::string("im2_spa_") + name);
  site.port = site.root / port_name;
  site.system = site.root / "system" / "iron_man_2";
  site.portable = site.port / "user_data";
  site.staging = site.port / "user_data.migrating";
  fs::create_directories(site.port);
  return site;
}

const fs::path kUnicodeName = u8"perfil_ñ_日本.toml";

void SeedGameData(const fs::path& root, const std::string& tag) {
  Write(root / "B13EBABEBABEBABE" / "53450836" / "00000001" / "IM2SAVE0" / "slot.sav", "save " + tag);
  Write(root / "B13EBABEBABEBABE" / "53450836" / "Headers" / "00000001" / "IM2SAVE0.header", "header " + tag);
  Write(root / "53450836" / "profile" / "User" / "63E83FFF", "profile " + tag);
  Write(root / "achievements" / "53450836.toml", "achievements " + tag);
  Write(root / "settings.toml", "fullscreen = true  # " + tag);
  Write(root / "large.bin", std::string(200000, 'L') + tag);
  Write(root / "cache" / "shaders" / "a.bin", std::string(300000, 'x'));
  Write(root / kUnicodeName, "unicode " + tag);
  fs::create_directories(root / "empty" / "nested");
}

// What a migration carries over: everything but the cache at the top of the folder.
std::map<fs::path, std::string> PlayerData(const fs::path& root) {
  auto entries = Snapshot(root);
  std::erase_if(entries, [](const auto& entry) { return *entry.first.begin() == "cache"; });
  return entries;
}

// Any rename or removal that touches the system folder is a failure.
UserDataFileOps Guarded(const Site& site) {
  UserDataFileOps ops;
  ops.rename = [system = site.system](const fs::path& from, const fs::path& to, std::error_code& ec) {
    CHECK(!test_isolation::IsSameOrChildPath(from, system) && !test_isolation::IsSameOrChildPath(to, system));
    fs::rename(from, to, ec);
  };
  ops.remove_all = [system = site.system](const fs::path& path, std::error_code& ec) {
    CHECK(!test_isolation::IsSameOrChildPath(path, system) && !test_isolation::IsSameOrChildPath(system, path));
    fs::remove_all(path, ec);
  };
  return ops;
}

void CheckNothingLeft(const Site& site) {
  CHECK(!fs::exists(site.staging));
  CHECK(!fs::exists(site.portable / ".write_test"));
}

// Nothing was activated, nothing is left behind and the system folder is untouched and in use.
void CheckRefused(const Site& site, const UserDataSelection& selection,
                  const std::map<fs::path, std::string>& before) {
  CHECK(selection.outcome == UserDataOutcome::kMigrationFailed);
  CHECK(selection.root == site.system);
  CHECK(!selection.detail.empty());
  CHECK(DescribeUserData(selection).warning);
  CHECK(Snapshot(site.system) == before);
  CHECK(!fs::exists(site.portable));
  CHECK(!fs::exists(site.staging));
}

void TestUserDataFresh() {
  Section("user_data: nothing anywhere selects the portable folder, every start");
  const Site site = FreshSite("ud_nothing");
  for (int launch = 0; launch < 2; ++launch) {
    const UserDataSelection selection = SelectUserData(site.request());
    CHECK(selection.outcome == UserDataOutcome::kPortable);
    CHECK(selection.root == site.portable);
  }
  CHECK(!fs::exists(site.system));
  CheckNothingLeft(site);

  Section("user_data: a system folder holding only caches and empty folders is not player data");
  Write(site.system / "cache" / "shaders" / "a.bin", "x");
  fs::create_directories(site.system / "empty");
  CHECK(SelectUserData(site.request()).outcome == UserDataOutcome::kPortable);
  CHECK(!fs::exists(site.portable / "cache"));
}

void TestUserDataCopy(const char* name, const fs::path& port_name) {
  const Site site = FreshSite(name, port_name);
  SeedGameData(site.system, "legacy");
  const auto before = Snapshot(site.system);
  const auto data = PlayerData(site.system);
  const UserDataSelection selection = SelectUserData(site.request(), Guarded(site));
  CHECK(selection.outcome == UserDataOutcome::kMigrated);
  CHECK(selection.root == site.portable);
  CHECK(Snapshot(site.portable) == data);
  CHECK(ReadText(site.portable / kUnicodeName) == "unicode legacy");
  CHECK(!fs::exists(site.portable / "cache"));
  CHECK(Snapshot(site.system) == before);
  CHECK(!DescribeUserData(selection).warning);
  CHECK(DescribeUserData(selection).text.find("kept") != std::string::npos);
  CheckNothingLeft(site);

  Section("user_data: later starts copy nothing again and leave both folders alone");
  Write(site.portable / "settings.toml", "fullscreen = false");
  const auto played = Snapshot(site.portable);
  for (int launch = 0; launch < 2; ++launch) {
    UserDataFileOps ops = Guarded(site);
    ops.copy_file = [](const fs::path&, const fs::path&, std::error_code&) { CHECK(false); };
    const UserDataSelection again = SelectUserData(site.request(), ops);
    CHECK(again.outcome == UserDataOutcome::kBothExist);
    CHECK(again.root == site.portable);
    CHECK(Snapshot(site.system) == before);
    CHECK(Snapshot(site.portable) == played);
  }
  CHECK(FilesEndingWith(site.port, "IM2SAVE0").size() == 1);
  CHECK(FilesEndingWith(site.port, "53450836.toml").size() == 1);
}

void TestUserDataConflicts() {
  Section("user_data: different saves already in the portable folder are never merged or overwritten");
  const Site site = FreshSite("ud_conflict");
  SeedGameData(site.system, "legacy");
  SeedGameData(site.portable, "portable");
  Write(site.portable / "only_here.sav", "portable only");
  Write(site.system / "only_there.sav", "legacy only");
  const auto system = Snapshot(site.system);
  const auto portable = Snapshot(site.portable);
  const UserDataSelection selection = SelectUserData(site.request(), Guarded(site));
  CHECK(selection.outcome == UserDataOutcome::kBothExist);
  CHECK(selection.root == site.portable);
  CHECK(Snapshot(site.system) == system);
  CHECK(Snapshot(site.portable) == portable);

  Section("user_data: a portable folder holding only caches and empty folders does not block the migration");
  const Site empty = FreshSite("ud_empty_portable");
  SeedGameData(empty.system, "legacy");
  Write(empty.portable / "cache" / "b.bin", "rebuilt");
  fs::create_directories(empty.portable / "logs");
  CHECK(SelectUserData(empty.request(), Guarded(empty)).outcome == UserDataOutcome::kMigrated);
  CHECK(Snapshot(empty.portable) == PlayerData(empty.system));

  Section("user_data: a portable folder inside the system folder, or the other way round, is refused");
  const Site nested = FreshSite("ud_nested");
  SeedGameData(nested.system, "legacy");
  const auto before = Snapshot(nested.system);
  const UserDataSelection inside = SelectUserData({nested.system / "achievements", nested.system, false});
  CHECK(inside.outcome == UserDataOutcome::kMigrationFailed);
  CHECK(Snapshot(nested.system) == before);
}

void TestUserDataFailures() {
  struct Case {
    const char* name;
    const char* title;
    void (*break_ops)(UserDataFileOps&);
  };
  const Case cases[] = {
      {"ud_no_space", "user_data: a copy that runs out of space activates nothing",
       [](UserDataFileOps& ops) {
         ops.copy_file = [copies = 0](const fs::path& from, const fs::path& to, std::error_code& ec) mutable {
           if (++copies == 4) {
             ec = std::make_error_code(std::errc::no_space_on_device);
             return;
           }
           fs::copy_file(from, to, fs::copy_options::none, ec);
         };
       }},
      {"ud_short_copy", "user_data: a short copy reported as success is detected",
       [](UserDataFileOps& ops) {
         ops.copy_file = [](const fs::path&, const fs::path& to, std::error_code&) { Write(to, "cut"); };
       }},
      {"ud_same_size", "user_data: a copy of the right size but wrong bytes is detected",
       [](UserDataFileOps& ops) {
         ops.copy_file = [](const fs::path& from, const fs::path& to, std::error_code& ec) {
           std::string bytes = ReadText(from);
           if (from.filename() == "large.bin") {
             bytes.back() ^= 1;
           }
           Write(to, bytes);
           ec.clear();
         };
       }},
      {"ud_flush", "user_data: a copy that cannot be flushed to the disk is not activated",
       [](UserDataFileOps& ops) {
         ops.flush = [](const fs::path& path) { return path.filename() != "large.bin"; };
       }},
      {"ud_activate", "user_data: a copy that cannot be renamed into place is not activated",
       [](UserDataFileOps& ops) {
         ops.rename = [](const fs::path&, const fs::path&, std::error_code& ec) {
           ec = std::make_error_code(std::errc::permission_denied);
         };
       }},
  };
  for (const Case& item : cases) {
    Section(item.title);
    const Site site = FreshSite(item.name);
    SeedGameData(site.system, "legacy");
    const auto before = Snapshot(site.system);
    UserDataFileOps ops = Guarded(site);
    item.break_ops(ops);
    CheckRefused(site, SelectUserData(site.request(), ops), before);
    CHECK(SelectUserData(site.request()).outcome == UserDataOutcome::kMigrated);
    CHECK(Snapshot(site.portable) == PlayerData(site.system));
  }

  Section("user_data: what an interrupted run left in staging is discarded and copied again");
  const Site stale = FreshSite("ud_stale");
  SeedGameData(stale.system, "legacy");
  Write(stale.staging / "junk.bin", "left by an interrupted run");
  Write(stale.staging / "settings.toml", "half");
  CHECK(SelectUserData(stale.request(), Guarded(stale)).outcome == UserDataOutcome::kMigrated);
  CHECK(Snapshot(stale.portable) == PlayerData(stale.system));
  CheckNothingLeft(stale);

  Section("user_data: a file where user_data or its staging folder should be is left alone");
  for (const bool in_staging : {false, true}) {
    const Site site = FreshSite(in_staging ? "ud_file_staging" : "ud_file_in_way");
    SeedGameData(site.system, "legacy");
    const auto before = Snapshot(site.system);
    const fs::path in_way = in_staging ? site.staging : site.portable;
    Write(in_way, "not a folder");
    const UserDataSelection selection = SelectUserData(site.request(), Guarded(site));
    CHECK(selection.outcome == UserDataOutcome::kMigrationFailed);
    CHECK(Snapshot(site.system) == before);
    CHECK(ReadText(in_way) == "not a folder");
  }
}

void TestUserDataReadOnlyAndExplicit() {
  Section("user_data: an unwritable portable folder and --user_data_root leave the data where it is");
  const Site site = FreshSite("ud_unwritable");
  Write(site.portable, "not a folder");
  const UserDataSelection selection = SelectUserData(site.request());
  CHECK(selection.outcome == UserDataOutcome::kPortableUnavailable);
  CHECK(selection.root == site.system);

  const Site both = FreshSite("ud_unwritable_both");
  SeedGameData(both.system, "legacy");
  SeedGameData(both.portable, "portable");
  fs::create_directories(both.portable / ".write_test");
  CHECK(SelectUserData(both.request()).outcome == UserDataOutcome::kPortableUnavailable);

  const Site explicit_site = FreshSite("ud_explicit");
  SeedGameData(explicit_site.system, "legacy");
  const auto before = Snapshot(explicit_site.system);
  UserDataRequest request = explicit_site.request();
  request.explicit_root = true;
  const UserDataSelection chosen = SelectUserData(request);
  CHECK(chosen.outcome == UserDataOutcome::kExplicit);
  CHECK(chosen.root == explicit_site.system);
  CHECK(Snapshot(explicit_site.system) == before);
  CHECK(!fs::exists(explicit_site.portable));
}

void TestUserDataMessages() {
  Section("user_data: log text names no folder and warns when the player should know");
  UserDataSelection selection;
  selection.detail = "disk full";
  for (const UserDataOutcome outcome :
       {UserDataOutcome::kPortable, UserDataOutcome::kMigrated, UserDataOutcome::kBothExist,
        UserDataOutcome::kMigrationFailed, UserDataOutcome::kPortableUnavailable, UserDataOutcome::kExplicit}) {
    selection.outcome = outcome;
    const UserDataMessage message = DescribeUserData(selection);
    CHECK(message.text.starts_with("User data: "));
    CHECK(message.text.find('\n') == std::string::npos);
    CHECK(message.warning == (outcome != UserDataOutcome::kPortable && outcome != UserDataOutcome::kMigrated &&
                              outcome != UserDataOutcome::kExplicit));
    CHECK(*UserDataFolderHelp(outcome) != '\0');
  }
}


}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  test_isolation::ClearSessionLogEnvironment();
  if (argc == 4 && std::string_view(argv[1]) == "--save-child") {
    iron_man_2::test_process::SilenceFaultDialogs();
    return saves_test::RunSaveChild(argv[2], argv[3]);
  }

  TestNoticeFilter();
  TestSummaryAndSecret();
  TestUserDataFresh();
  Section("user_data: the system folder is copied, verified and kept, on the same volume too");
  TestUserDataCopy("ud_copy", "app");
  Section("user_data: a port folder with accents and non-Latin characters, as an AppImage may sit in one");
  TestUserDataCopy("ud_unicode_port", fs::path(u8"Jogos ñ 日本") / "AppImages");
  TestUserDataConflicts();
  TestUserDataFailures();
  TestUserDataReadOnlyAndExplicit();
  TestUserDataMessages();
  TestContentContracts();

  const std::vector<uint8_t> image = ReadImage();
  if (image.empty()) {
    std::printf("FAIL the analysis image %s is missing (tools\\dump-xex-images.ps1 writes it)\n", IM2_IMAGE_FILE);
    return 1;
  }
  const std::vector<Achievement> achievements = TestRealXdbf(image);
  TestMalformedXdbf(image);
  TestUnlockAndPersist(achievements);
  TestDamagedUnlockStore(achievements);

  saves_test::RunSavePersistenceTests();

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
