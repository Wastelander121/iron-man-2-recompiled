#include "stfs.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>

#include "xdvdfs.h"

namespace iron_man_2::stfs {
namespace {

constexpr uint64_t kBlockSize = 0x1000;
constexpr uint64_t kBlocksPerHashTable = 0xAA;
constexpr uint64_t kBlocksPerLevel[3] = {0xAA, 0x70E4, 0x4AF768};
constexpr uint64_t kLastBlock = 0xFFFFFF;
constexpr size_t kHeaderBytes = 0x400;
constexpr size_t kEntryBytes = 0x40;
constexpr size_t kMaxNameBytes = 0x28;
constexpr size_t kMaxEntries = 0x40000;
constexpr size_t kMaxDepth = 32;
constexpr uint16_t kRootParent = 0xFFFF;
constexpr uint8_t kFlagConsecutive = 0x40;
constexpr uint8_t kFlagDirectory = 0x80;
constexpr uint64_t kContentIdOffset = 0x32C;
constexpr uint64_t kDisplayNameOffset = 0x411;
constexpr size_t kDisplayNameBytes = 0x80;

uint32_t Be32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint64_t Be64(const uint8_t* p) {
  return uint64_t(Be32(p)) << 32 | Be32(p + 4);
}

uint32_t Be16(const uint8_t* p) {
  return uint32_t(p[0]) << 8 | p[1];
}

uint32_t Le24(const uint8_t* p) {
  return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16;
}

uint32_t Le16(const uint8_t* p) {
  return p[0] | uint32_t(p[1]) << 8;
}

bool HasPackageMagic(const uint8_t* header) {
  return std::memcmp(header, "LIVE", 4) == 0 || std::memcmp(header, "PIRS", 4) == 0 ||
         std::memcmp(header, "CON ", 4) == 0;
}

std::string Printable(const std::string& name) {
  std::string out = name.substr(0, 64);
  for (char& c : out) {
    if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7F) {
      c = '?';
    }
  }
  return out;
}

std::string Lower(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = char(c - 'A' + 'a');
    }
  }
  return text;
}

// UTF-16BE to UTF-8, up to the first NUL.
std::string DisplayName(const uint8_t* raw, size_t size) {
  std::string out;
  for (size_t i = 0; i + 1 < size; i += 2) {
    const uint32_t c = uint32_t(raw[i]) << 8 | raw[i + 1];
    if (c == 0) {
      break;
    }
    if (c < 0x80) {
      out.push_back(c < 0x20 ? '?' : char(c));
    } else if (c < 0x800) {
      out.push_back(char(0xC0 | c >> 6));
      out.push_back(char(0x80 | (c & 0x3F)));
    } else if (c >= 0xD800 && c < 0xE000) {
      out.push_back('?');
    } else {
      out.push_back(char(0xE0 | c >> 12));
      out.push_back(char(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(char(0x80 | (c & 0x3F)));
    }
  }
  return out;
}

}  // namespace

std::string HexBytes(const uint8_t* bytes, size_t size) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string out;
  for (size_t i = 0; i < size; ++i) {
    out.push_back(kDigits[bytes[i] >> 4]);
    out.push_back(kDigits[bytes[i] & 0xF]);
  }
  return out;
}

std::string ContentTypeName(uint32_t type) {
  switch (type) {
    case 0x00000001: return "saved game";
    case 0x00000002: return "marketplace content (DLC)";
    case 0x00000003: return "publisher";
    case 0x00001000: return "Xbox 360 title";
    case 0x00004000: return "installed game";
    case 0x00005000: return "original Xbox title";
    case 0x00007000: return "games on demand";
    case 0x00009000: return "avatar item";
    case 0x00010000: return "profile";
    case 0x00020000: return "gamer picture";
    case 0x00030000: return "theme";
    case 0x00080000: return "game demo";
    case 0x00090000: return "video";
    case 0x000A0000: return "game title";
    case kContentTitleUpdate: return "title update";
    case 0x000C0000: return "game trailer";
    case 0x000D0000: return "arcade title";
    default: return "unknown";
  }
}

