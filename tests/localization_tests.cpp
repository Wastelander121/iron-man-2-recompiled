// Portuguese (Brazil): the one Language setting and its migration, the embedded game text and achievement tables, the
// translated DVD_StringTables.pkg built on synthetic packages, and the cache written only under an isolated folder.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "embedded_file.h"
#include "gameplay_qol.h"
#include "language.h"
#include "localization/achievement_text.h"
#include "localization/active_language.h"
#include "localization/game_text.h"
#include "localization/ui_text.h"
#include "setting_migration.h"
#include "settings_file.h"
#include "test_isolation.h"
#include "updater/sha256.h"
#include "updater/third_party/miniz/miniz.h"

#include <rex/ppc/recompiled_code.h>

REX_EXTERN(__imp__sub_82308150) {}
REX_EXTERN(__imp__sub_82229538) {}

namespace iron_man_2 {
extern const EmbeddedFile kLocalizationFiles[];
}

namespace {

namespace fs = std::filesystem;
namespace isolation = iron_man_2::test_isolation;
namespace l10n = iron_man_2::localization;
using iron_man_2::kLanguageDefault;
using iron_man_2::kPortugueseBrazilKey;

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

bool Has(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }

std::string Source(const char* relative) { return isolation::ReadText(fs::path(IM2_REPO_ROOT) / relative); }

// --- UTF-8 and the game font -----------------------------------------------------------------------------------

bool DecodeUtf8(std::string_view text, std::vector<uint32_t>& out) {
  out.clear();
  for (size_t i = 0; i < text.size();) {
    const auto c = uint8_t(text[i]);
    const int length = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!length || i + length > text.size()) return false;
    uint32_t cp = length == 1 ? c : c & (0x7F >> length);
    for (int k = 1; k < length; ++k) {
      const auto next = uint8_t(text[i + k]);
      if ((next & 0xC0) != 0x80) return false;
      cp = cp << 6 | (next & 0x3F);
    }
    out.push_back(cp);
    i += length;
  }
  return true;
}

// The Agency FB atlases of DVD_UI_Global.pkg (tools/localization/ptbr.py FONT and CP1252).
bool GameFontDraws(uint32_t cp) {
  static const std::set<uint32_t> punctuation = {0xA0,   0xA1,   0xA9,   0xAE,   0xBA,   0x152,  0x153,
                                                 0x2018, 0x2019, 0x201C, 0x201D, 0x2013, 0x2014, 0x02DC,
                                                 0x2122};
  return (cp >= 0x20 && cp < 0x7F) || (cp >= 0xBF && cp <= 0xFD) || punctuation.count(cp);
}

// --- Synthetic DVD_StringTables.pkg ----------------------------------------------------------------------------

void PutU32(std::vector<uint8_t>& data, size_t at, uint32_t value) {
  data[at] = uint8_t(value >> 24);
  data[at + 1] = uint8_t(value >> 16);
  data[at + 2] = uint8_t(value >> 8);
  data[at + 3] = uint8_t(value);
}

uint32_t GetU32(const std::vector<uint8_t>& data, size_t at) {
  return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | data[at + 3];
}

l10n::StringTable MakeTable(uint32_t language, const std::vector<std::string>& texts) {
  l10n::StringTable table;
  table.prefix.assign(0x10, 0);
  table.head[0] = 0;
  table.head[1] = 4;
  table.head[2] = language;
  uint32_t id = 0x1000;
  for (const std::string& text : texts) {
    l10n::StringTableRecord record;
    record.fields[0] = 0;
    record.fields[1] = 4;
    record.fields[2] = 8;
    record.id = id++;
    record.text = text;
    table.records.push_back(record);
  }
  return table;
}

std::vector<uint8_t> Deflate(const std::vector<uint8_t>& raw) {
  mz_ulong size = mz_compressBound(mz_ulong(raw.size()));
  std::vector<uint8_t> out(size);
  mz_compress2(out.data(), &size, raw.data(), mz_ulong(raw.size()), 6);
  out.resize(size);
  return out;
}

