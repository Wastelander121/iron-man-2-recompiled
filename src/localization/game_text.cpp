#include "localization/game_text.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>

#include <rex/filesystem/file_system.h>

#include "embedded_file.h"
#include "settings_file.h"
#include "updater/json.h"
#include "updater/sha256.h"
#include "updater/third_party/miniz/miniz.h"

namespace iron_man_2 {

extern const EmbeddedFile kLocalizationFiles[];

namespace localization {
namespace {

constexpr size_t kDirectoryCount = 0x20;
constexpr size_t kDirectoryStart = 0x24;
constexpr size_t kDirectoryEntrySize = 0x24;
constexpr uint32_t kDataKind = 0x00100000;
constexpr uint32_t kHeaderKind = 1;
constexpr size_t kResourceOffset = 0x10;
// The header entry holds the data entry, language ordinal and record count, then the record: GUID, name, offset,
// size, type and the size again.
constexpr size_t kHeaderSizeFields[] = {0x1C, 0x24};
// The table's own stream starts 0x789C; level 6 keeps that header.
constexpr int kCompressionLevel = 6;
constexpr size_t kMaxRawTable = 16u << 20;

uint32_t ReadU32(std::span<const uint8_t> data, size_t at) {
  return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | data[at + 3];
}

void WriteU32(std::vector<uint8_t>& data, size_t at, uint32_t value) {
  data[at] = uint8_t(value >> 24);
  data[at + 1] = uint8_t(value >> 16);
  data[at + 2] = uint8_t(value >> 8);
  data[at + 3] = uint8_t(value);
}

void AppendU32(std::vector<uint8_t>& data, uint32_t value) {
  data.push_back(uint8_t(value >> 24));
  data.push_back(uint8_t(value >> 16));
  data.push_back(uint8_t(value >> 8));
  data.push_back(uint8_t(value));
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool IsWord(char c) { return IsDigit(c) || IsLetter(c) || c == '_'; }

// One token starting at `at`, or 0: \^\w+\^ | %[-+ #0]*\d*(\.\d+)?[a-zA-Z] | &#\d+; | <[^<>]+>
size_t TokenLength(std::string_view s, size_t at) {
  const size_t n = s.size();
  size_t j = at + 1;
  switch (s[at]) {
    case '^':
      while (j < n && IsWord(s[j])) ++j;
      return j > at + 1 && j < n && s[j] == '^' ? j + 1 - at : 0;
    case '%':
      while (j < n && std::string_view("-+ #0").find(s[j]) != std::string_view::npos) ++j;
      while (j < n && IsDigit(s[j])) ++j;
      if (j + 1 < n && s[j] == '.' && IsDigit(s[j + 1])) {
        j += 2;
        while (j < n && IsDigit(s[j])) ++j;
      }
      return j < n && IsLetter(s[j]) ? j + 1 - at : 0;
    case '&':
      if (j >= n || s[j] != '#') return 0;
      ++j;
      if (j >= n || !IsDigit(s[j])) return 0;
      while (j < n && IsDigit(s[j])) ++j;
      return j < n && s[j] == ';' ? j + 1 - at : 0;
    case '<':
      while (j < n && s[j] != '<' && s[j] != '>') ++j;
      return j > at + 1 && j < n && s[j] == '>' ? j + 1 - at : 0;
    default:
      return 0;
  }
}

std::string_view View(const EmbeddedFile& file) { return {reinterpret_cast<const char*>(file.data), file.size}; }

bool ReadFileBytes(const std::filesystem::path& file, std::vector<uint8_t>& out) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !in.bad();
}

}  // namespace

GameTextSheet ParseGameTextSheet(std::string_view json) {
  GameTextSheet sheet;
  std::string error;
  const std::optional<trg::update::json::Value> root = trg::update::json::Parse(json, &error);
  if (!root || !root->IsObject()) {
    sheet.errors.push_back("not JSON: " + error);
    return sheet;
  }
  const auto* entries = root->Find("entries");
  if (!entries || !entries->IsArray()) {
    sheet.errors.push_back("no entries");
    return sheet;
  }
  size_t index = 0;
  for (const trg::update::json::Value& entry : entries->AsArray()) {
    ++index;
    const auto* hash = entry.Find("source_sha256");
    const auto* text = entry.Find("pt_br");
    if (!hash || !hash->IsString() || !trg::update::IsValidSha256(hash->AsString()) || !text || !text->IsString() ||
        text->AsString().empty()) {
      sheet.errors.push_back("entry " + std::to_string(index) + ": needs source_sha256 and pt_br");
      continue;
    }
    if (!sheet.by_source_sha256.emplace(trg::update::NormalizeSha256(hash->AsString()), text->AsString()).second) {
      sheet.errors.push_back("entry " + std::to_string(index) + ": duplicate source_sha256");
    }
  }
  return sheet;
}

const GameTextSheet& PortugueseBrazilGameText() {
  static const GameTextSheet sheet = [] {
    for (const EmbeddedFile* file = kLocalizationFiles; file->name; ++file) {
      if (std::string_view(file->name) == "strings.json") {
        return ParseGameTextSheet(View(*file));
      }
    }
    GameTextSheet missing;
    missing.errors.push_back("strings.json is not embedded");
    return missing;
  }();
  return sheet;
}

std::vector<std::string> TextTokens(std::string_view text) {
  std::vector<std::string> tokens;
  for (size_t i = 0; i < text.size();) {
    if (const size_t length = TokenLength(text, i)) {
      tokens.emplace_back(text.substr(i, length));
      i += length;
    } else {
      ++i;
    }
  }
  std::sort(tokens.begin(), tokens.end());
  return tokens;
}

bool FindEnglishStringTable(std::span<const uint8_t> package, StringTableSlot& slot, std::vector<uint8_t>& raw,
                            std::string& error) {
  if (package.size() < kDirectoryStart) {
    error = "too small";
    return false;
  }
  const uint32_t count = ReadU32(package, kDirectoryCount);
  if (count == 0 || count > 4096 || kDirectoryStart + size_t(count) * kDirectoryEntrySize > package.size()) {
    error = "bad directory";
    return false;
  }
  auto field = [&](size_t entry, size_t index) {
    return ReadU32(package, kDirectoryStart + entry * kDirectoryEntrySize + index * 4);
  };
  std::set<uint32_t> offsets{uint32_t(package.size())};
  for (size_t i = 0; i < count; ++i) {
    if (field(i, 0)) offsets.insert(field(i, 0));
  }
  size_t found = 0;
  for (size_t i = 0; i < count; ++i) {
    if (field(i, 2) != kDataKind || !field(i, 1) || field(i, 6) != kXLanguageEnglish) continue;
    ++found;
    slot.entry = i;
    slot.language = field(i, 6);
    slot.offset = field(i, 0);
  }
  if (found != 1) {
    error = std::to_string(found) + " English tables";
    return false;
  }
  const auto next = offsets.upper_bound(slot.offset);
  if (slot.offset >= package.size() || next == offsets.end() || *next > package.size()) {
    error = "English table outside the file";
    return false;
  }
  slot.capacity = *next - slot.offset;
  bool header = false;
  for (size_t i = 0; i < count; ++i) {
    if (field(i, 2) == kHeaderKind && field(i, 6) == slot.language) {
      slot.header_entry = i;
      slot.header_offset = field(i, 0);
      header = true;
      break;
    }
  }
  if (!header || slot.header_offset + kHeaderSizeFields[1] + 4 > package.size()) {
    error = "no English header";
    return false;
  }
  const uint32_t raw_size = field(slot.entry, 1);
  if (raw_size > kMaxRawTable) {
    error = "English table too large";
    return false;
  }
  raw.assign(raw_size, 0);
  mz_ulong raw_length = raw_size;
  if (mz_uncompress(raw.data(), &raw_length, package.data() + slot.offset, slot.capacity) != MZ_OK ||
      raw_length != raw_size) {
    error = "English table does not inflate";
    return false;
  }
  return true;
}

bool ParseStringTable(std::span<const uint8_t> raw, StringTable& table, std::string& error) {
  if (raw.size() < kResourceOffset + 0x10) {
    error = "table too small";
    return false;
  }
  table = {};
  table.prefix.assign(raw.begin(), raw.begin() + kResourceOffset);
  for (size_t i = 0; i < 3; ++i) table.head[i] = ReadU32(raw, kResourceOffset + i * 4);
  const uint32_t count = ReadU32(raw, kResourceOffset + 0xC);
  const size_t first = kResourceOffset + 0x10 + size_t(count) * 4;
  if (first > raw.size()) {
    error = "bad record count";
    return false;
  }
  table.records.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const size_t at = first + ReadU32(raw, kResourceOffset + 0x10 + i * 4);
    if (at + 20 > raw.size()) {
      error = "record outside the table";
      return false;
    }
    StringTableRecord record;
    for (size_t f = 0; f < 3; ++f) record.fields[f] = ReadU32(raw, at + f * 4);
    record.id = ReadU32(raw, at + 12);
    const uint32_t length = ReadU32(raw, at + 16);
    if (length == 0 || at + 20 + length > raw.size() || raw[at + 20 + length - 1] != 0) {
      error = "record text is not terminated";
      return false;
    }
    record.text.assign(reinterpret_cast<const char*>(raw.data() + at + 20), length - 1);
    table.records.push_back(std::move(record));
  }
  return true;
}

// Records are padded to four bytes between each other, not after the last.
std::vector<uint8_t> BuildStringTable(const StringTable& table) {
  std::vector<uint8_t> body;
  std::vector<uint32_t> offsets;
  for (const StringTableRecord& record : table.records) {
    if (!offsets.empty()) body.resize((body.size() + 3) & ~size_t(3), 0);
    offsets.push_back(uint32_t(body.size()));
    for (uint32_t f : record.fields) AppendU32(body, f);
    AppendU32(body, record.id);
    AppendU32(body, uint32_t(record.text.size() + 1));
    body.insert(body.end(), record.text.begin(), record.text.end());
    body.push_back(0);
  }
  std::vector<uint8_t> out(table.prefix);
  for (uint32_t h : table.head) AppendU32(out, h);
  AppendU32(out, uint32_t(table.records.size()));
  for (uint32_t offset : offsets) AppendU32(out, offset);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

StringTableOverlay TranslateStringTables(std::span<const uint8_t> package, const GameTextSheet& sheet) {
  StringTableOverlay result;
  StringTableSlot slot;
  std::vector<uint8_t> raw;
  StringTable table;
  if (!FindEnglishStringTable(package, slot, raw, result.error) || !ParseStringTable(raw, table, result.error)) {
    return result;
  }
  if (BuildStringTable(table) != raw) {
    result.error = "the English table does not rebuild byte for byte";
    return result;
  }
  for (StringTableRecord& record : table.records) {
    if (record.text.empty()) continue;
    const auto found = sheet.by_source_sha256.find(trg::update::Sha256Hex(record.text));
    if (found == sheet.by_source_sha256.end()) {
      ++result.untranslated;
    } else if (TextTokens(found->second) != TextTokens(record.text)) {
      ++result.tags_differ;
    } else {
      record.text = found->second;
      ++result.served;
    }
  }
  const std::vector<uint8_t> translated = BuildStringTable(table);
  mz_ulong packed_size = mz_compressBound(mz_ulong(translated.size()));
  std::vector<uint8_t> packed(packed_size);
  if (mz_compress2(packed.data(), &packed_size, translated.data(), mz_ulong(translated.size()), kCompressionLevel) !=
      MZ_OK) {
    result.error = "the translated table does not compress";
    return result;
  }
  result.compressed = packed_size;
  result.capacity = slot.capacity;
  if (packed_size > slot.capacity) {
    result.error = "the translated table takes " + std::to_string(packed_size) + " bytes, the slot holds " +
                   std::to_string(slot.capacity);
    return result;
  }
  result.package.assign(package.begin(), package.end());
  WriteU32(result.package, kDirectoryStart + slot.entry * kDirectoryEntrySize + 4, uint32_t(translated.size()));
  std::fill(result.package.begin() + slot.offset, result.package.begin() + slot.offset + slot.capacity, uint8_t(0));
  std::copy(packed.begin(), packed.begin() + packed_size, result.package.begin() + slot.offset);
  for (size_t field : kHeaderSizeFields) {
    WriteU32(result.package, slot.header_offset + field, uint32_t(translated.size() - kResourceOffset));
  }
  return result;
}

PreparedGameText PrepareGameTextOverlay(std::span<const uint8_t> package, const GameTextSheet& sheet,
                                        const std::filesystem::path& cache_dir) {
  PreparedGameText prepared;
  prepared.overlay = TranslateStringTables(package, sheet);
  if (!prepared.overlay.error.empty()) return prepared;
  if (cache_dir.empty() || !cache_dir.is_absolute()) {
    prepared.overlay.error = "no absolute cache folder";
    return prepared;
  }
  std::error_code ec;
  std::filesystem::create_directories(cache_dir, ec);
  if (ec) {
    prepared.overlay.error = "cannot create the cache folder: " + ec.message();
    return prepared;
  }
  const std::filesystem::path file = cache_dir / kStringTablesPackage;
  std::vector<uint8_t> existing;
  if (!ReadFileBytes(file, existing) || existing != prepared.overlay.package) {
    const std::string_view bytes(reinterpret_cast<const char*>(prepared.overlay.package.data()),
                                 prepared.overlay.package.size());
    std::string error;
    if (!WriteFileAtomic(file, bytes, &error)) {
      prepared.overlay.error = "cannot write the translated package: " + error;
      return prepared;
    }
  }
  prepared.file = file;
  return prepared;
}

namespace {

constexpr uint64_t kMaxPackageSize = 64ull << 20;

std::optional<std::vector<uint8_t>> ReadGuestFile(rex::filesystem::IFileSystem& file_system, std::string_view path,
                                                  std::string& error) {
  auto opened = file_system.Open(path, rex::filesystem::OpenOptions{});
  if (!opened) {
    error = std::string(path) + ": " + opened.error().GetDescription();
    return std::nullopt;
  }
  const uint64_t size = opened->file->GetInfo().size;
  if (size == 0 || size > kMaxPackageSize) {
    error = std::string(path) + " has an unexpected size";
    return std::nullopt;
  }
  std::vector<uint8_t> bytes(size);
  for (uint64_t done = 0; done < size;) {
    auto read = opened->file->Read(std::span<rex::u8>(bytes.data() + done, size - done), done);
    if (!read || *read == 0) {
      error = std::string(path) + " could not be read";
      return std::nullopt;
    }
    done += *read;
  }
  return bytes;
}

}  // namespace

GameTextLink LinkPortugueseGameText(rex::filesystem::IFileSystem& file_system, const std::filesystem::path& cache_dir) {
  GameTextLink link;
  const GameTextSheet& sheet = PortugueseBrazilGameText();
  if (!sheet.errors.empty()) {
    link.summary = "the embedded translation is invalid: " + sheet.errors.front();
    return link;
  }
  std::string error;
  const auto original = ReadGuestFile(file_system, kGamePackagePath, error);
  if (!original) {
    link.summary = error;
    return link;
  }
  const PreparedGameText prepared = PrepareGameTextOverlay(*original, sheet, cache_dir);
  if (!prepared.overlay.error.empty()) {
    link.summary = prepared.overlay.error;
    return link;
  }
  rex::filesystem::MountEntry mount;
  mount.path = kPortugueseMountPath;
  mount.type = rex::filesystem::ProviderType::kHostDirectory;
  mount.source = cache_dir;
  mount.flags = rex::filesystem::MountFlags::kNone;
  if (auto mounted = file_system.Mount(mount); !mounted) {
    link.summary = "could not mount the translation: " + mounted.error().GetDescription();
    return link;
  }
  const std::string target = std::string(kPortugueseMountPath) + "\\" + kStringTablesPackage;
  if (auto linked = file_system.Link(kGamePackagePath, target); !linked) {
    (void)file_system.Unmount(kPortugueseMountPath);
    link.summary = "could not link the translation: " + linked.error().GetDescription();
    return link;
  }
  const auto served = ReadGuestFile(file_system, "game:\\DVD_StringTables.pkg", error);
  if (!served || *served != prepared.overlay.package) {
    (void)file_system.Unlink(kGamePackagePath);
    (void)file_system.Unmount(kPortugueseMountPath);
    link.summary = served ? "the game's path does not return the translated package" : error;
    return link;
  }
  link.active = true;
  link.summary = std::to_string(prepared.overlay.served) + " records translated, " +
                 std::to_string(prepared.overlay.untranslated) + " without a translation, " +
                 std::to_string(prepared.overlay.tags_differ) + " kept in English for different tags; table " +
                 std::to_string(prepared.overlay.compressed) + " of " + std::to_string(prepared.overlay.capacity) +
                 " bytes";
  return link;
}

}  // namespace localization
}  // namespace iron_man_2