bool Package::ReadAt(uint64_t offset, void* out, size_t length) {
  if (offset > file_size_ || length > file_size_ - offset) {
    return false;
  }
  in_.clear();
  in_.seekg(std::streamoff(offset));
  in_.read(static_cast<char*>(out), std::streamsize(length));
  return in_.gcount() == std::streamsize(length);
}

// Data blocks are interleaved with hash tables: one before every 0xAA blocks, and one more per higher level.
uint64_t Package::BlockOffset(uint64_t block) const {
  uint64_t index = block;
  for (const uint64_t level : kBlocksPerLevel) {
    index += (block + level) / level;
    if (block < level) {
      break;
    }
  }
  return base_ + index * kBlockSize;
}

Result Package::Open(const std::filesystem::path& path) {
  in_.close();
  in_.clear();
  entries_.clear();
  metadata_ = {};
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return {Status::kOpenFailed, "not a file"};
  }
  in_.open(path, std::ios::binary);
  if (!in_) {
    return {Status::kOpenFailed, "cannot open the file"};
  }
  in_.seekg(0, std::ios::end);
  const std::streamoff end = in_.tellg();
  if (end < 0) {
    return {Status::kOpenFailed, "cannot read the file size"};
  }
  file_size_ = uint64_t(end);
  if (file_size_ < 4 || !ReadAt(0, header_, 4) || !HasPackageMagic(header_)) {
    return {Status::kNotPackage, "missing STFS header"};
  }
  if (file_size_ < kDisplayNameOffset + kDisplayNameBytes || !ReadAt(0, header_, kHeaderBytes)) {
    return {Status::kTruncated, "the package header is cut short"};
  }
  Metadata& m = metadata_;
  m.magic.assign(reinterpret_cast<const char*>(header_), 4);
  m.content_type = Be32(header_ + 0x344);
  m.metadata_version = Be32(header_ + 0x348);
  m.content_size = Be64(header_ + 0x34C);
  m.media_id = Be32(header_ + 0x354);
  m.version = Be32(header_ + 0x358);
  m.base_version = Be32(header_ + 0x35C);
  m.title_id = Be32(header_ + 0x360);
  m.platform = header_[0x364];
  m.executable_type = header_[0x365];
  m.disc_number = header_[0x366];
  m.disc_count = header_[0x367];
  m.savegame_id = Be32(header_ + 0x368);
  std::memcpy(m.content_id.data(), header_ + kContentIdOffset, m.content_id.size());
  uint8_t name[kDisplayNameBytes];
  if (ReadAt(kDisplayNameOffset, name, sizeof(name))) {
    m.display_name = DisplayName(name, sizeof(name));
  }
  return {};
}

