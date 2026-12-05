// Saves, profiles, achievements and offline services on the patched ReXGlue runtime, headless. Every file lives in an
// isolated temporary folder; the only game file read is the analysis image, for its achievement database.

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
#include <system_error>
#include <vector>

#include <rex/kernel/init.h>
#include <rex/logging/api.h>
#include <rex/runtime.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/xdbf_utils.h>
#include <rex/system/xam/app_manager.h>
#include <rex/system/xam/content_device.h>
#include <rex/system/xam/content_manager.h>
#include <rex/system/xam/user_profile.h>
#include <rex/system/xio.h>
#include <rex/system/xmemory.h>
#include <rex/system/xtypes.h>

#include "achievement_list.h"
#include "achievement_notice.h"
#include "overlay_rules.h"
#include "save_persistence_tests.h"
#include "saves_test_support.h"
#include "test_process.h"
#include "user_data.h"

namespace rex::kernel::xam {
u32 XamUserGetSigninState_entry(u32 user_index);
i32 XamUserGetXUID_entry(u32 user_index, u32 type_mask, mapped_u64 xuid_ptr);
u32 XamShowSigninUI_entry(u32 unk, u32 unk_mask);
u32 XamEnumerate_entry(u32 handle, u32 flags, mapped_void buffer, u32 buffer_length, mapped_u32 items_returned,
                       ppc_ptr_t<rex::system::XAM_OVERLAPPED> overlapped);
u32 XamContentCreateEnumerator_entry(u32 user_index, u32 device_id, u32 content_type, u32 content_flags,
                                     u32 items_per_enumerate, mapped_u32 buffer_size_ptr, mapped_u32 handle_out);
uint32_t XamUserReadProfileSettingsEx(uint32_t title_id, uint32_t user_index, uint32_t xuid_count,
                                      be<uint64_t>* xuids, uint32_t setting_count, be<uint32_t>* setting_ids,
                                      uint32_t unk, be<uint32_t>* buffer_size_ptr, uint8_t* buffer,
                                      rex::system::XAM_OVERLAPPED* overlapped);
}  // namespace rex::kernel::xam

namespace fs = std::filesystem;
using rex::X_HRESULT;
using rex::X_RESULT;
using rex::X_STATUS;
namespace kxam = rex::kernel::xam;
using rex::system::AchievementEvent;
using rex::system::AchievementInfo;
using rex::system::AchievementManager;
using rex::system::AchievementNotification;
using rex::system::AchievementUnlockResult;
using rex::system::XContentType;
using rex::system::XLanguage;
using rex::system::util::XdbfGameData;
using rex::system::util::XdbfSection;
using rex::system::xam::ContentManager;
using rex::system::xam::XCONTENT_AGGREGATE_DATA;
using namespace iron_man_2;

using namespace saves_test;

