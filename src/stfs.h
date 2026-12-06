#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace iron_man_2::stfs {

inline constexpr uint32_t kContentTitleUpdate = 0x000B0000;
inline constexpr uint32_t kContentMarketplace = 0x00000002;

enum class Status {
  kOk,
  kOpenFailed,
  kNotPackage,
  kTruncated,    // the header or a listed file reaches past the end of the file
  kUnsupported,  // a layout this reader does not handle (read/write volumes, fragmented files)
  kCorrupt,
  kUnsafePath,
};

struct Result {
  Status status = Status::kOk;
  std::string detail;
  bool ok() const { return status == Status::kOk; }
};

struct Entry {
  std::string path;  // forward-slash separated, as stored
  uint32_t start_block = 0;
  uint32_t size = 0;
  bool directory = false;
};

// The package fields that identify its content. Console and profile IDs are never read.
struct Metadata {
  std::string magic;  // "CON ", "LIVE" or "PIRS"
  uint32_t content_type = 0;
  uint32_t metadata_version = 0;
  uint64_t content_size = 0;
  uint32_t media_id = 0;
  uint32_t version = 0;
  uint32_t base_version = 0;
  uint32_t title_id = 0;
  uint8_t platform = 0;
  uint8_t executable_type = 0;
  uint8_t disc_number = 0;
  uint8_t disc_count = 0;
  uint32_t savegame_id = 0;
  std::array<uint8_t, 20> content_id{};
  std::string display_name;  // English, UTF-8; empty when absent
};

// A read-only STFS package (CON, LIVE or PIRS) whose files are stored in consecutive blocks. Nothing is extracted.
class Package {
 public:
  Result Open(const std::filesystem::path& path);
  // Reads the file table, rejecting unsafe names and names that differ only in case.
  Result LoadFiles();

  const Metadata& metadata() const { return metadata_; }
  const std::vector<Entry>& entries() const { return entries_; }
  uint64_t file_size() const { return file_size_; }
  // Case-insensitive; null when absent or a directory.
  const Entry* Find(std::string_view path) const;
  // False when the range leaves the file or the package.
  bool ReadFile(const Entry& entry, uint64_t offset, void* out, size_t length);

 private:
  bool ReadAt(uint64_t offset, void* out, size_t length);
  uint64_t BlockOffset(uint64_t block) const;

  std::ifstream in_;
  uint64_t file_size_ = 0;
  uint8_t header_[0x400] = {};
  Metadata metadata_;
  uint64_t base_ = 0;
  std::vector<Entry> entries_;
};

std::string ContentTypeName(uint32_t type);
std::string HexBytes(const uint8_t* bytes, size_t size);

}  // namespace iron_man_2::stfs
