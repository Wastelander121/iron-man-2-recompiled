// Player and shipped config migration from the ReXGlue v0.10 names to v0.13.1, on synthetic files in an isolated folder.

#include <cstdio>
#include <filesystem>
#include <set>
#include <string>

#include "setting_access.h"
#include "setting_migration.h"
#include "settings_file.h"
#include "settings_fixture.h"
#include "test_isolation.h"

namespace {

namespace isolation = iron_man_2::test_isolation;

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

isolation::TestSandbox g_sandbox;

bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

const char kOldConfig[] =
    "# Iron Man 2 Recompiled player settings\n"
    "cache_root = \"D:/Games/IM2/cache\"\n"
    "user_data_root = \"D:/Games/IM2/user\"\n"
    "iron_man_2_language = \"pt-BR\"\n"
    "iron_man_2_ui_language = \"pt-BR\"\n"
    "gpu = \"d3d12\"\n"
    "gpu_plugin = \"d3d12\"\n"
    "d3d12_adapter = 1\n"
    "apu = \"sdl\"\n"
    "apu_max_queued_frames = 4\n"
    "resolution_scale = 2\n"
    "internal_render_scale = 75\n"
    "iron_man_2_frame_rate = 60\n"
    "iron_man_2_upscaler = \"fsr\"\n"
    "iron_man_2_upscaler_sharpness = 40\n"
    "present_fsr_sharpness_reduction = 0.5\n"
    "native_2x_msaa = true\n"
    "render_target_path_d3d12 = \"rov\"\n"
    "vsync = false\n"
    "keybind_jump = \"Space\"\n"
    "hid_mappings_file = \"gamecontrollerdb.txt\"\n"
    "iron_man_2_window_size_units = \"physical\"\n"
    "some_game_specific_key = 7\n"
    "\n"
    "[extra]\n"
    "cache_root = \"stays under the table\"\n";

void TestNamesAreRenamed() {
  const std::string migrated = iron_man_2::MigrateSettingNames(kOldConfig);
  CHECK(migrated != kOldConfig);
  for (const char* current : {"app.cache_root = ", "app.user_root = ", "iron_man_2.language = ",
                              "gpu.driver = ", "gpu.d3d12.adapter = ",
                              "apu.driver = ", "apu.max_queued_frames = ", "iron_man_2.resolution_scale = ",
                              "iron_man_2.frame_rate = ",
                              "gpu.xenos.native_2x_msaa = ",
                              "gpu.d3d12.render_target_path = ", "gpu.vsync = ", "hid.keybind_jump = ",
                              "hid.sdl.mappings_file = ", "iron_man_2.window_size_units = "}) {
    CHECK(Has(migrated, current));
  }
  CHECK(!Has(migrated, "\ncache_root = \"D:"));
  CHECK(!Has(migrated, "gpu_plugin"));
  CHECK(!Has(migrated, "ui_language"));
  for (const char* removed : {"internal_render_scale", "upscaler", "present_fsr"}) {
    CHECK(!Has(migrated, removed));
  }
  CHECK(Has(migrated, "# Iron Man 2 Recompiled player settings\n"));
  CHECK(Has(migrated, "some_game_specific_key = 7\n"));
  CHECK(Has(migrated, "[extra]\ncache_root = \"stays under the table\"\n"));
  CHECK(Has(migrated, "\"D:/Games/IM2/cache\""));
  CHECK(Has(migrated, "= \"pt-BR\"\n"));
}

void TestMigrationIsIdempotent() {
  const std::string once = iron_man_2::MigrateSettingNames(kOldConfig);
  CHECK(iron_man_2::MigrateSettingNames(once) == once);
  const std::string current_only = "iron_man_2.language = \"en\"\ngpu.vsync = true\n";
  CHECK(iron_man_2::MigrateSettingNames(current_only) == current_only);
  CHECK(iron_man_2::MigrateSettingNames("").empty());
}

void TestCurrentNameWins() {
  const std::string both = "vsync = false\ngpu.vsync = true\ncache_root = \"A\"\napp.cache_root = \"B\"\n";
  const std::string migrated = iron_man_2::MigrateSettingNames(both);
  CHECK(Has(migrated, "gpu.vsync = true\n"));
  CHECK(!Has(migrated, "vsync = false"));
  CHECK(Has(migrated, "app.cache_root = \"B\"\n"));
  CHECK(!Has(migrated, "\"A\""));
}

void TestUnknownKeysAndFormatting() {
  const std::string text = "# header\r\n  unknown_key   =   1  \r\n\r\nvsync=true # trailing\r\n";
  const std::string migrated = iron_man_2::MigrateSettingNames(text);
  CHECK(Has(migrated, "  unknown_key   =   1  \r\n"));
  CHECK(Has(migrated, "gpu.vsync=true # trailing\r\n"));
  CHECK(Has(migrated, "# header\r\n"));
}

void TestRegistryAcceptsStoredAndCurrentNames() {
  im2_test::RegisterPortSettings();
  CHECK(im2_test::HasFlag("resolution_scale") && im2_test::HasFlag("iron_man_2.resolution_scale"));
  CHECK(im2_test::SetFlag("resolution_scale", "3"));
  CHECK(im2_test::GetFlag("iron_man_2.resolution_scale") == "3");
  CHECK(im2_test::SetFlag("iron_man_2.resolution_scale", "1"));
  CHECK(im2_test::GetFlag("resolution_scale") == "1");
  CHECK(im2_test::SetFlag("iron_man_2_frame_rate", "60") && im2_test::GetFlag("iron_man_2.frame_rate") == "60");
  CHECK(im2_test::SetFlag("iron_man_2_window_size_units", "physical") &&
        im2_test::GetFlag("iron_man_2.window_size_units") == "physical");
  CHECK(iron_man_2::CanonicalSettingName("iron_man_2_window_size_units") == "iron_man_2.window_size_units");
  CHECK(iron_man_2::CanonicalSettingName("iron_man_2_relaunch_attempt") == "iron_man_2.relaunch_attempt");
  CHECK(!im2_test::HasFlag("iron_man_2_upscaler") && !im2_test::HasFlag("iron_man_2.upscaler"));
  CHECK(!im2_test::HasFlag("iron_man_2_ui_language") && !im2_test::HasFlag("iron_man_2.ui_language"));
  CHECK(!im2_test::HasFlag("iron_man_2_button_prompts") && !im2_test::HasFlag("iron_man_2.button_prompts"));
  CHECK(!im2_test::SetFlag("a_setting_nobody_registered", "1"));
  CHECK(iron_man_2::CanonicalSettingName("vsync") == "gpu.vsync");
  CHECK(iron_man_2::CanonicalSettingName("gpu.vsync") == "gpu.vsync");
  CHECK(iron_man_2::CanonicalSettingName("something_else") == "something_else");
  CHECK(iron_man_2::RenamedSetting("gpu_plugin") == std::optional<std::string>(""));
  CHECK(!iron_man_2::RenamedSetting("iron_man_2.language").has_value());
}

void TestFileMigrationKeepsBackup() {
  const std::filesystem::path dir = g_sandbox.NewDir("settings_migration");
  const std::filesystem::path file = dir / "iron_man_2.toml";
  CHECK(g_sandbox.Write(file, kOldConfig));
  CHECK(iron_man_2::MigratePlayerSettings(file, [](const std::string& text) { return iron_man_2::MigrateSettingNames(text); }));
  const std::string migrated = isolation::ReadText(file);
  CHECK(Has(migrated, "app.cache_root = "));
  CHECK(Has(migrated, "some_game_specific_key = 7\n"));
  CHECK(std::filesystem::exists(dir / "iron_man_2.toml.bak"));
  CHECK(isolation::ReadText(dir / "iron_man_2.toml.bak") == kOldConfig);
  const auto after = std::filesystem::last_write_time(file);
  CHECK(!iron_man_2::MigratePlayerSettings(file, [](const std::string& text) { return iron_man_2::MigrateSettingNames(text); }));
  CHECK(std::filesystem::last_write_time(file) == after);
  CHECK(isolation::ReadText(file) == migrated);
  CHECK(!iron_man_2::MigratePlayerSettings(dir / "missing.toml", [](const std::string& text) { return text; }));
  CHECK(iron_man_2::CheckPlayerSettings(file).state == iron_man_2::SettingsFileState::kValid);
}

void TestRemovedSdkBindsAreDropped() {
  const char kLegacyBinds[] =
      "ui.bind.debug = \"F3\"\n"
      "ui.bind.console = \"Backtick\"\n"
      "ui.bind.settings = \"F4\"\n"
      "bind.debug = \"F3\"\n"
      "bind_debug_overlay = \"F3\"\n"
      "bind_console = \"Backtick\"\n"
      "bind_settings = \"F4\"\n"
      "ui.bind.achievements = \"F7\"\n"
      "keybind_a = \"Backtick\"\n"
      "iron_man_2_show_frame_counter = true\n";
  for (const std::string_view key : iron_man_2::kRemovedSdkBinds) {
    CHECK(iron_man_2::CurrentSettingName(key) == std::optional<std::string>(std::string()));
  }
  CHECK(!iron_man_2::CurrentSettingName("ui.bind.achievements"));
  const std::filesystem::path dir = g_sandbox.NewDir("settings_sdk_binds");
  const std::filesystem::path file = dir / "iron_man_2.toml";
  CHECK(g_sandbox.Write(file, kLegacyBinds));
  CHECK(iron_man_2::MigratePlayerSettings(file, [](const std::string& text) { return iron_man_2::MigrateSettingNames(text); }));
  const std::string migrated = isolation::ReadText(file);
  CHECK(migrated ==
        "ui.bind.achievements = \"F7\"\n"
        "hid.keybind_a = \"Backtick\"\n"
        "iron_man_2.show_frame_counter = true\n");
  CHECK(isolation::ReadText(dir / "iron_man_2.toml.bak") == kLegacyBinds);
  CHECK(iron_man_2::MigrateSettingNames(migrated) == migrated);
}

void TestDamagedFileIsRepairedNotLost() {
  const std::filesystem::path dir = g_sandbox.NewDir("settings_damaged");
  const std::filesystem::path file = dir / "iron_man_2.toml";
  CHECK(g_sandbox.Write(file, "vsync = false\nthis line is not toml\niron_man_2_language = \"en\"\n"));
  const iron_man_2::SettingsFileResult result = iron_man_2::CheckPlayerSettings(file);
  CHECK(result.state == iron_man_2::SettingsFileState::kRepaired);
  CHECK(!result.dropped.empty() && !result.backup.empty() && std::filesystem::exists(result.backup));
  const std::string repaired = isolation::ReadText(file);
  CHECK(Has(repaired, "vsync = false") && Has(repaired, "iron_man_2_language"));
  CHECK(!Has(repaired, "this line is not toml"));
}

}  // namespace

