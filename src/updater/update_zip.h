#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace trg::update {

struct ZipLimits {
  std::uint64_t max_total_bytes = 1ull << 30;
  std::uint64_t max_entry_bytes = 768ull << 20;
  size_t max_entries = 4096;
  std::uint64_t max_archive_bytes = 512ull << 20;
  size_t max_depth = 16;
  // Uncompressed size over compressed size, for entries past 1 MiB.
  std::uint64_t max_ratio = 1000;
};

// The first bytes of a ZIP archive and of a 64-bit little-endian x86-64 ELF program.
bool HasZipSignature(const std::filesystem::path& path);
bool HasElfX86_64Signature(const std::filesystem::path& path);

bool IsSymlinkZipEntry(std::uint32_t external_attributes);
// Unix devices, FIFOs and sockets, or a DOS reparse-point attribute.
bool IsSpecialZipEntry(std::uint32_t external_attributes);

// Streams each entry from `archive` into `destination`, CRC and size checked. `cancelled` is polled between
// chunks; the caller removes the destination on failure.
bool ExtractZip(const std::filesystem::path& archive, const std::filesystem::path& destination,
                const ZipLimits& limits, std::string& error, const std::function<bool()>& cancelled = {});

bool ValidateStaging(const std::filesystem::path& staging, const std::vector<std::string>& required_files,
                     std::string& error);

bool ResolveStagingRoot(const std::filesystem::path& staging, const std::vector<std::string>& required_files,
                        std::filesystem::path& root, std::string& error);

std::vector<std::string> ListStagingFiles(const std::filesystem::path& staging, std::string& error);

}  // namespace trg::update
