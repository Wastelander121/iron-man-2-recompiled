#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "retired_settings.h"
#include "setting_access.h"

namespace iron_man_2 {

// Graphics options the launcher no longer offers. A saved value would stay active with no control to change it, so the
// line is dropped and the renderer's own default applies.
inline constexpr std::array<std::string_view, 16> kRemovedGraphicsSettings = {
    "iron_man_2_upscaler",
    "iron_man_2.upscaler",
    "iron_man_2_upscaler_sharpness",
    "iron_man_2.upscaler_sharpness",
    "internal_render_scale",
    "gpu.xenos.internal_render_scale",
    "present_effect",
    "gpu.xenos.present_effect",
    "present_cas_additional_sharpness",
    "gpu.xenos.present_cas_additional_sharpness",
    "present_fsr_sharpness_reduction",
    "gpu.xenos.present_fsr_sharpness_reduction",
    "present_nis_sharpness",
    "gpu.xenos.present_nis_sharpness",
    "present_fsr_max_upsampling_passes",
    "gpu.xenos.present_fsr_max_upsampling_passes",
};

// ReXGlue's developer overlay hotkeys (F3 debug, Backtick console, F4 settings), under every name a file may hold. The
// runtime registers those overlays without a hotkey, so a saved chord has nothing to rebind and the line is dropped.
inline constexpr std::array<std::string_view, 9> kRemovedSdkBinds = {
    "ui.bind.debug",      "ui.bind.console", "ui.bind.settings", "bind.debug", "bind.console", "bind.settings",
    "bind_debug_overlay", "bind_console",    "bind_settings",
};

// Launcher options replaced by the one Language setting (Launcher language) or removed (Button prompts, which follow the
// controller in use; Modern button prompts, whose icon replacement was dropped).
inline constexpr std::array<std::string_view, 6> kRemovedLauncherSettings = {
    "iron_man_2_ui_language",
    "iron_man_2.ui_language",
    "iron_man_2_button_prompts",
    "iron_man_2.button_prompts",
    "iron_man_2_modern_button_prompts",
    "iron_man_2.modern_button_prompts",
};

// The quoted or bare value of a top-level `key = value` line whose key is one of `keys`; nullopt for any other line.
inline std::optional<std::string_view> TopLevelSettingValue(std::string_view line,
                                                            std::span<const std::string_view> keys) {
  const size_t begin = line.find_first_not_of(" \t");
  const size_t eq = line.find('=');
  if (begin == std::string_view::npos || eq == std::string_view::npos || eq <= begin) {
    return std::nullopt;
  }
  const size_t key_end = line.find_last_not_of(" \t", eq - 1);
  if (key_end == std::string_view::npos || key_end < begin ||
      std::ranges::find(keys, line.substr(begin, key_end + 1 - begin)) == keys.end()) {
    return std::nullopt;
  }
  std::string_view value = line.substr(eq + 1);
  value.remove_prefix(std::min(value.size(), value.find_first_not_of(" \t")));
  if (!value.empty() && value.front() == '"') {
    const size_t close = value.find('"', 1);
    return close == std::string_view::npos ? std::nullopt : std::optional(value.substr(1, close - 1));
  }
  return value.substr(0, value.find_first_of(" \t\r\n#"));
}

// Launcher language and the game's Language were two settings. A Portuguese (Brazil) launcher over the English game
// becomes Language Portuguese (Brazil); a game language other than English is kept, with the launcher in English. The
// old line itself is dropped by MigrateSettingNames, so a second run changes nothing.
inline std::string MigrateLanguageSettings(const std::string& text) {
  static constexpr std::string_view kLegacyKeys[] = {"iron_man_2_ui_language", "iron_man_2.ui_language"};
  static constexpr std::string_view kLanguageKeys[] = {"iron_man_2_language", "iron_man_2.language"};
  std::vector<std::string_view> lines;
  for (size_t start = 0; start < text.size();) {
    const size_t end = text.find('\n', start);
    const size_t next = end == std::string::npos ? text.size() : end + 1;
    lines.emplace_back(text.data() + start, next - start);
    start = next;
  }
  std::optional<std::string_view> launcher;
  std::optional<std::string_view> game;
  std::optional<size_t> legacy_line;
  std::optional<size_t> language_line;
  for (size_t i = 0; i < lines.size(); ++i) {
    const size_t first = lines[i].find_first_not_of(" \t");
    if (first != std::string_view::npos && lines[i][first] == '[') {
      break;
    }
    if (const auto value = TopLevelSettingValue(lines[i], kLegacyKeys)) {
      launcher = value;
      legacy_line = legacy_line.value_or(i);
    } else if (const auto language = TopLevelSettingValue(lines[i], kLanguageKeys)) {
      game = language;
      language_line = i;
    }
  }
  if (launcher != "pt-BR" || (game && *game != "en")) {
    return text;
  }
  const std::string_view source = lines[language_line.value_or(*legacy_line)];
  const std::string_view ending = source.ends_with("\r\n") ? "\r\n" : source.ends_with('\n') ? "\n" : "";
  const std::string replacement = "iron_man_2.language = \"pt-BR\"" + std::string(ending);
  std::string migrated;
  migrated.reserve(text.size() + replacement.size());
  for (size_t i = 0; i < lines.size(); ++i) {
    migrated.append(i == language_line.value_or(*legacy_line) ? std::string_view(replacement) : lines[i]);
  }
  return migrated;
}

// The current name for a key a player or shipped file may still hold: the port's stored names, the names ReXGlue v0.13
// renamed and the ones it retired. Empty means the setting no longer exists; nullopt means the key is current or unknown,
// and unknown keys stay in the file untouched.
inline std::optional<std::string> CurrentSettingName(std::string_view key) {
  if (std::ranges::find(kRemovedGraphicsSettings, key) != kRemovedGraphicsSettings.end() ||
      std::ranges::find(kRemovedSdkBinds, key) != kRemovedSdkBinds.end() ||
      std::ranges::find(kRemovedLauncherSettings, key) != kRemovedLauncherSettings.end()) {
    return std::string();
  }
  if (const std::string_view retired = RetiredSettingTarget(key); !retired.empty()) {
    return std::string(retired);
  }
  return RenamedSetting(key);
}

// Renames, or drops when the setting was removed, the top-level `name = value` lines that use an old name. When the file
// already sets the current name that line wins and the old one is dropped. Comments, [table] contents, unknown keys and
// every other byte stay as they are, so a second run changes nothing.
inline std::string MigrateSettingNames(
    const std::string& text,
    const std::function<std::optional<std::string>(std::string_view)>& current = CurrentSettingName) {
  struct Key {
    std::string_view name;
    size_t begin = 0;
    size_t end = 0;
  };
  const auto key_of = [](std::string_view line) {
    size_t begin = 0;
    while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t')) {
      ++begin;
    }
    const size_t eq = line.find('=', begin);
    if (begin == line.size() || line[begin] == '#' || line[begin] == '[' || eq == std::string_view::npos) {
      return Key{};
    }
    size_t end = eq;
    while (end > begin && (line[end - 1] == ' ' || line[end - 1] == '\t')) {
      --end;
    }
    return Key{line.substr(begin, end - begin), begin, end};
  };
  const auto is_header = [](std::string_view line) {
    const size_t first = line.find_first_not_of(" \t");
    return first != std::string_view::npos && line[first] == '[';
  };
  const auto for_each_line = [&](auto&& visit) {
    bool top_level = true;
    for (size_t start = 0; start < text.size();) {
      const size_t end = text.find('\n', start);
      const size_t next = end == std::string::npos ? text.size() : end + 1;
      const std::string_view line(text.data() + start, next - start);
      start = next;
      top_level = top_level && !is_header(line);
      visit(line, top_level ? key_of(line) : Key{});
    }
  };

  bool any_old = false;
  std::set<std::string, std::less<>> set_names;
  for_each_line([&](std::string_view, const Key& key) {
    if (key.name.empty()) {
      return;
    }
    if (current(key.name)) {
      any_old = true;
    } else {
      set_names.emplace(key.name);
    }
  });
  if (!any_old) {
    return text;
  }

  std::string migrated;
  migrated.reserve(text.size());
  for_each_line([&](std::string_view line, const Key& key) {
    const std::optional<std::string> target = key.name.empty() ? std::nullopt : current(key.name);
    if (!target) {
      migrated.append(line);
      return;
    }
    if (target->empty() || !set_names.emplace(*target).second) {
      return;
    }
    migrated.append(line.substr(0, key.begin));
    migrated.append(*target);
    migrated.append(line.substr(key.end));
  });
  return migrated;
}

}  // namespace iron_man_2