namespace {

constexpr uint32_t kXgiApp = 0xFB;
constexpr uint32_t kXgiWriteAchievements = 0x000B0008;
constexpr int kAchievementCount = 50;
constexpr int kTotalGamerscore = 1000;

void WritePackageFile(ContentManager& content, std::string_view root_name, const std::string& text) {
  const fs::path package = content.GetOpenPackagePath(root_name);
  CHECK(!package.empty());
  CHECK(g_sandbox.Owns(package));
  CHECK(Write(package / "slot.sav", text));
}

void TestSaveCreateAndReopen(Harness& h) {
  Section("a new save is created, written, closed and listed");
  ContentManager content(&h.kernel(), h.user);
  const auto data = SaveData("IM2SAVE0");
  CHECK(!content.ContentExists(0, data));
  CHECK(content.CreateContent("save_a", 0, data) == X_ERROR_SUCCESS);
  WritePackageFile(content, "save_a", "progress 1");
  CHECK(content.CreateContent("save_a", 0, data) == X_ERROR_ALREADY_EXISTS);
  CHECK(content.CloseContent("save_a") == X_ERROR_SUCCESS);
  CHECK(content.CloseContent("save_a") != X_ERROR_SUCCESS);
  CHECK(content.WriteContentHeaderFile(0, data) == X_ERROR_SUCCESS);
  CHECK(content.ContentExists(0, data));

  const auto listed = content.ListContent(static_cast<uint32_t>(rex::system::xam::DummyDeviceId::HDD), 0,
                                          XContentType::kSavedGame, kTitleId);
  CHECK(listed.size() == 1 && listed[0].file_name() == "IM2SAVE0");
  CHECK(content.ListContent(1, 0, XContentType::kSavedGame, kOtherTitleId).empty());

  Section("names that would leave the save folder or collide with a set-aside copy are refused");
  for (const char* name : {"", "..", "a/b", "a\\b", "c:x", "IM2SAVE0.rex-previous", "IM2SAVE0.rex-discard"}) {
    CHECK(content.CreateContent("save_bad", 0, SaveData(name)) == X_ERROR_INVALID_PARAMETER);
    CHECK(!content.ContentExists(0, SaveData(name)));
  }
}

void TestReplaceKeepsPreviousUntilClose(Harness& h) {
  Section("CREATE_ALWAYS keeps the previous save until the new one is closed");
  ContentManager content(&h.kernel(), h.user);
  const auto data = SaveData("IM2SAVE1");
  CHECK(content.CreateContent("save_b", 0, data) == X_ERROR_SUCCESS);
  WritePackageFile(content, "save_b", "old progress");
  CHECK(content.CloseContent("save_b") == X_ERROR_SUCCESS);
  CHECK(content.WriteContentHeaderFile(0, data) == X_ERROR_SUCCESS);

  CHECK(content.ReplaceContent("save_b", 0, data) == X_ERROR_SUCCESS);
  const fs::path package = content.GetOpenPackagePath("save_b");
  CHECK(!fs::exists(package / "slot.sav"));
  CHECK(FilesEndingWith(h.user, ".rex-previous").size() >= 1);
  CHECK(content.ReplaceContent("save_b", 0, data) == X_ERROR_ACCESS_DENIED);
  WritePackageFile(content, "save_b", "new progress");
  CHECK(content.CloseContent("save_b") == X_ERROR_SUCCESS);
  CHECK(ReadText(package / "slot.sav") == "new progress");
  CHECK(FilesEndingWith(h.user, ".rex-previous").empty());
  CHECK(FilesEndingWith(h.user, ".rex-discard").empty());
  CHECK(content.ContentExists(0, data));
}

void TestInterruptedReplaceRestoresPrevious(Harness& h) {
  Section("a replacement that never closes (crash, forced exit) gives the previous save back");
  const auto data = SaveData("IM2SAVE2");
  fs::path package;
  {
    ContentManager content(&h.kernel(), h.user);
    CHECK(content.CreateContent("save_c", 0, data) == X_ERROR_SUCCESS);
    WritePackageFile(content, "save_c", "kept progress");
    package = content.GetOpenPackagePath("save_c");
    CHECK(content.CloseContent("save_c") == X_ERROR_SUCCESS);
    CHECK(content.WriteContentHeaderFile(0, data) == X_ERROR_SUCCESS);
    CHECK(content.ReplaceContent("save_c2", 0, data) == X_ERROR_SUCCESS);
    WritePackageFile(content, "save_c2", "half written");
    // The manager goes away without CloseContent, as the process would.
  }
  CHECK(ReadText(package / "slot.sav") == "half written");

  ContentManager after(&h.kernel(), h.user);
  CHECK(after.ContentExists(0, data));
  CHECK(ReadText(package / "slot.sav") == "kept progress");
  CHECK(FilesEndingWith(h.user, ".rex-previous").empty());
  CHECK(FilesEndingWith(h.user, ".rex-discard").empty());
  const auto listed = after.ListContent(1, 0, XContentType::kSavedGame, kTitleId);
  CHECK(std::count_if(listed.begin(), listed.end(),
                      [](const XCONTENT_AGGREGATE_DATA& d) { return d.file_name() == "IM2SAVE2"; }) == 1);

  Section("listing alone recovers a save left set aside");
  {
    ContentManager content(&h.kernel(), h.user);
    CHECK(content.ReplaceContent("save_c3", 0, data) == X_ERROR_SUCCESS);
    WritePackageFile(content, "save_c3", "lost write");
  }
  ContentManager lister(&h.kernel(), h.user);
  const auto relisted = lister.ListContent(1, 0, XContentType::kSavedGame, kTitleId);
  CHECK(std::none_of(relisted.begin(), relisted.end(), [](const XCONTENT_AGGREGATE_DATA& d) {
    return d.file_name().ends_with(".rex-previous") || d.file_name().ends_with(".rex-discard");
  }));
  CHECK(ReadText(package / "slot.sav") == "kept progress");
}

void TestDeleteDiscardsSetAside(Harness& h) {
  Section("deleting a save also removes a set-aside copy and reports a missing one");
  ContentManager content(&h.kernel(), h.user);
  const auto data = SaveData("IM2SAVE3");
  CHECK(content.CreateContent("save_d", 0, data) == X_ERROR_SUCCESS);
  WritePackageFile(content, "save_d", "to delete");
  CHECK(content.CloseContent("save_d") == X_ERROR_SUCCESS);
  CHECK(content.DeleteContent(0, data) == X_ERROR_SUCCESS);
  CHECK(!content.ContentExists(0, data));
  CHECK(content.DeleteContent(0, data) != X_ERROR_SUCCESS);
  CHECK(FilesEndingWith(h.user, ".rex-previous").empty());
}

void TestEnumeration(Harness& h) {
  Section("enumeration: no content, a bad device and a bad handle all report zero items");
  auto handle = h.Alloc<rex::be_u32>(4);
  auto size = h.Alloc<rex::be_u32>(4);
  CHECK(kxam::XamContentCreateEnumerator_entry(0, 0x99, 1, 0, 4, size, handle) == X_E_INVALIDARG);
  CHECK(*size == 0u);

  const uint32_t odd = static_cast<uint32_t>(rex::system::xam::DummyDeviceId::ODD);
  CHECK(kxam::XamContentCreateEnumerator_entry(0, odd, 1, 0, 4, size, handle) == X_ERROR_SUCCESS);
  CHECK(*size == 4u * sizeof(rex::system::xam::XCONTENT_DATA));
  auto buffer = h.Alloc<void>(4 * sizeof(rex::system::xam::XCONTENT_DATA));
  auto items = h.Alloc<rex::be_u32>(4);
  *items = 77u;
  CHECK(kxam::XamEnumerate_entry(*handle, 0, buffer, 4 * sizeof(rex::system::xam::XCONTENT_DATA), items, nullptr) ==
        X_ERROR_NO_MORE_FILES);
  CHECK(*items == 0u);

  *items = 77u;
  CHECK(kxam::XamEnumerate_entry(0x7FFFFFF0u, 0, buffer, 16, items, nullptr) == X_ERROR_INVALID_HANDLE);
  CHECK(*items == 0u);
}

void TestSignIn(Harness& h) {
  Section("one local profile, signed in locally, and no other user");
  const auto& profile = *h.kernel().user_profile();
  CHECK(kxam::XamUserGetSigninState_entry(0) == profile.signin_state());
  CHECK(profile.signin_state() == 1);
  for (uint32_t index : {1u, 2u, 3u, 4u, 0xFFu}) {
    CHECK(kxam::XamUserGetSigninState_entry(index) == 0);
  }
  auto xuid = h.Alloc<rex::be_u64>(8);
  CHECK(kxam::XamUserGetXUID_entry(0, 1, xuid) == static_cast<int32_t>(X_E_SUCCESS));
  CHECK(static_cast<uint64_t>(*xuid) == profile.xuid());
  CHECK((profile.xuid() & 0x00C0000000000000ull) == 0);
  CHECK(kxam::XamUserGetXUID_entry(1, 1, xuid) == static_cast<int32_t>(X_E_NO_SUCH_USER));
  CHECK(static_cast<uint64_t>(*xuid) == 0);
  CHECK(kxam::XamUserGetXUID_entry(4, 1, xuid) == static_cast<int32_t>(X_E_INVALIDARG));
  CHECK(kxam::XamUserGetXUID_entry(0, 1, nullptr) == static_cast<int32_t>(X_E_INVALIDARG));
  CHECK(kxam::XamShowSigninUI_entry(1, 0) == X_ERROR_SUCCESS);
}

void TestProfileSettings(Harness& h) {
  Section("profile settings: size query, short buffer, bad arguments and a read for user 0");
  rex::be<uint32_t> ids[2];
  ids[0] = 0x10040002u;  // XPROFILE_GAMER_YAXIS_INVERSION
  ids[1] = 0x10040003u;  // XPROFILE_OPTION_CONTROLLER_VIBRATION
  rex::be<uint32_t> size;
  size = 0u;
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 2, ids, 0, &size, nullptr, nullptr) ==
        X_ERROR_INSUFFICIENT_BUFFER);
  const uint32_t needed = size;
  CHECK(needed >= 8 + 2 * sizeof(rex::system::xam::X_USER_PROFILE_SETTING));

  auto buffer = h.Alloc<uint8_t>(needed);
  rex::be<uint32_t> short_size;
  short_size = needed - 1;
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 2, ids, 0, &short_size, buffer, nullptr) ==
        X_ERROR_INSUFFICIENT_BUFFER);
  CHECK(static_cast<uint32_t>(short_size) == needed - 1);
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 0, ids, 0, &size, buffer, nullptr) ==
        X_ERROR_INVALID_PARAMETER);
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 2, nullptr, 0, &size, buffer, nullptr) ==
        X_ERROR_INVALID_PARAMETER);
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 2, ids, 0, nullptr, buffer, nullptr) ==
        X_ERROR_INVALID_PARAMETER);
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 1, 0, nullptr, 2, ids, 0, &size, buffer, nullptr) ==
        X_ERROR_NO_SUCH_USER);

  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 2, ids, 0, &size, buffer, nullptr) == X_ERROR_SUCCESS);
  const auto* header = reinterpret_cast<const rex::be<uint32_t>*>(static_cast<uint8_t*>(buffer));
  CHECK(static_cast<uint32_t>(header[0]) == 2u);
  const auto* settings = h.memory().TranslateVirtual<const rex::system::xam::X_USER_PROFILE_SETTING*>(header[1]);
  CHECK(static_cast<uint32_t>(settings[0].setting_id) == 0x10040002u);
  CHECK(static_cast<uint32_t>(settings[1].setting_id) == 0x10040003u);

  rex::be<uint32_t> unknown[1];
  unknown[0] = 0x10040FFFu;
  size = needed;
  CHECK(kxam::XamUserReadProfileSettingsEx(0, 0, 0, nullptr, 1, unknown, 0, &size, buffer, nullptr) ==
        X_ERROR_INVALID_PARAMETER);
}

