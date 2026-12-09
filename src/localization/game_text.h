// The port's Portuguese (Brazil) game text (localization/pt-BR/sheets/strings.json). The game keeps reading English:
// its DVD_StringTables.pkg is served with the English table's text replaced, and a record whose text no longer
// matches the sheet's English hash, or whose button and format tags differ, stays English.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rex::filesystem {
class IFileSystem;
}

namespace iron_man_2::localization {

inline constexpr char kStringTablesPackage[] = "DVD_StringTables.pkg";
inline constexpr uint32_t kXLanguageEnglish = 1;

struct GameTextSheet {
  std::unordered_map<std::string, std::string> by_source_sha256;
  std::vector<std::string> errors;
};

GameTextSheet ParseGameTextSheet(std::string_view json);
const GameTextSheet& PortugueseBrazilGameText();

// Button tags (^button_A^), format conversions (%d), character references and markup, sorted.
std::vector<std::string> TextTokens(std::string_view text);

struct StringTableRecord {
  uint32_t fields[3] = {};
  uint32_t id = 0;
  std::string text;
};

struct StringTable {
  std::vector<uint8_t> prefix;
  uint32_t head[3] = {};
  std::vector<StringTableRecord> records;
};

struct StringTableSlot {
  size_t entry = 0;
  size_t header_entry = 0;
  uint32_t language = 0;
  uint32_t offset = 0;
  uint32_t capacity = 0;
  uint32_t header_offset = 0;
};

// The English table of the package: its directory slot and decompressed resource. False with `error` set otherwise.
bool FindEnglishStringTable(std::span<const uint8_t> package, StringTableSlot& slot, std::vector<uint8_t>& raw,
                            std::string& error);
bool ParseStringTable(std::span<const uint8_t> raw, StringTable& table, std::string& error);
std::vector<uint8_t> BuildStringTable(const StringTable& table);

struct StringTableOverlay {
  std::vector<uint8_t> package;
  size_t served = 0;
  size_t untranslated = 0;
  size_t tags_differ = 0;
  size_t compressed = 0;
  size_t capacity = 0;
  std::string error;
};

// The package with the English table translated in its own slot; every other byte is the original's.
StringTableOverlay TranslateStringTables(std::span<const uint8_t> package, const GameTextSheet& sheet);

struct PreparedGameText {
  std::filesystem::path file;
  StringTableOverlay overlay;
};

// Writes the translated package to cache_dir (atomically, and only when its bytes change).
PreparedGameText PrepareGameTextOverlay(std::span<const uint8_t> package, const GameTextSheet& sheet,
                                        const std::filesystem::path& cache_dir);

inline constexpr char kGamePackagePath[] = "\\Device\\Harddisk0\\Partition1\\DVD_StringTables.pkg";
inline constexpr char kPortugueseMountPath[] = "\\Device\\IronMan2PtBr";

struct GameTextLink {
  bool active = false;
  std::string summary;
};

// Reads the game's package through the guest file system (a folder or a disc image), prepares the translation in
// cache_dir and links the game's path to it (Crackdown's LinkPortugueseFolders), then reads it back the way the game
// does. Nothing stays mounted or linked unless that read returns the translated bytes; the game files are only read.
GameTextLink LinkPortugueseGameText(rex::filesystem::IFileSystem& file_system, const std::filesystem::path& cache_dir);

}  // namespace iron_man_2::localization
