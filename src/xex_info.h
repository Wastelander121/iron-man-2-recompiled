// Read-only XEX2 inspection for the build diagnostics: the headers, and the image when the launcher can decode it
// without ReXGlue's loader. Every offset, count and size is checked against the file and the limits below.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace iron_man_2::xex {

// `offset` is a position in the XEX file. False when the range is not in it or the read fails.
using Reader = std::function<bool(uint64_t offset, void* out, size_t length)>;
// True asks to stop at the next safe point.
using Cancelled = std::function<bool()>;
// ReXGlue's lzx_decompress (rex/system/lzx.h), 0 on success. Only the launcher links the runtime that provides it.
using LzxDecompress = int (*)(const void* data, size_t size, void* out, size_t out_size, uint32_t window_size,
                              void* window, size_t window_size_bytes);

inline constexpr uint32_t kMaxHeaderBytes = 1u << 20;
inline constexpr uint32_t kMaxOptionalHeaders = 256;
inline constexpr uint64_t kMaxImageBytes = 64ull << 20;
inline constexpr size_t kMaxImportLibraries = 32;
inline constexpr size_t kMaxImportRecords = 8192;
inline constexpr size_t kMaxListedItems = 64;
inline constexpr size_t kMaxPeSections = 96;
inline constexpr size_t kMaxFunctionEntries = 1u << 20;

inline constexpr uint32_t kHeaderFileFormat = 0x000003FF;
inline constexpr uint32_t kHeaderDeltaPatch = 0x000005FF;
inline constexpr uint32_t kHeaderExecutionInfo = 0x00040006;
inline constexpr uint32_t kModulePatchFull = 0x20;
inline constexpr uint32_t kModulePatchDelta = 0x40;

struct ExecutionInfo {
  uint32_t media_id = 0;
  uint32_t version = 0;
  uint32_t base_version = 0;
  uint32_t title_id = 0;
  uint8_t platform = 0;
  uint8_t executable_type = 0;
  uint8_t disc_number = 0;
  uint8_t disc_count = 0;
  uint32_t savegame_id = 0;
};

struct ImportLibrary {
  std::string name;
  uint32_t id = 0;
  uint32_t version = 0;
  uint32_t min_version = 0;
  std::vector<uint32_t> records;  // guest addresses of the import records
};

// Consecutive page descriptors of one kind: 1 code, 2 data, 3 read-only data.
struct PageRun {
  uint32_t type = 0;
  uint32_t first_page = 0;
  uint32_t pages = 0;
};

struct StaticLibrary {
  std::string name;
  uint16_t major = 0, minor = 0, build = 0;
  uint8_t qfe = 0, approval = 0;
};

struct Resource {
  std::string name;
  uint32_t address = 0;
  uint32_t size = 0;
};

struct DeltaPatch {
  uint32_t size = 0;
  uint32_t target_version = 0;
  uint32_t source_version = 0;
  std::array<uint8_t, 20> source_digest{};
  uint32_t size_of_target_headers = 0;
  uint32_t headers_source_offset = 0, headers_source_size = 0, headers_target_offset = 0;
  uint32_t image_source_offset = 0, image_source_size = 0, image_target_offset = 0;
};

struct Tls {
  uint32_t slot_count = 0, raw_data_address = 0, data_size = 0, raw_data_size = 0;
};

