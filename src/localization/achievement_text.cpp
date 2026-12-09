#include "localization/achievement_text.h"

#include <charconv>
#include <set>

#include "embedded_file.h"
#include "localization/active_language.h"
#include "updater/sha256.h"

namespace iron_man_2 {

extern const EmbeddedFile kLocalizationFiles[];

namespace localization {
namespace {

std::vector<std::string_view> SplitTabs(std::string_view line) {
  std::vector<std::string_view> fields;
  size_t start = 0;
  for (size_t tab = line.find('\t'); tab != std::string_view::npos; tab = line.find('\t', start)) {
    fields.push_back(line.substr(start, tab - start));
    start = tab + 1;
  }
  fields.push_back(line.substr(start));
  return fields;
}

bool IsHash(std::string_view text) {
  if (text.size() != 64) return false;
  for (const char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

}  // namespace

const AchievementTextRow* AchievementTextTable::Find(uint32_t id) const {
  for (const AchievementTextRow& row : rows) {
    if (row.id == id) return &row;
  }
  return nullptr;
}

AchievementTextTable ParseAchievementTextTable(std::string_view tsv) {
  AchievementTextTable table;
  std::set<uint32_t> ids;
  size_t line_number = 0;
  bool header = false;
  while (!tsv.empty()) {
    const size_t end = tsv.find('\n');
    std::string_view line = tsv.substr(0, end);
    tsv = end == std::string_view::npos ? std::string_view() : tsv.substr(end + 1);
    ++line_number;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) continue;
    const std::string where = "line " + std::to_string(line_number) + ": ";
    if (!header) {
      header = true;
      if (line != kAchievementTextHeader) table.errors.push_back(where + "header is not " + kAchievementTextHeader);
      continue;
    }
    const std::vector<std::string_view> fields = SplitTabs(line);
    if (fields.size() != 4) {
      table.errors.push_back(where + "expected 4 columns");
      continue;
    }
    AchievementTextRow row;
    const auto [ptr, ec] = std::from_chars(fields[0].data(), fields[0].data() + fields[0].size(), row.id);
    if (ec != std::errc() || ptr != fields[0].data() + fields[0].size() || row.id == 0 || row.id > 0xFFFF) {
      table.errors.push_back(where + "bad id");
      continue;
    }
    if (!IsHash(fields[1])) {
      table.errors.push_back(where + "bad source_sha256");
      continue;
    }
    if (fields[2].empty() || fields[3].empty()) {
      table.errors.push_back(where + "empty text");
      continue;
    }
    if (!ids.insert(row.id).second) {
      table.errors.push_back(where + "duplicate id");
      continue;
    }
    row.source_sha256 = fields[1];
    row.name = fields[2];
    row.detail = fields[3];
    table.rows.push_back(std::move(row));
  }
  if (!header) table.errors.push_back("no header");
  return table;
}

std::string AchievementSourceSha256(std::string_view label, std::string_view description) {
  std::string source;
  source.reserve(label.size() + 1 + description.size());
  source.append(label).append("\n").append(description);
  return trg::update::Sha256Hex(source);
}

const AchievementTextTable& PortugueseBrazilAchievementText() {
  static const AchievementTextTable table = [] {
    for (const EmbeddedFile* file = kLocalizationFiles; file->name; ++file) {
      if (std::string_view(file->name) == "achievements.tsv") {
        return ParseAchievementTextTable(std::string_view(reinterpret_cast<const char*>(file->data), file->size));
      }
    }
    AchievementTextTable missing;
    missing.errors.push_back("achievements.tsv is not embedded");
    return missing;
  }();
  return table;
}

rex::Achievement TranslateAchievement(const rex::Achievement& achievement, const AchievementTextTable& table) {
  rex::Achievement translated = achievement;
  const AchievementTextRow* row = table.Find(achievement.id);
  if (!row || AchievementSourceSha256(achievement.label, achievement.description) != row->source_sha256) {
    return translated;
  }
  translated.label = row->name;
  translated.description = row->detail;
  if (achievement.unachieved_description == achievement.description) {
    translated.unachieved_description = row->detail;
  }
  return translated;
}

rex::Achievement LocalizedAchievement(const rex::Achievement& achievement) {
  return PortugueseBrazilSelected() ? TranslateAchievement(achievement, PortugueseBrazilAchievementText())
                                    : achievement;
}

AchievementCatalogTranslation TranslateAchievementCatalog(rex::xam::IAchievementManager& manager,
                                                          const AchievementTextTable& table) {
  AchievementCatalogTranslation result;
  std::vector<rex::Achievement> catalog = manager.ListAchievements();
  result.total = catalog.size();
  for (rex::Achievement& info : catalog) {
    const rex::Achievement translated = TranslateAchievement(info, table);
    if (translated.label != info.label || translated.description != info.description) {
      info = translated;
      ++result.translated;
    }
  }
  if (result.translated > 0 && !manager.RegisterAchievements(catalog)) {
    result.translated = 0;
    result.failed = true;
  }
  return result;
}

}  // namespace localization
}  // namespace iron_man_2
