#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace iron_man_2 {

// Player files, the launcher and the tests address settings by the names ReXGlue v0.10 used. The table maps each name
// the port still reads, writes or stores to the current setting; an empty target marks a setting that no longer exists.
struct SettingAlias {
  std::string_view legacy;
  std::string_view name;
};

std::span<const SettingAlias> SettingAliases();

// Returns the current name for a stored name, or the text unchanged when it is not a stored name.
std::string_view CanonicalSettingName(std::string_view key);

// The current name of a stored name, empty when the setting no longer exists, nullopt when the key is not a stored name.
std::optional<std::string> RenamedSetting(std::string_view key);

// Registers every alias the SDK does not already carry, so config files, the command line and SetText accept the stored
// names.
void RegisterSettingAliases(rex::SettingsRegistry& registry);

// Null when the registry has no setting for the name, which includes settings of modules not loaded yet.
rex::SettingBase* FindSetting(std::string_view key);

// What the launcher needs to know about a setting without its type.
struct SettingInfo {
  std::string default_text;
  std::vector<std::string> allowed;
  bool text = false;
};
bool SettingInfoFor(std::string_view key, SettingInfo& info);

// The setting's text, or an empty string when it is not registered.
std::string SettingText(std::string_view key);
bool SettingBool(std::string_view key);
int SettingInt(std::string_view key, int fallback = 0);

// Whether a file, the environment, the command line or the runtime set the value, as opposed to its default.
bool SettingIsSet(std::string_view key);

// Writes at the layer, the runtime one by default. False when the setting is unknown or refuses the value.
bool SetSettingText(std::string_view key, std::string_view text,
                    rex::SettingLayer layer = rex::SettingLayer::kRuntime);
// Writes through the registry so settings registered by plugins loaded after OnConfigure still receive the value.
bool QueueSettingText(std::string_view key, std::string_view text,
                      rex::SettingLayer layer = rex::SettingLayer::kTitle);
bool ResetSetting(std::string_view key);

}  // namespace iron_man_2