Result Package::LoadFiles() {
  entries_.clear();
  base_ = (uint64_t(Be32(header_ + 0x340)) + 0xFFF) & ~uint64_t(0xFFF);
  if (base_ < 0x1000 || base_ > 0x100000) {
    return {Status::kCorrupt, "invalid header size"};
  }
  if (header_[0x379] != 0x24) {
    return {Status::kUnsupported, "unknown volume descriptor"};
  }
  if (!(header_[0x37B] & 1)) {
    return {Status::kUnsupported, "read/write package layout"};
  }
  const size_t table_blocks = Le16(header_ + 0x37C);
  const uint64_t first_block = Le24(header_ + 0x37E);
  const size_t entries_per_block = kBlockSize / kEntryBytes;
  if (table_blocks == 0 || table_blocks * entries_per_block > kMaxEntries) {
    return {Status::kCorrupt, "invalid file table size"};
  }

  std::vector<uint8_t> table(table_blocks * kBlockSize);
  for (size_t i = 0; i < table_blocks; ++i) {
    if (!ReadAt(BlockOffset(first_block + i), &table[i * kBlockSize], kBlockSize)) {
      return {Status::kTruncated, "the file table is outside the package"};
    }
  }

  struct Raw {
    std::string name;
    uint8_t flags = 0;
    uint32_t start_block = 0;
    uint32_t size = 0;
    uint16_t parent = kRootParent;
    bool used = false;
  };
  const size_t count = table_blocks * entries_per_block;
  std::vector<Raw> raw(count);
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* p = &table[i * kEntryBytes];
    const size_t name_length = p[0x28] & 0x3F;
    if (name_length == 0) {
      continue;
    }
    if (name_length > kMaxNameBytes) {
      return {Status::kCorrupt, "invalid entry name length"};
    }
    raw[i] = {std::string(reinterpret_cast<const char*>(p), name_length), p[0x28], Le24(p + 0x2F), Be32(p + 0x34),
              uint16_t(Be16(p + 0x32)), true};
  }

  std::unordered_set<std::string> seen;
  for (size_t i = 0; i < count; ++i) {
    if (!raw[i].used) {
      continue;
    }
    std::vector<const std::string*> parts;
    for (size_t index = i, depth = 0;; ++depth) {
      if (depth > kMaxDepth) {
        return {Status::kCorrupt, "directories are nested too deeply"};
      }
      const Raw& entry = raw[index];
      if (!xdvdfs::IsSafeName(entry.name)) {
        return {Status::kUnsafePath, "unsafe entry name: " + Printable(entry.name)};
      }
      parts.push_back(&entry.name);
      if (entry.parent == kRootParent) {
        break;
      }
      if (entry.parent >= count || !raw[entry.parent].used || !(raw[entry.parent].flags & kFlagDirectory)) {
        return {Status::kCorrupt, "entry has no parent directory: " + Printable(entry.name)};
      }
      index = entry.parent;
    }

    Entry entry;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
      entry.path += entry.path.empty() ? **it : "/" + **it;
    }
    if (!seen.insert(Lower(entry.path)).second) {
      return {Status::kUnsafePath, "two entries differ only in letter case: " + Printable(entry.path)};
    }
    entry.directory = (raw[i].flags & kFlagDirectory) != 0;
    if (!entry.directory) {
      entry.start_block = raw[i].start_block;
      entry.size = raw[i].size;
      if (entry.size > 0) {
        const uint64_t blocks = (uint64_t(entry.size) + kBlockSize - 1) / kBlockSize;
        const uint64_t last = uint64_t(entry.start_block) + blocks - 1;
        if (blocks > 1 && !(raw[i].flags & kFlagConsecutive)) {
          return {Status::kUnsupported, "fragmented file: " + Printable(entry.path)};
        }
        if (last >= kLastBlock || BlockOffset(last) + (entry.size - (blocks - 1) * kBlockSize) > file_size_) {
          return {Status::kTruncated, "the package is cut short: " + Printable(entry.path)};
        }
      }
    }
    entries_.push_back(std::move(entry));
  }
  return {};
}

const Entry* Package::Find(std::string_view path) const {
  const std::string key = Lower(std::string(path));
  for (const Entry& entry : entries_) {
    if (!entry.directory && Lower(entry.path) == key) {
      return &entry;
    }
  }
  return nullptr;
}

bool Package::ReadFile(const Entry& entry, uint64_t offset, void* out, size_t length) {
  if (entry.directory || offset > entry.size || length > entry.size - offset) {
    return false;
  }
  auto* bytes = static_cast<uint8_t*>(out);
  while (length > 0) {
    const uint64_t block = entry.start_block + offset / kBlockSize;
    const uint64_t within = offset % kBlockSize;
    const uint64_t run_blocks = kBlocksPerHashTable - block % kBlocksPerHashTable;
    const size_t want = size_t(std::min<uint64_t>(length, run_blocks * kBlockSize - within));
    const uint64_t at = BlockOffset(block) + within;
    // Blocks between two hash tables are contiguous in the file.
    const uint64_t last = (within + want - 1) / kBlockSize;
    if (BlockOffset(block + last) != BlockOffset(block) + last * kBlockSize || !ReadAt(at, bytes, want)) {
      return false;
    }
    bytes += want;
    offset += want;
    length -= want;
  }
  return true;
}

}  // namespace iron_man_2::stfs