struct Header {
  bool valid = false;  // the fixed header and the optional header table parsed
  std::string error;   // why not
  std::vector<std::string> problems;  // optional headers that were present but malformed, skipped
  uint64_t file_size = 0;
  uint32_t magic = 0, module_flags = 0, header_size = 0, security_offset = 0, header_count = 0;
  std::vector<std::pair<uint32_t, uint32_t>> optional;  // key, value or offset
  std::optional<ExecutionInfo> execution;
  std::optional<uint32_t> entry_point, image_base, original_base, stack_size, heap_size, system_flags,
      title_workspace, filesystem_cache;
  bool has_file_format = false;
  uint16_t encryption = 0, compression = 0;
  uint32_t window_size = 0;
  uint32_t first_block_size = 0;
  std::array<uint8_t, 20> first_block_sha1{};
  std::vector<std::pair<uint32_t, uint32_t>> basic_blocks;  // data size, zero size
  bool has_security = false;
  uint32_t security_header_size = 0, image_size = 0, image_flags = 0, load_address = 0, export_table = 0, region = 0,
           allowed_media = 0, page_descriptor_count = 0;
  std::vector<PageRun> pages;
  std::vector<ImportLibrary> imports;
  std::optional<Tls> tls;
  std::string original_pe_name;
  std::vector<StaticLibrary> static_libraries;
  std::vector<Resource> resources;
  std::optional<DeltaPatch> delta;
  std::vector<uint32_t> alternate_title_ids;

  bool IsPatch() const { return delta.has_value() || (module_flags & (kModulePatchFull | kModulePatchDelta)) != 0; }
  uint32_t PageSize() const { return (image_flags & 0x10000000) ? 0x1000 : 0x10000; }
};

Header ParseHeader(uint64_t file_size, const Reader& read);

// "a.b.c.d": 4, 4, 16 and 8 bits.
std::string VersionText(uint32_t value);
const char* HeaderKeyName(uint32_t key);
const char* CompressionName(uint16_t compression);
const char* EncryptionName(uint16_t encryption);

struct Image {
  bool ok = false;
  std::string error;
  uint32_t base = 0;
  std::vector<uint8_t> bytes;  // bytes[0] is guest address `base`
  const char* key = "";        // "retail", "development" or "none"; the key itself is never kept
};

// Encryption none or normal with compression none, basic or LZX (when `lzx` is given), as XexModule reads them;
// anything else is reported and left undecoded. Executes nothing.
Image DecodeImage(const Header& header, const Reader& read, const Cancelled& cancelled = {}, LzxDecompress lzx = nullptr);

struct Section {
  std::string name;
  uint32_t virtual_address = 0, virtual_size = 0, raw_offset = 0, raw_size = 0, characteristics = 0;
  bool Executable() const { return (characteristics & 0x20000000u) != 0 || (characteristics & 0x20u) != 0; }
};

// A .pdata entry: `length` is in bytes, from the entry alone (exception data can extend a function).
struct FunctionEntry {
  uint32_t begin = 0;
  uint32_t length = 0;
};

struct Pe {
  bool valid = false;
  std::string error;
  uint16_t machine = 0, characteristics = 0, subsystem = 0;
  uint32_t timestamp = 0, image_base = 0, entry_rva = 0, size_of_image = 0, section_alignment = 0, file_alignment = 0,
           size_of_headers = 0;
  uint32_t export_rva = 0, export_size = 0, import_rva = 0, import_size = 0, exception_rva = 0, exception_size = 0,
           tls_rva = 0, tls_size = 0;
  std::vector<Section> sections;
  std::vector<FunctionEntry> functions;  // sorted by begin
  std::string functions_error;

  const FunctionEntry* FunctionAt(uint32_t address) const;
};

Pe ParsePe(const Image& image);

struct ImportRecord {
  uint32_t address = 0;
  uint8_t type = 0;  // 0 variable, 1 thunk
  uint8_t library = 0;
  uint16_t ordinal = 0;
};

// The records the image holds at each library's record addresses; `unreadable` counts those outside the image.
std::vector<ImportRecord> ReadImportRecords(const Header& header, const Image& image, size_t& unreadable);

struct TitleStrings {
  bool found = false;
  std::string error;
  std::string title;                 // string 0x8000 in the default language
  uint32_t default_language = 0;
  std::vector<uint32_t> languages;   // the string tables present, as XLanguage values
};

// The XDBF resource named after the title ID, read with ReXGlue's XdbfWrapper rules.
TitleStrings ReadTitleStrings(const Header& header, const Image& image);
const char* LanguageName(uint32_t language);

}  // namespace iron_man_2::xex
