#include "launcher_achievements.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <functional>
#include <unordered_set>
#include <utility>

#include <toml++/toml.hpp>

#include <rex/filesystem/file_system_factory.h>
#include <rex/kernel/types/content.h>
#include <rex/logging/log_category.h>
#include <rex/result.h>

namespace iron_man_2 {
namespace {

namespace fs = std::filesystem;

fs::path FindDefaultXex(const fs::path& game_dir) {
  std::error_code ec;
  for (const char* name : {"default.xex", "Default.xex"}) {
    const fs::path candidate = game_dir / name;
    if (fs::is_regular_file(candidate, ec) && !ec) {
      return candidate;
    }
  }
  return {};
}

std::string Lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}

// Finds a child of `dir` by name ignoring case, so a Linux user directory written as "Achievements" still resolves.
fs::path FindChildNoCase(const fs::path& dir, const std::string& name) {
  std::error_code ec;
  const fs::path exact = dir / name;
  if (fs::exists(exact, ec)) {
    return exact;
  }
  const std::string wanted = Lower(name);
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (Lower(it->path().filename().string()) == wanted) {
      return it->path();
    }
  }
  return {};
}

// <user_dir>/achievements/<TITLEID>.toml: [unlocked.<id>] tables or an id array, as the SDK reads them. Missing or
// unreadable means nothing unlocked.
std::unordered_set<uint32_t> ReadUnlockedIds(const fs::path& user_dir, uint32_t title_id) {
  std::unordered_set<uint32_t> ids;
  if (user_dir.empty()) {
    return ids;
  }
  const fs::path dir = FindChildNoCase(user_dir, "achievements");
  if (dir.empty()) {
    return ids;
  }
  const fs::path file = FindChildNoCase(dir, std::format("{:08X}.toml", title_id));
  if (file.empty()) {
    return ids;
  }
  toml::table parsed;
  try {
    parsed = toml::parse_file(file.string());
  } catch (const std::exception&) {
    REXLOG_WARN("Launcher achievements: unlock file unreadable: {}", file.string());
    return ids;
  }
  if (const toml::table* unlocked = parsed["unlocked"].as_table()) {
    for (const auto& [key, value] : *unlocked) {
      (void)value;
      try {
        if (const uint32_t id = static_cast<uint32_t>(std::stoul(std::string(key.str())))) {
          ids.insert(id);
        }
      } catch (...) {
      }
    }
  } else if (const toml::array* list = parsed["unlocked"].as_array()) {
    for (const toml::node& node : *list) {
      if (const auto id = node.value<int64_t>(); id && *id > 0 && *id <= UINT32_MAX) {
        ids.insert(static_cast<uint32_t>(*id));
      }
    }
  }
  return ids;
}

struct StaticXdbf {
  rex::filesystem::XEXTitleXDBF title;
  std::string failure;
};

StaticXdbf ReadXdbfFromXex(const fs::path& xex_path) {
  StaticXdbf out;
  auto* factory = REX_INTERFACE(rex::filesystem::IFileSystemFactory);
  if (!factory) {
    out.failure = "file system factory unavailable";
    return out;
  }
  std::vector<uint8_t> file;
  {
    std::ifstream stream(xex_path, std::ios::binary | std::ios::ate);
    if (!stream) {
      out.failure = "default.xex could not be opened";
      return out;
    }
    file.resize(size_t(stream.tellg()));
    stream.seekg(0);
    stream.read(reinterpret_cast<char*>(file.data()), std::streamsize(file.size()));
  }
  auto opened = factory->OpenXEXTitleXDBF(std::span<const uint8_t>(file));
  if (!opened) {
    out.failure = opened.error().category == rex::ErrorCategory::kNotFound ? "default.xex has no title resource"
                                                                           : "default.xex header is invalid";
    return out;
  }
  out.title = std::move(*opened);
  if (!out.title.xdbf || !out.title.xdbf->IsValid()) {
    out.title.xdbf.reset();
    out.failure = "XDBF container missing or invalid in default.xex";
  }
  return out;
}

}  // namespace

std::vector<AchievementEntry> ReadAchievementEntries(const rex::filesystem::IXDBFTitleData& xdbf,
                                                     uint32_t requested_language,
                                                     const std::function<bool(uint32_t)>& unlocked,
                                                     AchievementIconCache* icons, uint32_t* resolved_language,
                                                     int* icons_available) {
  const rex::kernel::XLanguage lang =
      xdbf.GetSupportedLanguage(rex::kernel::ToXLanguage(requested_language));
  if (resolved_language) {
    *resolved_language = static_cast<uint32_t>(lang);
  }
  int available = 0;
  std::vector<AchievementEntry> entries;
  for (const auto& raw : xdbf.GetAchievements()) {
    if (uint16_t(raw.id) == 0) {
      continue;
    }
    rex::Achievement info;
    info.id = uint16_t(raw.id);
    info.label = xdbf.GetStringTableEntry(lang, uint16_t(raw.label_id));
    info.description = xdbf.GetStringTableEntry(lang, uint16_t(raw.description_id));
    info.unachieved_description = xdbf.GetStringTableEntry(lang, uint16_t(raw.unachieved_id));
    info.image_id = uint32_t(raw.image_id);
    info.gamerscore = uint16_t(raw.gamerscore);
    info.flags = uint32_t(raw.flags);
    if (info.image_id != 0) {
      if (icons) {
        available += icons->AddFromXdbf(xdbf, info.image_id);
      } else if (xdbf.GetEntry(rex::filesystem::XDBFSection::kImage, info.image_id)) {
        ++available;
      }
    }
    const bool is_unlocked = unlocked ? unlocked(info.id) : false;
    info.unlocked = is_unlocked;
    entries.push_back({std::move(info), is_unlocked});
  }
  if (icons_available) {
    *icons_available = available;
  }
  return entries;
}

LauncherAchievements::LauncherAchievements(const std::filesystem::path& game_dir,
                                           const std::filesystem::path& user_dir, uint32_t language)
    : language_(language) {
  const fs::path xex_path = FindDefaultXex(game_dir);
  if (xex_path.empty()) {
    REXLOG_WARN("Launcher achievements: default.xex not found in the installed game directory");
    return;
  }
  StaticXdbf xdbf = ReadXdbfFromXex(xex_path);
  if (!xdbf.title.xdbf) {
    REXLOG_WARN("Launcher achievements: {}", xdbf.failure);
    return;
  }
  const std::unordered_set<uint32_t> unlocked = ReadUnlockedIds(user_dir, xdbf.title.title_id);
  int icons = 0;
  uint32_t resolved = language;
  entries_ = ReadAchievementEntries(
      *xdbf.title.xdbf, language, [&unlocked](uint32_t id) { return unlocked.count(id) != 0; }, &icons_, &resolved,
      &icons);
  ok_ = !entries_.empty();
  if (ok_) {
    REXLOG_INFO("Launcher achievements: {} definitions, {} icons, language {} -> {}", entries_.size(), icons, language,
                resolved);
  }
}

LauncherAchievements::~LauncherAchievements() { icons_.Clear(); }

ImTextureID LauncherAchievements::Icon(const rex::Achievement& info) {
  if (UiTexture* texture = icons_.GetIcon(info)) {
    return texture->Id();
  }
  return {};
}

}  // namespace iron_man_2