std::vector<uint8_t> Inflate(const std::vector<uint8_t>& package, size_t offset, size_t raw_size) {
  std::vector<uint8_t> raw(raw_size);
  mz_ulong size = mz_ulong(raw_size);
  if (mz_uncompress(raw.data(), &size, package.data() + offset, mz_ulong(package.size() - offset)) != MZ_OK) {
    return {};
  }
  return raw;
}

constexpr size_t kEnglishHeader = 0x100;
constexpr size_t kEnglishData = 0x200;
constexpr size_t kFrenchData = 0x1200;
constexpr size_t kPackageSize = 0x2000;

// The game's layout: a directory of 9-word entries, a header chunk and a zlib slot per language.
std::vector<uint8_t> MakePackage(const std::vector<std::string>& english, const std::vector<std::string>& french) {
  std::vector<uint8_t> package(kPackageSize, 0xEE);
  std::fill(package.begin(), package.begin() + kEnglishHeader, uint8_t(0));
  PutU32(package, 0x20, 4);
  const auto entry = [&](size_t index, uint32_t offset, uint32_t size, uint32_t kind, uint32_t language) {
    const size_t at = 0x24 + index * 0x24;
    PutU32(package, at, offset);
    PutU32(package, at + 4, size);
    PutU32(package, at + 8, kind);
    PutU32(package, at + 24, language);
  };
  const std::vector<uint8_t> english_raw = l10n::BuildStringTable(MakeTable(1, english));
  const std::vector<uint8_t> french_raw = l10n::BuildStringTable(MakeTable(4, french));
  entry(0, kEnglishHeader, 0x28, 1, 1);
  entry(1, kEnglishData, uint32_t(english_raw.size()), 0x00100000, 1);
  entry(2, 0x180, 0x28, 1, 4);
  entry(3, kFrenchData, uint32_t(french_raw.size()), 0x00100000, 4);
  std::fill(package.begin() + kEnglishHeader, package.begin() + kEnglishHeader + 0x28, uint8_t(0));
  PutU32(package, kEnglishHeader + 0x1C, uint32_t(english_raw.size() - 0x10));
  PutU32(package, kEnglishHeader + 0x24, uint32_t(english_raw.size() - 0x10));
  for (const auto& [offset, raw, end] : {std::tuple{kEnglishData, english_raw, kFrenchData},
                                         std::tuple{kFrenchData, french_raw, kPackageSize}}) {
    const std::vector<uint8_t> packed = Deflate(raw);
    std::fill(package.begin() + offset, package.begin() + end, uint8_t(0));
    std::copy(packed.begin(), packed.end(), package.begin() + offset);
  }
  return package;
}

l10n::GameTextSheet SheetOf(const std::map<std::string, std::string>& translations) {
  l10n::GameTextSheet sheet;
  for (const auto& [english, portuguese] : translations) {
    sheet.by_source_sha256[trg::update::Sha256Hex(english)] = portuguese;
  }
  return sheet;
}

// --- Tests -----------------------------------------------------------------------------------------------------

void TestLanguageList() {
  std::printf("Language: one list, English first and by default\n");
  const char* order[] = {"en", "pt-BR", "fr", "de", "it", "es"};
  CHECK(iron_man_2::kLanguages.size() == std::size(order));
  for (size_t i = 0; i < std::size(order); ++i) {
    CHECK(std::string_view(iron_man_2::kLanguages[i].key) == order[i]);
  }
  CHECK(std::string_view(kLanguageDefault) == "en");
  CHECK(iron_man_2::LanguageFor(kPortugueseBrazilKey).xbox_language == iron_man_2::LanguageFor("en").xbox_language);
  CHECK(std::string_view(iron_man_2::LanguageFor("").key) == "en");
  for (const char* key : order) {
    l10n::SetActiveLanguage(key);
    CHECK(l10n::PortugueseBrazilSelected() == (std::string_view(key) == kPortugueseBrazilKey));
  }
  l10n::SetActiveLanguage(kLanguageDefault);
}