std::vector<uint8_t> ReadImage() {
  std::ifstream in(fs::path(IM2_IMAGE_FILE), std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

size_t FindXdbf(const std::vector<uint8_t>& image) {
  static constexpr uint8_t kMagic[] = {'X', 'D', 'B', 'F'};
  for (auto it = std::search(image.begin(), image.end(), std::begin(kMagic), std::end(kMagic)); it != image.end();
       it = std::search(it + 1, image.end(), std::begin(kMagic), std::end(kMagic))) {
    const size_t offset = size_t(it - image.begin());
    if (XdbfGameData(image.data() + offset, image.size() - offset).GetAchievements().size() > 0) {
      return offset;
    }
  }
  return std::string::npos;
}

bool IsPng(const rex::system::util::XdbfBlock& block) {
  static constexpr uint8_t kPng[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  return block && block.size > sizeof(kPng) && std::memcmp(block.buffer, kPng, sizeof(kPng)) == 0;
}

std::vector<AchievementInfo> ReadAchievements(const XdbfGameData& db, XLanguage wanted) {
  const XLanguage language = db.GetExistingLanguage(wanted);
  std::vector<AchievementInfo> list;
  for (const auto& entry : db.GetAchievements()) {
    AchievementInfo info;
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

std::vector<AchievementInfo> TestRealXdbf(const std::vector<uint8_t>& image) {
  Section("the game's achievement database: 50 achievements worth 1000G, icons and languages");
  const size_t offset = FindXdbf(image);
  CHECK(offset != std::string::npos);
  if (offset == std::string::npos) {
    return {};
  }
  const XdbfGameData db(image.data() + offset, image.size() - offset);
  CHECK(db.is_valid());
  CHECK(!db.title().empty());
  CHECK(IsPng(db.icon()));

  const auto english = ReadAchievements(db, XLanguage::kEnglish);
  CHECK(int(english.size()) == kAchievementCount);
  std::set<uint32_t> ids;
  int gamerscore = 0;
  int secret = 0;
  for (const AchievementInfo& info : english) {
    ids.insert(info.id);
    gamerscore += int(info.gamerscore);
    CHECK(!info.label.empty());
    CHECK(info.gamerscore > 0);
    CHECK((info.flags & kAchievementTypeMask) != 0);
    CHECK(IsPng(db.GetEntry(XdbfSection::kImage, info.image_id)));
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
              db.title().c_str());

  for (XLanguage language : {XLanguage::kFrench, XLanguage::kGerman, XLanguage::kSpanish, XLanguage::kItalian}) {
    CHECK(db.GetExistingLanguage(language) == language);
    const auto localized = ReadAchievements(db, language);
    CHECK(localized.size() == english.size());
    CHECK(localized.size() > 0 && localized[0].label != english[0].label);
  }
  CHECK(db.GetExistingLanguage(XLanguage::kKorean) == db.default_language());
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
    const XdbfGameData db(cut.data(), cut.size());
    const auto achievements = db.GetAchievements();
    CHECK(length > 64 || achievements.empty());
    CHECK(achievements.empty() || achievements.size() == size_t(kAchievementCount));
    (void)db.title();
    const auto icon = db.icon();
    CHECK(!icon || (icon.buffer >= cut.data() && icon.buffer + icon.size <= cut.data() + cut.size()));
  }

  std::vector<uint8_t> damaged(image.begin() + offset, image.begin() + offset + 0x20000);
  damaged[8] = damaged[9] = damaged[10] = damaged[11] = 0xFF;  // entry_count
  const XdbfGameData huge(damaged.data(), damaged.size());
  CHECK(huge.GetAchievements().size() <= size_t(kAchievementCount));

  std::vector<uint8_t> garbage(4096);
  for (size_t i = 0; i < garbage.size(); ++i) {
    garbage[i] = uint8_t(i * 131 + 7);
  }
  std::memcpy(garbage.data(), "XDBF", 4);
  const XdbfGameData noise(garbage.data(), garbage.size());
  (void)noise.GetAchievements();
  (void)noise.title();
  CHECK(!noise.GetEntry(XdbfSection::kImage, 1) || noise.GetEntry(XdbfSection::kImage, 1).size <= garbage.size());
}

void WriteAchievementsMessage(Harness& h, const std::vector<uint32_t>& ids) {
  auto entries = h.Alloc<uint8_t>(uint32_t(std::max<size_t>(ids.size(), 1) * 8));
  for (size_t i = 0; i < ids.size(); ++i) {
    rex::memory::store_and_swap<uint32_t>(entries.host_address() + i * 8, 0);
    rex::memory::store_and_swap<uint32_t>(entries.host_address() + i * 8 + 4, ids[i]);
  }
  auto message = h.Alloc<uint8_t>(8);
  rex::memory::store_and_swap<uint32_t>(message.host_address(), uint32_t(ids.size()));
  rex::memory::store_and_swap<uint32_t>(message.host_address() + 4, entries.guest_address());
  CHECK(h.kernel().app_manager()->DispatchMessageSync(kXgiApp, kXgiWriteAchievements, message.guest_address(), 8) ==
        X_E_SUCCESS);
}

void TestUnlockThroughXgi(Harness& h, const std::vector<AchievementInfo>& achievements) {
  Section("the game's XGIUserWriteAchievements unlocks once, notifies once and persists per title");
  if (achievements.size() < 3) {
    CHECK(false);
    return;
  }
  const fs::path store = h.user / "achievements" / "53450836.toml";
  CHECK(g_sandbox.Owns(store));
  AchievementManager& manager = h.kernel().achievements();
  h.kernel().SetLoadedAchievements(achievements);
  manager.SetUnlockSavePath(store);
  manager.LoadUnlockState();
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

  WriteAchievementsMessage(h, {achievements[0].id});
  CHECK(manager.IsUnlocked(achievements[0].id));
  CHECK(manager.GetUnlockTime(achievements[0].id) > 0);
  WriteAchievementsMessage(h, {achievements[0].id});
  WriteAchievementsMessage(h, {0xFFFFu});
  CHECK(!manager.IsUnlocked(0xFFFFu));
  WriteAchievementsMessage(h, {});
  WriteAchievementsMessage(h, {achievements[1].id, achievements[2].id});
  CHECK(notices == (std::vector<uint32_t>{achievements[0].id, achievements[1].id, achievements[2].id}));
  CHECK(toasts == notices);
  manager.UnregisterCallback(listener);

  auto message = h.Alloc<uint8_t>(8);
  rex::memory::store_and_swap<uint32_t>(message.host_address(), 5000);
  rex::memory::store_and_swap<uint32_t>(message.host_address() + 4, 0x40000000);
  CHECK(h.kernel().app_manager()->DispatchMessageSync(kXgiApp, kXgiWriteAchievements, message.guest_address(), 8) !=
        X_E_SUCCESS);
  rex::memory::store_and_swap<uint32_t>(message.host_address(), 2);
  rex::memory::store_and_swap<uint32_t>(message.host_address() + 4, 0xFFFFFFF8u);
  CHECK(h.kernel().app_manager()->DispatchMessageSync(kXgiApp, kXgiWriteAchievements, message.guest_address(), 8) !=
        X_E_SUCCESS);

  CHECK(fs::is_regular_file(store));
  AchievementManager reloaded;
  reloaded.RegisterAchievements(achievements);
  reloaded.SetUnlockSavePath(store);
  reloaded.LoadUnlockState();
  for (size_t i = 0; i < achievements.size(); ++i) {
    CHECK(reloaded.IsUnlocked(achievements[i].id) == (i < 3));
  }
  CHECK(reloaded.GetUnlockTime(achievements[0].id) == manager.GetUnlockTime(achievements[0].id));

  AchievementManager other_title;
  other_title.RegisterAchievements(achievements);
  other_title.SetUnlockSavePath(h.user / "achievements" / "4D5307E6.toml");
  other_title.LoadUnlockState();
  CHECK(!other_title.IsUnlocked(achievements[0].id));

  const auto entries = ListAchievements(reloaded);
  const AchievementSummary summary = Summarize(entries);
  CHECK(summary.total == kAchievementCount && summary.unlocked == 3);
  CHECK(summary.total_gamerscore == kTotalGamerscore);
  CHECK(UnlockPercent(summary) == 6);
}

void TestDamagedUnlockStore(Harness& h, const std::vector<AchievementInfo>& achievements) {
  Section("a damaged unlock file loads as nothing earned and is never read as an unlock");
  const fs::path store = h.user / "achievements" / "damaged.toml";
  for (const std::string& text : {std::string(), std::string("\x00\xFF garbage [[[", 14),
                                  std::string("[unlocks]\n\"x\" = \"y\"\n")}) {
    CHECK(Write(store, text));
    AchievementManager manager;
    manager.RegisterAchievements(achievements);
    manager.SetUnlockSavePath(store);
    manager.LoadUnlockState();
    CHECK(std::none_of(achievements.begin(), achievements.end(),
                       [&](const AchievementInfo& info) { return manager.IsUnlocked(info.id); }));
  }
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

  AchievementInfo hidden;
  hidden.description = "Earned text";
  hidden.flags = 1;
  CHECK(IsSecretLocked({hidden, false}));
  CHECK(EntryDescription({hidden, false}) == kSecretAchievementText);
  CHECK(EntryDescription({hidden, true}) == "Earned text");
  hidden.unachieved_description = "Locked text";
  CHECK(EntryDescription({hidden, false}) == "Locked text");

  AchievementInfo shown = hidden;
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
  rex::InitLoggingEarly();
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

  const std::vector<uint8_t> image = ReadImage();
  if (image.empty()) {
    std::printf("FAIL the analysis image %s is missing (tools\\dump-xex-images.ps1 writes it)\n", IM2_IMAGE_FILE);
    return 1;
  }
  const std::vector<AchievementInfo> achievements = TestRealXdbf(image);
  TestMalformedXdbf(image);

  Harness harness;
  if (!harness.Start()) {
    std::printf("FAIL the headless runtime did not start\n");
    return 1;
  }
  CHECK(g_sandbox.Owns(harness.user) && g_sandbox.Owns(harness.game) && g_sandbox.Owns(harness.cache));
  CHECK(harness.runtime->user_data_root() == harness.user);
  TestSaveCreateAndReopen(harness);
  TestReplaceKeepsPreviousUntilClose(harness);
  TestInterruptedReplaceRestoresPrevious(harness);
  TestDeleteDiscardsSetAside(harness);
  TestEnumeration(harness);
  TestSignIn(harness);
  TestProfileSettings(harness);
  TestUnlockThroughXgi(harness, achievements);
  TestDamagedUnlockStore(harness, achievements);
  harness.runtime.reset();
  saves_test::RunSavePersistenceTests();

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