struct InfrastructureOwner final : rex::SettingOwner {
  InfrastructureOwner() : rex::SettingOwner("im2_infra") {}
  REX_SETTING(bool, flag, true, "A switch");
  REX_SETTING(int, count, 4, "A count", rex::Range{1, 8});
};

struct SameScopeOwner final : rex::SettingOwner {
  SameScopeOwner() : rex::SettingOwner("im2_infra") {}
  REX_SETTING(bool, flag, false, "The same full name again");
};

void TestSettingsInfrastructure() {
  std::printf("REX_SETTING registration, identity, defaults, aliases, conflicts and persistence\n");
  im2_test::RegisterPortSettings();
  rex::SettingsRegistry& registry = rex::GetSettingsRegistry();
  {
    InfrastructureOwner owner;
    CHECK(registry.Register(owner).has_value());
    const auto flag = registry.Find("im2_infra.flag");
    const auto count = registry.Find("im2_infra.count");
    CHECK(flag.has_value() && count.has_value() && *flag != *count);
    CHECK(registry.Find("im2_infra.flag").value() == *flag);
    CHECK(owner.flag.Get() && owner.count.Get() == 4);

    SameScopeOwner duplicate;
    CHECK(!registry.Register(duplicate).has_value());
    CHECK(owner.flag.Get());  // the refused owner changed nothing

    CHECK(!registry.Find("im2_infra.nobody").has_value());
    CHECK(!registry.SetText("im2_infra.nobody", "1").has_value());
    CHECK(!registry.SetText("im2_infra.count", "9").has_value() && owner.count.Get() == 4);
    CHECK(!registry.SetText("im2_infra.count", "word").has_value() && owner.count.Get() == 4);
    CHECK(registry.SetText("im2_infra.count", "6").has_value() && owner.count.Get() == 6);

    registry.AddAlias("im2_infra_old_flag", "im2_infra.flag");
    CHECK(registry.IsAlias("im2_infra_old_flag") && !registry.IsAlias("im2_infra.flag"));
    CHECK(registry.SetText("im2_infra_old_flag", "false").has_value() && !owner.flag.Get());
    CHECK(registry.Find("im2_infra_old_flag").value() == *flag);

    const std::filesystem::path dir = g_sandbox.NewDir("settings_infrastructure");
    const std::filesystem::path file = dir / "saved.toml";
    CHECK(registry.Save(file).has_value() && std::filesystem::exists(file));
    CHECK(registry.Reset("im2_infra.flag").has_value() && registry.Reset("im2_infra.count").has_value());
    CHECK(owner.flag.Get() && owner.count.Get() == 4);
    CHECK(registry.Load(file).has_value() && !owner.flag.Get() && owner.count.Get() == 6);
    CHECK(!registry.Load(dir / "missing.toml").has_value());

    registry.Unregister(owner);
    CHECK(!registry.Find("im2_infra.flag").has_value());
  }

  // The port's own settings: one registration each, and the notification switch defaults on.
  std::set<std::string> names;
  for (rex::SettingBase* setting : registry.Enumerate("iron_man_2")) {
    CHECK(names.insert(setting->GetName()).second);
  }
  CHECK(!names.empty() && names.count("iron_man_2.achievement_notifications") == 1);
  CHECK(im2_test::GetFlag("iron_man_2.achievement_notifications") == "true");

  // Transient relaunch flags must never be saved; window_size_units loads cleanly without unknown warnings.
  CHECK(registry.SetText(rex::SettingLayer::kCommandLine, "iron_man_2.skip_launcher", "true").has_value());
  CHECK(registry.SetText(rex::SettingLayer::kCommandLine, "iron_man_2.relaunch_attempt", "2").has_value());
  const std::filesystem::path transient_dir = g_sandbox.NewDir("settings_transient");
  const std::filesystem::path transient_file = transient_dir / "saved.toml";
  CHECK(registry.Save(transient_file).has_value());
  const std::string saved_text = isolation::ReadText(transient_file);
  CHECK(!Has(saved_text, "skip_launcher"));
  CHECK(!Has(saved_text, "relaunch_attempt"));
  CHECK(iron_man_2::ResetSetting("iron_man_2.skip_launcher"));
  CHECK(iron_man_2::ResetSetting("iron_man_2.relaunch_attempt"));

  const std::filesystem::path units_file = transient_dir / "units.toml";
  CHECK(g_sandbox.Write(units_file, "iron_man_2.window_size_units = \"physical\"\n"));
  CHECK(registry.Find("iron_man_2.window_size_units").has_value());
  CHECK(registry.IsAlias("iron_man_2_window_size_units"));
  CHECK(registry.Find("iron_man_2_window_size_units").has_value());
  CHECK(registry.Load(units_file, rex::SettingLayer::kFile).has_value());
  CHECK(im2_test::GetFlag("iron_man_2.window_size_units") == "physical");
  const std::filesystem::path legacy_units_file = transient_dir / "legacy_units.toml";
  CHECK(g_sandbox.Write(legacy_units_file, "iron_man_2_window_size_units = \"physical\"\n"));
  CHECK(registry.Load(legacy_units_file, rex::SettingLayer::kFile).has_value());
  CHECK(im2_test::GetFlag("iron_man_2.window_size_units") == "physical");
}

int main() {
  TestNamesAreRenamed();
  TestMigrationIsIdempotent();
  TestCurrentNameWins();
  TestUnknownKeysAndFormatting();
  TestRegistryAcceptsStoredAndCurrentNames();
  TestFileMigrationKeepsBackup();
  TestRemovedSdkBindsAreDropped();
  TestDamagedFileIsRepairedNotLost();
  TestSettingsInfrastructure();
  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