void TestLanguageMigration() {
  std::printf("Launcher language and Language become one setting\n");
  using iron_man_2::MigrateLanguageSettings;
  using iron_man_2::MigrateSettingNames;
  const auto migrate = [](const std::string& text) { return MigrateSettingNames(MigrateLanguageSettings(text)); };
  const std::string portuguese_launcher = "iron_man_2_language = \"en\"\niron_man_2_ui_language = \"pt-BR\"\nvsync = true\n";
  const std::string a = migrate(portuguese_launcher);
  CHECK(Has(a, "iron_man_2.language = \"pt-BR\"\n"));
  CHECK(!Has(a, "ui_language") && !Has(a, "\"en\""));
  CHECK(Has(a, "gpu.vsync = true\n"));
  CHECK(migrate(a) == a);
  const std::string only_launcher = "# notes\r\niron_man_2.ui_language = \"pt-BR\"\r\nmnk_mode = false\r\n";
  const std::string b = migrate(only_launcher);
  CHECK(Has(b, "# notes\r\niron_man_2.language = \"pt-BR\"\r\n") && Has(b, "hid.mnk_mode = false\r\n"));
  CHECK(migrate(b) == b);
  const std::string french_game = "iron_man_2_ui_language = \"pt-BR\"\niron_man_2_language = \"fr\"\n";
  const std::string c = migrate(french_game);
  CHECK(Has(c, "iron_man_2.language = \"fr\"\n") && !Has(c, "pt-BR"));
  const std::string english_launcher = "iron_man_2_ui_language = \"en\"\niron_man_2.language = \"de\"\n";
  CHECK(migrate(english_launcher) == "iron_man_2.language = \"de\"\n");
  const std::string current = "iron_man_2.language = \"pt-BR\"\n";
  CHECK(migrate(current) == current);
  const std::string table = "[extra]\niron_man_2_ui_language = \"pt-BR\"\n";
  CHECK(MigrateLanguageSettings(table) == table);
  const std::string prompts = "iron_man_2_button_prompts = \"playstation\"\niron_man_2.button_prompts = \"xbox\"\n"
                              "iron_man_2.skip_intro = true\n";
  CHECK(migrate(prompts) == "iron_man_2.skip_intro = true\n");
  const std::string modern = "iron_man_2_modern_button_prompts = true\niron_man_2.modern_button_prompts = false\n"
                             "iron_man_2.frame_rate = 60\n";
  CHECK(migrate(modern) == "iron_man_2.frame_rate = 60\n");

  const fs::path dir = g_sandbox.NewDir("language_migration");
  CHECK(!dir.empty());
  const fs::path file = dir / "iron_man_2.toml";
  CHECK(g_sandbox.Write(file, portuguese_launcher));
  CHECK(iron_man_2::MigratePlayerSettings(file, migrate));
  CHECK(isolation::ReadText(file) == a);
  CHECK(isolation::ReadText(dir / "iron_man_2.toml.bak") == portuguese_launcher);
  CHECK(!iron_man_2::MigratePlayerSettings(file, migrate));
}

void TestTokens() {
  std::printf("button tags and format conversions\n");
  using Tokens = std::vector<std::string>;
  CHECK(l10n::TextTokens("Press ^button_A^ to ^start^") == (Tokens{"^button_A^", "^start^"}));
  CHECK(l10n::TextTokens("^SUBST_1^ KB and %d of %5.2f &#169; <b>") ==
        (Tokens{"%5.2f", "%d", "&#169;", "<b>", "^SUBST_1^"}));
  CHECK(l10n::TextTokens("98% big").size() == 1);
  CHECK(l10n::TextTokens("100%").empty() && l10n::TextTokens("^^ a^b <> &#;").empty());
}

