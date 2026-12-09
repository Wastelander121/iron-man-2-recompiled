#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>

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

// The current name for a key a player or shipped file may still hold: the port's stored names, the names ReXGlue v0.13
// renamed and the ones it retired. Empty means the setting no longer exists; nullopt means the key is current or unknown,
// and unknown keys stay in the file untouched.
inline std::optional<std::string> CurrentSettingName(std::string_view key) {
  if (std::ranges::find(kRemovedGraphicsSettings, key) != kRemovedGraphicsSettings.end() ||
      std::ranges::find(kRemovedSdkBinds, key) != kRemovedSdkBinds.end()) {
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