void TestEmbeddedGameText() {
  std::printf("the embedded game text sheet\n");
  const l10n::GameTextSheet& sheet = l10n::PortugueseBrazilGameText();
  CHECK(sheet.errors.empty());
  CHECK(sheet.by_source_sha256.size() == 1415);
  const std::string repo = Source("localization/pt-BR/sheets/strings.json");
  bool embedded_current = false;
  for (const iron_man_2::EmbeddedFile* file = iron_man_2::kLocalizationFiles; file->name; ++file) {
    if (std::string_view(file->name) == "strings.json") {
      embedded_current = repo == std::string_view(reinterpret_cast<const char*>(file->data), file->size);
    }
  }
  CHECK(embedded_current);
  CHECK(l10n::ParseGameTextSheet(repo).by_source_sha256 == sheet.by_source_sha256);
  std::set<uint32_t> used;
  size_t unsupported = 0;
  size_t placeholders = 0;
  std::vector<uint32_t> cps;
  for (const auto& [hash, text] : sheet.by_source_sha256) {
    CHECK(trg::update::IsValidSha256(hash) && !text.empty());
    CHECK(DecodeUtf8(text, cps));
    for (uint32_t cp : cps) {
      used.insert(cp);
      unsupported += !GameFontDraws(cp);
    }
    for (size_t at = text.find("TODO"); at != std::string::npos; at = text.find("TODO", at + 1)) {
      const auto letter = [&](size_t i) { return i < text.size() && std::isalpha(uint8_t(text[i])); };
      placeholders += (at == 0 || !letter(at - 1)) && !letter(at + 4);
    }
    placeholders += Has(text, "lorem ipsum");
  }
  CHECK(unsupported == 0);
  CHECK(placeholders == 0);
  for (uint32_t accent : {0xE1u, 0xE0u, 0xE2u, 0xE3u, 0xE9u, 0xEAu, 0xEDu, 0xF3u, 0xF4u, 0xF5u, 0xFAu, 0xE7u, 0xC9u,
                          0xC3u, 0xC7u, 0xD3u}) {
    CHECK(used.count(accent));
  }
  CHECK(!used.count(0xAA));
  CHECK(l10n::ParseGameTextSheet("{\"entries\":[{\"source_sha256\":\"00\",\"pt_br\":\"x\"}]}").errors.size() == 1);
  CHECK(!l10n::ParseGameTextSheet("not json").errors.empty());
}

void TestStringTableRoundTrip() {
  std::printf("string tables rebuild byte for byte\n");
  for (const std::vector<std::string>& texts :
       {std::vector<std::string>{"", "A", "Press ^button_A^", "odd length!"}, std::vector<std::string>{"x"}}) {
    const std::vector<uint8_t> raw = l10n::BuildStringTable(MakeTable(1, texts));
    l10n::StringTable parsed;
    std::string error;
    CHECK(l10n::ParseStringTable(raw, parsed, error) && error.empty());
    CHECK(l10n::BuildStringTable(parsed) == raw);
    CHECK(parsed.records.size() == texts.size() && parsed.records.back().text == texts.back());
  }
  l10n::StringTable parsed;
  std::string error;
  CHECK(!l10n::ParseStringTable(std::vector<uint8_t>(8, 0), parsed, error) && !error.empty());
}

void TestTranslatedPackage() {
  std::printf("the translated package: English slot only, tags kept, fallbacks\n");
  const std::vector<std::string> english = {"", "Continue", "Press ^button_A^ to jump", "Iron Man", "Untranslated"};
  const std::vector<std::string> french = {"", "Continuer", "Appuyez sur ^button_A^", "Iron Man", "Rien"};
  const std::vector<uint8_t> package = MakePackage(english, french);
  const l10n::GameTextSheet sheet = SheetOf({{"Continue", "Continuar"},
                                             {"Press ^button_A^ to jump", "Pressione ^button_A^ para pular"},
                                             {"Iron Man", "Homem de Ferro (^button_B^)"}});
  const l10n::StringTableOverlay overlay = l10n::TranslateStringTables(package, sheet);
  CHECK(overlay.error.empty());
  CHECK(overlay.served == 2 && overlay.tags_differ == 1 && overlay.untranslated == 1);
  CHECK(overlay.package.size() == package.size());
  const size_t raw_size = GetU32(overlay.package, 0x24 + 1 * 0x24 + 4);
  l10n::StringTable translated;
  std::string error;
  CHECK(l10n::ParseStringTable(Inflate(overlay.package, kEnglishData, raw_size), translated, error));
  CHECK(translated.records.size() == english.size());
  if (translated.records.size() == english.size()) {
    CHECK(translated.records[0].text.empty());
    CHECK(translated.records[1].text == "Continuar");
    CHECK(translated.records[2].text == "Pressione ^button_A^ para pular");
    CHECK(translated.records[3].text == "Iron Man");
    CHECK(translated.records[4].text == "Untranslated");
    CHECK(translated.records[1].id == 0x1001 && translated.head[2] == 1);
  }
  CHECK(GetU32(overlay.package, kEnglishHeader + 0x1C) == raw_size - 0x10);
  CHECK(GetU32(overlay.package, kEnglishHeader + 0x24) == raw_size - 0x10);
  CHECK(std::equal(package.begin() + kFrenchData, package.end(), overlay.package.begin() + kFrenchData));
  CHECK(std::equal(package.begin() + 0x24 + 2 * 0x24, package.begin() + kEnglishHeader,
                   overlay.package.begin() + 0x24 + 2 * 0x24));
  CHECK(std::equal(package.begin() + 0x180, package.begin() + kEnglishData, overlay.package.begin() + 0x180));

  const l10n::StringTableOverlay english_only = l10n::TranslateStringTables(package, l10n::GameTextSheet{});
  CHECK(english_only.error.empty() && english_only.served == 0 && english_only.untranslated == 4);
  CHECK(Inflate(english_only.package, kEnglishData, raw_size).size() == raw_size);

  const l10n::GameTextSheet huge = SheetOf({{"Continue", std::string(9000, 'x') + "y"}});
  // About 4.7 bits a letter, so 9000 letters cannot fit the 4096-byte slot compressed.
  std::string noise;
  for (uint32_t i = 0, x = 12345; i < 9000; ++i) {
    x = x * 1103515245u + 12345u;
    noise.push_back(char('a' + (x >> 16) % 26));
  }
  const l10n::StringTableOverlay overflow = l10n::TranslateStringTables(package, SheetOf({{"Continue", noise}}));
  CHECK(!overflow.error.empty() && overflow.package.empty());
  CHECK(l10n::TranslateStringTables(package, huge).error.empty());

  std::vector<uint8_t> broken = package;
  broken[kEnglishData] ^= 0xFF;
  CHECK(!l10n::TranslateStringTables(broken, sheet).error.empty());
  CHECK(!l10n::TranslateStringTables(std::vector<uint8_t>(16, 0), sheet).error.empty());
}

void TestPreparedCache() {
  std::printf("the translated package is written atomically to the cache only\n");
  const std::vector<uint8_t> package = MakePackage({"Continue"}, {"Continuer"});
  const l10n::GameTextSheet sheet = SheetOf({{"Continue", "Continuar"}});
  const fs::path dir = g_sandbox.NewDir("game_text_cache");
  CHECK(!dir.empty());
  const fs::path cache = dir / "cache" / "localization" / "pt-BR";
  const l10n::PreparedGameText first = l10n::PrepareGameTextOverlay(package, sheet, cache);
  CHECK(first.overlay.error.empty() && first.file == cache / l10n::kStringTablesPackage);
  CHECK(fs::file_size(first.file) == package.size());
  CHECK(!fs::exists(cache / "DVD_StringTables.pkg.tmp"));
  const auto written = fs::last_write_time(first.file);
  const l10n::PreparedGameText again = l10n::PrepareGameTextOverlay(package, sheet, cache);
  CHECK(again.overlay.error.empty() && fs::last_write_time(again.file) == written);
  CHECK(!l10n::PrepareGameTextOverlay(package, sheet, fs::path("relative/cache")).overlay.error.empty());
  CHECK(!l10n::PrepareGameTextOverlay(package, sheet, fs::path()).overlay.error.empty());
  CHECK(!fs::exists(fs::path("relative")));
  size_t files = 0;
  for (const auto& item : fs::recursive_directory_iterator(dir)) files += item.is_regular_file();
  CHECK(files == 1);
}

std::vector<uint8_t> ReadBytes(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return {};
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

fs::path FindInstalledGame(const fs::path& root) {
  std::error_code ec;
  const fs::path builds = root / "out" / "build";
  if (!fs::is_directory(builds, ec)) return {};
  for (const auto& entry : fs::directory_iterator(builds, ec)) {
    const fs::path game = entry.path() / "game";
    if (fs::exists(game / "DVD_StringTables.pkg", ec) &&
        fs::exists(game / "DVD_CoreGameCode_ReleaseFinal.pkg", ec)) {
      return game;
    }
  }
  return {};
}

void TestMenusAndTranslationTogether() {
  std::printf("the menu overlay and the Portuguese table are independent and read only\n");
  const fs::path game = FindInstalledGame(fs::path(IM2_REPO_ROOT));
  if (game.empty()) {
    std::printf("  SKIP combined package test: no installed game with both packages\n");
    return;
  }
  const std::vector<uint8_t> tables = ReadBytes(game / "DVD_StringTables.pkg");
  const std::vector<uint8_t> core = ReadBytes(game / "DVD_CoreGameCode_ReleaseFinal.pkg");
  CHECK(!tables.empty() && !core.empty());
  const l10n::StringTableOverlay translated = l10n::TranslateStringTables(tables, l10n::PortugueseBrazilGameText());
  CHECK(translated.error.empty());
  CHECK(translated.served > 1000);
  CHECK(translated.compressed <= translated.capacity);
  const iron_man_2::GameplayQoLPackage menus = iron_man_2::PatchCoreGameCodePackage(core, "pt-BR");
  CHECK(menus.error.empty());
  CHECK(menus.compressed <= menus.capacity);
  CHECK(ReadBytes(game / "DVD_StringTables.pkg") == tables);
  CHECK(ReadBytes(game / "DVD_CoreGameCode_ReleaseFinal.pkg") == core);
}

void TestAchievementText() {
  std::printf("achievements: text only, ids and everything else kept\n");
  const l10n::AchievementTextTable& table = l10n::PortugueseBrazilAchievementText();
  CHECK(table.errors.empty());
  CHECK(table.rows.size() == 50);
  std::set<uint32_t> ids;
  std::vector<uint32_t> cps;
  for (const l10n::AchievementTextRow& row : table.rows) {
    ids.insert(row.id);
    CHECK(!row.name.empty() && !row.detail.empty());
    CHECK(DecodeUtf8(row.name, cps) && DecodeUtf8(row.detail, cps));
  }
  std::set<uint32_t> expected;
  for (uint32_t id = 2; id <= 53; ++id) {
    if (id != 12 && id != 16) expected.insert(id);
  }
  CHECK(ids == expected);

  l10n::AchievementTextTable synthetic = l10n::ParseAchievementTextTable(
      std::string(l10n::kAchievementTextHeader) + "\n7\t" + l10n::AchievementSourceSha256("Label", "Detail") +
      "\tR\xC3\xB3tulo\tDescri\xC3\xA7\xC3\xA3o\n");
  CHECK(synthetic.errors.empty() && synthetic.rows.size() == 1);
  rex::Achievement source;
  source.id = 7;
  source.label = "Label";
  source.description = "Detail";
  source.unachieved_description = "Detail";
  source.gamerscore = 25;
  source.image_id = 99;
  source.flags = 0x13;
  source.unlocked = true;
  source.unlock_time = 1234;
  const rex::Achievement translated = l10n::TranslateAchievement(source, synthetic);
  CHECK(translated.label == "R\xC3\xB3tulo" && translated.description == "Descri\xC3\xA7\xC3\xA3o");
  CHECK(translated.unachieved_description == translated.description);
  CHECK(translated.id == 7 && translated.gamerscore == 25 && translated.image_id == 99 && translated.flags == 0x13 &&
        translated.unlocked && translated.unlock_time == 1234);
  rex::Achievement own_locked = source;
  own_locked.unachieved_description = "Secret";
  CHECK(l10n::TranslateAchievement(own_locked, synthetic).unachieved_description == "Secret");
  rex::Achievement changed = source;
  changed.description = "Another";
  CHECK(l10n::TranslateAchievement(changed, synthetic).label == "Label");
  rex::Achievement other = source;
  other.id = 8;
  CHECK(l10n::TranslateAchievement(other, synthetic).label == "Label");
  l10n::SetActiveLanguage(kLanguageDefault);
  CHECK(l10n::LocalizedAchievement(source).label == "Label");

  for (const char* bad : {"", "id\tsource_sha256\n", "id\tsource_sha256\tname_pt\tdetail_pt\n0\tab\tx\ty\n",
                          "id\tsource_sha256\tname_pt\tdetail_pt\n5\tzz\tx\ty\n"}) {
    CHECK(!l10n::ParseAchievementTextTable(bad).errors.empty());
  }
}

void TestLauncherText() {
  std::printf("launcher Portuguese (Brazil) text\n");
  const auto& table = l10n::PortugueseBrazilUiText();
  CHECK(table.errors.empty());
  std::vector<uint32_t> cps;
  std::set<std::string> english;
  for (const l10n::UiTextRow& row : table.rows) {
    CHECK(DecodeUtf8(row.text, cps) && !row.text.empty());
    english.insert(row.english);
  }
  for (const char* removed : {"Aspect Ratio", "16:9. True Ultrawide is not available yet.", "Launcher language",
                              "Button prompts", "Sets the Xbox 360 system language when the game starts."}) {
    CHECK(!english.count(removed));
  }
  CHECK(english.count(iron_man_2::kLanguageHelp) && english.count("Portugu\xC3\xAAs (Brasil)"));
}

void TestSources() {
  std::printf("the launcher pages, the runtime link and the packaging\n");
  const std::string pages = Source("src/launcher_pages.cpp");
  CHECK(!Has(pages, "AspectRatioRow") && !Has(pages, "\"Aspect Ratio\"") && !Has(pages, "Launcher language") &&
        !Has(pages, "Button prompts"));
  CHECK(Has(pages, "ui.Combo(\"Language\", kLanguageHelp, kLanguageSetting, kLanguageDefault, LanguageOptions());"));
  CHECK(Has(pages, "\"Display mode\"") && Has(pages, "ui.Row(\"Presentation\"") && Has(pages, "WindowSizeCombo("));
  CHECK(Has(pages, "localization::LocalizedAchievement(source.info)"));
  const std::string launcher = Source("src/launcher.cpp");
  CHECK(!Has(launcher, "kUiLanguageSetting"));
  CHECK(Has(launcher, "localization::SetActiveLanguage(settings_.Get(kLanguageSetting, kLanguageDefault));"));
  const std::string host = Source("src/launcher_host.cpp");
  CHECK(Has(host, "ApplyPortugueseText(title);"));
  CHECK(Has(host, "localization::LinkPortugueseGameText(title.GetFileSystem(), cache)"));
  CHECK(Has(host, "localization::TranslateAchievementCatalog("));
  CHECK(Has(host, "Settings().language.Get() != kPortugueseBrazilKey"));
  const std::string game_text = Source("src/localization/game_text.cpp");
  CHECK(Has(game_text, "mount.flags = rex::filesystem::MountFlags::kNone;"));
  CHECK(Has(game_text, "(void)file_system.Unlink(kGamePackagePath);"));
  CHECK(!Has(game_text, "kWritable"));
  CHECK(std::string_view(l10n::kPortugueseMountPath).find("Harddisk0") == std::string_view::npos);
  const std::string overlay = Source("src/achievements_overlay.cpp");
  CHECK(Has(overlay, "localization::LocalizedAchievement(entry.info)"));
  const std::string cmake = Source("cmake/Launcher.cmake");
  CHECK(Has(cmake, "localization/pt-BR/sheets/strings.json") && Has(cmake, "localization/pt-BR/achievements.tsv") &&
        Has(cmake, "-DSYMBOL=kLocalizationFiles"));
  const std::string settings = Source("src/settings.cpp");
  CHECK(Has(settings, "MigrateSettingNames(MigrateLanguageSettings(text))"));
  CHECK(Has(settings, "localization::SetActiveLanguage(language.key);"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestLanguageList();
  TestLanguageMigration();
  TestTokens();
  TestEmbeddedGameText();
  TestStringTableRoundTrip();
  TestTranslatedPackage();
  TestPreparedCache();
  TestMenusAndTranslationTogether();
  TestAchievementText();
  TestLauncherText();
  TestSources();
  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
