#include "xex_info.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "TinySHA1.hpp"

extern "C" {
#include "rijndael-alg-fst.h"
}

namespace iron_man_2::xex {
namespace {

constexpr uint32_t kMagicXex2 = 0x58455832;
constexpr size_t kFixedHeader = 24;
constexpr size_t kSecurityPages = 0x184;
constexpr size_t kPageDescriptorBytes = 24;
constexpr size_t kImportLibraryHeader = 0x28;
constexpr uint32_t kDecodeChunk = 1u << 20;

// XexModule's keys (src/system/xex_module.cpp). They only open the session key and are never logged.
constexpr uint8_t kRetailKey[16] = {0x20, 0xB1, 0x85, 0xA5, 0x9D, 0x28, 0xFD, 0xC3,
                                    0x40, 0x58, 0x3F, 0xBB, 0x08, 0x96, 0xBF, 0x91};
constexpr uint8_t kDevelopmentKey[16] = {};

uint16_t Be16(const uint8_t* p) {
  return uint16_t(p[0] << 8 | p[1]);
}

uint32_t Be32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint16_t Le16(const uint8_t* p) {
  return uint16_t(p[0] | p[1] << 8);
}

uint32_t Le32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

std::string Hex32(uint32_t value) {
  char text[16];
  std::snprintf(text, sizeof(text), "%08X", value);
  return text;
}

std::string Printable(const uint8_t* text, size_t size) {
  std::string out;
  for (size_t i = 0; i < size && text[i]; ++i) {
    out.push_back(text[i] >= 0x20 && text[i] < 0x7F ? char(text[i]) : '?');
  }
  return out;
}

class HeaderBytes {
 public:
  explicit HeaderBytes(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  size_t size() const { return bytes_.size(); }
  bool Has(size_t offset, size_t length) const { return offset <= bytes_.size() && length <= bytes_.size() - offset; }
  const uint8_t* At(size_t offset) const { return bytes_.data() + offset; }
  uint32_t U32(size_t offset) const { return Be32(At(offset)); }

 private:
  std::vector<uint8_t> bytes_;
};

// Where an optional header's data lies: inline values have none, 0xFF blobs carry their size, others are dwords.
bool BlobOf(const HeaderBytes& h, uint32_t key, uint32_t offset, size_t& size) {
  const uint32_t low = key & 0xFF;
  if (low == 0 || low == 1) {
    return false;
  }
  if (low == 0xFF) {
    if (!h.Has(offset, 4)) {
      return false;
    }
    size = h.U32(offset);
  } else {
    size = size_t(low) * 4;
  }
  return size >= 4 && h.Has(offset, size);
}

void ParseImports(const HeaderBytes& h, size_t at, size_t size, Header& out) {
  if (size < 12) {
    out.problems.push_back("import libraries: header cut short");
    return;
  }
  const uint32_t table_size = h.U32(at + 4);
  const uint32_t name_count = h.U32(at + 8);
  if (table_size > size - 12 || name_count > kMaxImportLibraries) {
    out.problems.push_back("import libraries: invalid string table");
    return;
  }
  std::vector<std::string> names;
  for (size_t p = at + 12, end = at + 12 + table_size; p < end && names.size() < name_count;) {
    const uint8_t* text = h.At(p);
    const size_t length = strnlen(reinterpret_cast<const char*>(text), end - p);
    names.push_back(Printable(text, length));
    p += length + 1;
    while (p < end && *h.At(p) == 0) {
      ++p;
    }
  }
  size_t records = 0;
  for (size_t p = at + 12 + table_size, end = at + size; p < end;) {
    if (end - p < kImportLibraryHeader) {
      out.problems.push_back("import libraries: library record cut short");
      return;
    }
    const uint32_t library_size = h.U32(p);
    const uint16_t name_index = Be16(h.At(p + 0x24));
    const uint16_t count = Be16(h.At(p + 0x26));
    if (library_size < kImportLibraryHeader || library_size > end - p ||
        size_t(count) * 4 > library_size - kImportLibraryHeader || out.imports.size() >= kMaxImportLibraries ||
        records + count > kMaxImportRecords) {
      out.problems.push_back("import libraries: invalid library record");
      return;
    }
    ImportLibrary library;
    library.name = name_index < names.size() ? names[name_index] : "#" + std::to_string(name_index);
    library.id = h.U32(p + 0x18);
    library.version = h.U32(p + 0x1C);
    library.min_version = h.U32(p + 0x20);
    for (uint16_t i = 0; i < count; ++i) {
      library.records.push_back(h.U32(p + kImportLibraryHeader + size_t(i) * 4));
    }
    records += count;
    out.imports.push_back(std::move(library));
    p += library_size;
  }
}

void ParseSecurity(const HeaderBytes& h, Header& out) {
  const size_t at = out.security_offset;
  if (!h.Has(at, kSecurityPages)) {
    out.problems.push_back("security info: outside the headers");
    return;
  }
  out.security_header_size = h.U32(at);
  out.image_size = h.U32(at + 4);
  out.image_flags = h.U32(at + 0x10C);
  out.load_address = h.U32(at + 0x110);
  out.export_table = h.U32(at + 0x160);
  out.region = h.U32(at + 0x178);
  out.allowed_media = h.U32(at + 0x17C);
  out.page_descriptor_count = h.U32(at + 0x180);
  if (out.page_descriptor_count > (h.size() - at - kSecurityPages) / kPageDescriptorBytes) {
    out.problems.push_back("security info: page descriptors leave the headers");
    return;
  }
  out.has_security = true;
  uint32_t page = 0;
  for (uint32_t i = 0; i < out.page_descriptor_count; ++i) {
    const uint32_t value = h.U32(at + kSecurityPages + size_t(i) * kPageDescriptorBytes);
    const uint32_t type = value & 0xF;
    const uint32_t count = value >> 4;
    if (!out.pages.empty() && out.pages.back().type == type) {
      out.pages.back().pages += count;
    } else {
      out.pages.push_back({type, page, count});
    }
    page += count;
  }
}

void ParseOptional(const HeaderBytes& h, uint32_t key, uint32_t value, Header& out) {
  size_t size = 0;
  const bool blob = BlobOf(h, key, value, size);
  const auto need = [&](size_t bytes, const char* what) {
    if (!blob || size < bytes) {
      out.problems.push_back(std::string(what) + ": " + (blob ? "cut short" : "outside the headers"));
      return false;
    }
    return true;
  };
  switch (key) {
    case 0x00010001: out.original_base = value; return;
    case 0x00010100: out.entry_point = value; return;
    case 0x00010201: out.image_base = value; return;
    case 0x00020200: out.stack_size = value; return;
    case 0x00020301: out.filesystem_cache = value; return;
    case 0x00020401: out.heap_size = value; return;
    case 0x00030000: out.system_flags = value; return;
    case 0x00040201: out.title_workspace = value; return;
    case kHeaderExecutionInfo:
      if (need(24, "execution ID")) {
        const uint8_t* p = h.At(value);
        out.execution = ExecutionInfo{Be32(p), Be32(p + 4), Be32(p + 8), Be32(p + 12), p[16], p[17], p[18], p[19],
                                      Be32(p + 20)};
      }
      return;
    case kHeaderFileFormat:
      if (need(8, "file format")) {
        out.has_file_format = true;
        out.encryption = Be16(h.At(value + 4));
        out.compression = Be16(h.At(value + 6));
        if (out.compression == 1) {
          for (size_t p = value + 8; p + 8 <= value + size && out.basic_blocks.size() < 0x100000; p += 8) {
            out.basic_blocks.emplace_back(h.U32(p), h.U32(p + 4));
          }
        } else if (out.compression == 2 && size >= 36) {
          out.window_size = h.U32(value + 8);
          out.first_block_size = h.U32(value + 12);
          std::memcpy(out.first_block_sha1.data(), h.At(value + 16), out.first_block_sha1.size());
        }
      }
      return;
    case 0x000103FF:
      if (need(12, "import libraries")) {
        ParseImports(h, value, size, out);
      }
      return;
    case 0x00020104:
      if (need(16, "TLS")) {
        out.tls = Tls{h.U32(value), h.U32(value + 4), h.U32(value + 8), h.U32(value + 12)};
      }
      return;
    case 0x000183FF:
      if (need(4, "original PE name")) {
        out.original_pe_name = Printable(h.At(value + 4), std::min<size_t>(size - 4, 256));
      }
      return;
    case 0x000200FF:
      if (need(4, "static libraries")) {
        for (size_t p = value + 4; p + 16 <= value + size && out.static_libraries.size() < kMaxListedItems; p += 16) {
          const uint8_t* e = h.At(p);
          out.static_libraries.push_back({Printable(e, 8), Be16(e + 8), Be16(e + 10), Be16(e + 12), e[15], e[14]});
        }
      }
      return;
    case 0x000002FF:
      if (need(4, "resources")) {
        for (size_t p = value + 4; p + 16 <= value + size && out.resources.size() < kMaxListedItems; p += 16) {
          out.resources.push_back({Printable(h.At(p), 8), h.U32(p + 8), h.U32(p + 12)});
        }
      }
      return;
    case kHeaderDeltaPatch:
      if (need(0x4C, "delta patch descriptor")) {
        const uint8_t* p = h.At(value);
        DeltaPatch delta;
        delta.size = Be32(p);
        delta.target_version = Be32(p + 4);
        delta.source_version = Be32(p + 8);
        std::memcpy(delta.source_digest.data(), p + 0xC, delta.source_digest.size());
        delta.size_of_target_headers = Be32(p + 0x30);
        delta.headers_source_offset = Be32(p + 0x34);
        delta.headers_source_size = Be32(p + 0x38);
        delta.headers_target_offset = Be32(p + 0x3C);
        delta.image_source_offset = Be32(p + 0x40);
        delta.image_source_size = Be32(p + 0x44);
        delta.image_target_offset = Be32(p + 0x48);
        out.delta = delta;
      }
      return;
    case 0x000407FF:
      if (need(4, "alternate title IDs")) {
        for (size_t p = value + 4; p + 4 <= value + size && out.alternate_title_ids.size() < kMaxListedItems; p += 4) {
          out.alternate_title_ids.push_back(h.U32(p));
        }
      }
      return;
    default:
      return;
  }
}

void AesCbcDecrypt(const uint32_t* rk, int rounds, uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t size) {
  for (size_t n = 0; n < size; n += 16) {
    uint8_t block[16];
    std::memcpy(block, in + n, 16);
    rijndaelDecrypt(rk, rounds, block, out + n);
    for (size_t i = 0; i < 16; ++i) {
      out[n + i] ^= iv[i];
      iv[i] = block[i];
    }
  }
}

// XexModule::ReadImageCompressed: each block holds the size and SHA-1 of the next one, then its chunks. A first block
// whose hash does not match leaves the image empty, which the caller reads as the wrong key.
bool DecodeLzx(const Header& header, const Reader& read, const Cancelled& cancelled, const uint32_t* rk, int rounds,
               LzxDecompress lzx, Image& image) {
  const uint64_t length = header.file_size - header.header_size;
  if (length > kMaxImageBytes) {
    image.error = "the compressed data is larger than the limit";
    return false;
  }
  if (header.window_size == 0 || (header.window_size & (header.window_size - 1)) != 0) {
    image.error = "invalid LZX window size 0x" + Hex32(header.window_size);
    return false;
  }
  const auto stop = [&] {
    if (cancelled && cancelled()) {
      image.error = "cancelled";
      return true;
    }
    return false;
  };
  std::vector<uint8_t> data(static_cast<size_t>(length));
  uint8_t iv[16] = {};
  for (size_t at = 0; at < data.size(); at += kDecodeChunk) {
    const size_t want = std::min<size_t>(kDecodeChunk, data.size() - at);
    if (stop()) {
      return false;
    }
    if (!read(header.header_size + at, data.data() + at, want)) {
      image.error = "the image data is cut short";
      return false;
    }
    if (header.encryption == 1) {
      AesCbcDecrypt(rk, rounds, iv, data.data() + at, data.data() + at, want & ~size_t(15));
    }
  }
  std::vector<uint8_t> joined;
  std::array<uint8_t, 20> expected = header.first_block_sha1;
  size_t at = 0;
  for (uint32_t block = header.first_block_size; block != 0;) {
    if (stop()) {
      return false;
    }
    if (block < 24 || block > data.size() - at) {
      image.error = "an LZX block leaves the file";
      return false;
    }
    const uint8_t* p = data.data() + at;
    uint8_t digest[20];
    sha1::SHA1().processBytes(p, block).finalize(digest);
    if (std::memcmp(digest, expected.data(), expected.size()) != 0) {
      if (at == 0) {
        return true;
      }
      image.error = "an LZX block does not match its hash";
      return false;
    }
    const uint32_t next = Be32(p);
    std::memcpy(expected.data(), p + 4, expected.size());
    for (size_t q = 24;;) {
      if (q + 2 > block) {
        image.error = "an LZX chunk leaves its block";
        return false;
      }
      const size_t chunk = size_t(p[q]) << 8 | p[q + 1];
      q += 2;
      if (chunk == 0) {
        break;
      }
      if (chunk > block - q) {
        image.error = "an LZX chunk leaves its block";
        return false;
      }
      joined.insert(joined.end(), p + q, p + q + chunk);
      q += chunk;
    }
    at += block;
    block = next;
  }
  const int code = lzx(joined.data(), joined.size(), image.bytes.data(), image.bytes.size(), header.window_size,
                       nullptr, 0);
  if (code != 0) {
    image.error = "the LZX data does not decompress (code " + std::to_string(code) + ")";
    return false;
  }
  return true;
}

// One attempt with one key: the image is decoded from scratch into `image.bytes`.
bool DecodeWith(const Header& header, const Reader& read, const Cancelled& cancelled, LzxDecompress lzx,
                const uint8_t* key, Image& image) {
  std::fill(image.bytes.begin(), image.bytes.end(), uint8_t(0));
  uint32_t rk[4 * (MAXNR + 1)] = {};
  int rounds = 0;
  if (header.encryption == 1) {
    uint8_t wrapped[16];
    if (!read(uint64_t(header.security_offset) + 0x150, wrapped, sizeof(wrapped))) {
      image.error = "cannot read the image key field";
      return false;
    }
    uint32_t key_schedule[4 * (MAXNR + 1)];
    const int key_rounds = rijndaelKeySetupDec(key_schedule, key, 128);
    uint8_t session[16];
    rijndaelDecrypt(key_schedule, key_rounds, wrapped, session);
    rounds = rijndaelKeySetupDec(rk, session, 128);
    std::memset(session, 0, sizeof(session));
  }
  if (header.compression == 2) {
    return DecodeLzx(header, read, cancelled, rk, rounds, lzx, image);
  }
  uint8_t iv[16] = {};
  std::vector<uint8_t> chunk;
  uint64_t source = header.header_size;
  size_t target = 0;
  const auto copy = [&](uint64_t length) {
    while (length > 0) {
      if (cancelled && cancelled()) {
        image.error = "cancelled";
        return false;
      }
      const size_t want = size_t(std::min<uint64_t>(length, kDecodeChunk));
      chunk.resize(want);
      if (!read(source, chunk.data(), want)) {
        image.error = "the image data is cut short";
        return false;
      }
      if (header.encryption == 1) {
        AesCbcDecrypt(rk, rounds, iv, chunk.data(), image.bytes.data() + target, want);
      } else {
        std::memcpy(image.bytes.data() + target, chunk.data(), want);
      }
      source += want;
      target += want;
      length -= want;
    }
    return true;
  };

  if (header.compression == 0) {
    const uint64_t length = header.file_size - header.header_size;
    if (length > image.bytes.size() || (header.encryption == 1 && length % 16 != 0)) {
      image.error = "the uncompressed data does not fit the image";
      return false;
    }
    return copy(length);
  }
  for (const auto& [data, zero] : header.basic_blocks) {
    if (data > image.bytes.size() - target || zero > image.bytes.size() - target - data ||
        (header.encryption == 1 && data % 16 != 0)) {
      image.error = "a compressed block does not fit the image";
      return false;
    }
    if (!copy(data)) {
      return false;
    }
    target += zero;
  }
  return true;
}

}  // namespace

std::string VersionText(uint32_t value) {
  char text[32];
  std::snprintf(text, sizeof(text), "%u.%u.%u.%u", value >> 28, (value >> 24) & 0xF, (value >> 8) & 0xFFFF,
                value & 0xFF);
  return text;
}

const char* HeaderKeyName(uint32_t key) {
  switch (key) {
    case 0x000002FF: return "resource info";
    case kHeaderFileFormat: return "file format info";
    case kHeaderDeltaPatch: return "delta patch descriptor";
    case 0x00000405: return "base reference";
    case 0x000080FF: return "bounding path";
    case 0x00008105: return "device ID";
    case 0x00010001: return "original base address";
    case 0x00010100: return "entry point";
    case 0x00010201: return "image base address";
    case 0x000103FF: return "import libraries";
    case 0x00018002: return "checksum timestamp";
    case 0x00018102: return "enabled for callcap";
    case 0x00018200: return "enabled for fastcap";
    case 0x000183FF: return "original PE name";
    case 0x000200FF: return "static libraries";
    case 0x00020104: return "TLS info";
    case 0x00020200: return "default stack size";
    case 0x00020301: return "default filesystem cache size";
    case 0x00020401: return "default heap size";
    case 0x00028002: return "page heap size and flags";
    case 0x00030000: return "system flags";
    case kHeaderExecutionInfo: return "execution ID";
    case 0x00040201: return "title workspace size";
    case 0x00040310: return "game ratings";
    case 0x00040404: return "LAN key";
    case 0x000405FF: return "Xbox 360 logo";
    case 0x000406FF: return "multidisc media IDs";
    case 0x000407FF: return "alternate title IDs";
    case 0x00040801: return "additional title memory";
    case 0x00E10402: return "exports by name";
    default: return "unknown";
  }
}

const char* CompressionName(uint16_t compression) {
  switch (compression) {
    case 0: return "none";
    case 1: return "basic";
    case 2: return "normal (LZX)";
    case 3: return "delta";
    default: return "unknown";
  }
}

const char* EncryptionName(uint16_t encryption) {
  switch (encryption) {
    case 0: return "none";
    case 1: return "normal (AES)";
    default: return "unknown";
  }
}

Header ParseHeader(uint64_t file_size, const Reader& read) {
  Header out;
  out.file_size = file_size;
  uint8_t fixed[kFixedHeader];
  if (file_size < kFixedHeader || !read(0, fixed, sizeof(fixed))) {
    out.error = file_size < 4 ? "the file is too small to be an executable" : "the XEX header is cut short";
    if (file_size >= 4 && read(0, fixed, 4)) {
      out.magic = Be32(fixed);
    }
    return out;
  }
  out.magic = Be32(fixed);
  out.module_flags = Be32(fixed + 4);
  out.header_size = Be32(fixed + 8);
  out.security_offset = Be32(fixed + 16);
  out.header_count = Be32(fixed + 20);
  if (out.magic != kMagicXex2) {
    out.error = std::memcmp(fixed, "XEX", 3) == 0 ? "an XEX format other than XEX2" : "not an XEX2 file";
    return out;
  }
  if (out.header_count > kMaxOptionalHeaders) {
    out.error = "too many optional headers (" + std::to_string(out.header_count) + ")";
    return out;
  }
  if (out.header_size < kFixedHeader + size_t(out.header_count) * 8 || out.header_size > kMaxHeaderBytes) {
    out.error = "invalid header size 0x" + Hex32(out.header_size);
    return out;
  }
  if (out.header_size > file_size) {
    out.error = "the XEX headers are cut short (0x" + Hex32(out.header_size) + " bytes declared)";
    return out;
  }
  std::vector<uint8_t> bytes(out.header_size);
  if (!read(0, bytes.data(), bytes.size())) {
    out.error = "cannot read the XEX headers";
    return out;
  }
  const HeaderBytes h(std::move(bytes));
  out.valid = true;
  for (uint32_t i = 0; i < out.header_count; ++i) {
    const uint32_t key = h.U32(kFixedHeader + size_t(i) * 8);
    const uint32_t value = h.U32(kFixedHeader + size_t(i) * 8 + 4);
    out.optional.emplace_back(key, value);
    ParseOptional(h, key, value, out);
  }
  ParseSecurity(h, out);
  return out;
}

Image DecodeImage(const Header& header, const Reader& read, const Cancelled& cancelled, LzxDecompress lzx) {
  Image image;
  if (!header.valid || !header.has_security || !header.has_file_format) {
    image.error = "the headers needed to decode the image are missing";
    return image;
  }
  if (header.compression == 2 && !lzx) {
    image.error = "LZX-compressed images need ReXGlue's decoder, which this program does not load";
    return image;
  }
  if (header.compression > 2) {
    image.error = header.compression == 3 ? "a delta (patch) image cannot be decoded alone" : "unknown compression";
    return image;
  }
  if (header.encryption > 1) {
    image.error = "unknown encryption";
    return image;
  }
  uint64_t paged = 0;
  for (const PageRun& run : header.pages) {
    paged += uint64_t(run.pages) * header.PageSize();
  }
  if (header.image_size == 0 || header.image_size > kMaxImageBytes || paged != header.image_size) {
    image.error = "invalid image size 0x" + Hex32(header.image_size);
    return image;
  }
  image.base = header.load_address;
  image.bytes.assign(header.image_size, 0);
  const auto is_pe = [&] { return image.bytes.size() >= 2 && image.bytes[0] == 'M' && image.bytes[1] == 'Z'; };
  const uint8_t* keys[] = {kRetailKey, kDevelopmentKey};
  const char* names[] = {"retail", "development"};
  for (size_t attempt = 0; attempt < (header.encryption == 1 ? 2u : 1u); ++attempt) {
    image.error.clear();
    if (!DecodeWith(header, read, cancelled, lzx, keys[attempt], image)) {
      image.bytes.clear();
      return image;
    }
    if (is_pe()) {
      image.ok = true;
      image.key = header.encryption == 1 ? names[attempt] : "none";
      return image;
    }
  }
  image.bytes.clear();
  image.error = "the decoded data is not a PE image (unknown key or damaged data)";
  return image;
}

const FunctionEntry* Pe::FunctionAt(uint32_t address) const {
  const auto it = std::lower_bound(functions.begin(), functions.end(), address,
                                   [](const FunctionEntry& entry, uint32_t at) { return entry.begin < at; });
  return it != functions.end() && it->begin == address ? &*it : nullptr;
}

Pe ParsePe(const Image& image) {
  Pe pe;
  const std::vector<uint8_t>& b = image.bytes;
  const auto has = [&](size_t offset, size_t length) { return offset <= b.size() && length <= b.size() - offset; };
  if (!image.ok || !has(0, 0x40) || b[0] != 'M' || b[1] != 'Z') {
    pe.error = "no DOS header";
    return pe;
  }
  const size_t nt = Le32(&b[0x3C]);
  if (!has(nt, 24) || std::memcmp(&b[nt], "PE\0\0", 4) != 0) {
    pe.error = "no PE signature";
    return pe;
  }
  pe.machine = Le16(&b[nt + 4]);
  const uint16_t section_count = Le16(&b[nt + 6]);
  pe.timestamp = Le32(&b[nt + 8]);
  const uint16_t optional_size = Le16(&b[nt + 20]);
  pe.characteristics = Le16(&b[nt + 22]);
  const size_t opt = nt + 24;
  if (optional_size < 224 || !has(opt, optional_size) || Le16(&b[opt]) != 0x10B) {
    pe.error = "no 32-bit optional header";
    return pe;
  }
  pe.entry_rva = Le32(&b[opt + 16]);
  pe.image_base = Le32(&b[opt + 28]);
  pe.section_alignment = Le32(&b[opt + 32]);
  pe.file_alignment = Le32(&b[opt + 36]);
  pe.size_of_image = Le32(&b[opt + 56]);
  pe.size_of_headers = Le32(&b[opt + 60]);
  pe.subsystem = Le16(&b[opt + 68]);
  const uint32_t directories = Le32(&b[opt + 92]);
  const auto directory = [&](uint32_t index, uint32_t& rva, uint32_t& size) {
    if (index < directories && index < 16) {
      rva = Le32(&b[opt + 96 + index * 8]);
      size = Le32(&b[opt + 96 + index * 8 + 4]);
    }
  };
  directory(0, pe.export_rva, pe.export_size);
  directory(1, pe.import_rva, pe.import_size);
  directory(3, pe.exception_rva, pe.exception_size);
  directory(9, pe.tls_rva, pe.tls_size);
  const size_t sections = opt + optional_size;
  if (section_count > kMaxPeSections || !has(sections, size_t(section_count) * 40)) {
    pe.error = "the section table leaves the image";
    return pe;
  }
  for (uint16_t i = 0; i < section_count; ++i) {
    const uint8_t* s = &b[sections + size_t(i) * 40];
    pe.sections.push_back({Printable(s, 8), Le32(s + 12), Le32(s + 8), Le32(s + 20), Le32(s + 16), Le32(s + 36)});
  }
  pe.valid = true;

  // .pdata entries are big-endian: begin, then prolog (8 bits), length in words (22), 32-bit and exception flags.
  if (pe.exception_size == 0) {
    pe.functions_error = "no exception directory";
  } else if (pe.exception_size % 8 != 0 || !has(pe.exception_rva, pe.exception_size) ||
             pe.exception_size / 8 > kMaxFunctionEntries) {
    pe.functions_error = "the exception directory leaves the image";
  } else {
    for (uint32_t at = pe.exception_rva; at < pe.exception_rva + pe.exception_size; at += 8) {
      const uint32_t begin = Be32(&b[at]);
      if (begin == 0) {
        continue;
      }
      pe.functions.push_back({begin, ((Be32(&b[at + 4]) >> 8) & 0x3FFFFF) * 4});
    }
    std::sort(pe.functions.begin(), pe.functions.end(),
              [](const FunctionEntry& a, const FunctionEntry& b) { return a.begin < b.begin; });
  }
  return pe;
}

std::vector<ImportRecord> ReadImportRecords(const Header& header, const Image& image, size_t& unreadable) {
  std::vector<ImportRecord> records;
  unreadable = 0;
  if (!image.ok) {
    return records;
  }
  for (const ImportLibrary& library : header.imports) {
    for (const uint32_t address : library.records) {
      const uint64_t at = uint64_t(address) - image.base;
      if (address < image.base || at + 4 > image.bytes.size()) {
        ++unreadable;
        continue;
      }
      const uint32_t word = Be32(&image.bytes[size_t(at)]);
      records.push_back({address, uint8_t(word >> 24), uint8_t(word >> 16), uint16_t(word)});
    }
  }
  return records;
}

TitleStrings ReadTitleStrings(const Header& header, const Image& image) {
  TitleStrings out;
  if (!header.execution || !image.ok) {
    out.error = "no decoded image";
    return out;
  }
  const std::string name = Hex32(header.execution->title_id);
  const auto resource = std::find_if(header.resources.begin(), header.resources.end(),
                                     [&](const Resource& r) { return r.name == name; });
  if (resource == header.resources.end()) {
    out.error = "no XDBF resource named " + name;
    return out;
  }
  const uint64_t at = uint64_t(resource->address) - image.base;
  if (resource->address < image.base || at > image.bytes.size() || resource->size > image.bytes.size() - at ||
      resource->size < 24) {
    out.error = "the XDBF resource leaves the image";
    return out;
  }
  const uint8_t* data = &image.bytes[size_t(at)];
  const size_t size = resource->size;
  const uint32_t entry_count = Be32(data + 8), entry_used = Be32(data + 12), free_count = Be32(data + 16);
  if (std::memcmp(data, "XDBF", 4) != 0 || entry_used > entry_count || entry_count > (size - 24) / 18 ||
      free_count > (size - 24 - size_t(entry_count) * 18) / 8) {
    out.error = "the XDBF resource is malformed";
    return out;
  }
  out.found = true;
  const uint8_t* entries = data + 24;
  const size_t content = 24 + size_t(entry_count) * 18 + size_t(free_count) * 8;
  const auto block = [&](uint16_t section, uint64_t id, size_t& length) -> const uint8_t* {
    for (uint32_t i = 0; i < entry_used; ++i) {
      const uint8_t* e = entries + size_t(i) * 18;
      const uint64_t entry_id = uint64_t(Be32(e + 2)) << 32 | Be32(e + 6);
      const size_t offset = Be32(e + 10);
      length = Be32(e + 14);
      if (Be16(e) == section && entry_id == id) {
        return offset <= size - content && length <= size - content - offset ? data + content + offset : nullptr;
      }
    }
    return nullptr;
  };
  for (uint32_t i = 0; i < entry_used; ++i) {
    const uint8_t* e = entries + size_t(i) * 18;
    if (Be16(e) == 3 && Be32(e + 2) == 0 && Be32(e + 6) < 13 && out.languages.size() < 16) {
      out.languages.push_back(Be32(e + 6));
    }
  }
  std::sort(out.languages.begin(), out.languages.end());
  size_t length = 0;
  if (const uint8_t* xstc = block(1, 0x58535443, length); xstc && length >= 16 && std::memcmp(xstc, "XSTC", 4) == 0) {
    out.default_language = Be32(xstc + 12);
  }
  const uint8_t* xstr = block(3, out.default_language ? out.default_language : 1, length);
  if (!xstr || length < 14 || std::memcmp(xstr, "XSTR", 4) != 0) {
    return out;
  }
  const uint8_t* p = xstr + 14;
  const uint8_t* end = xstr + length;
  for (uint16_t i = 0, count = Be16(xstr + 12); i < count && end - p >= 4; ++i) {
    const uint16_t id = Be16(p);
    const uint16_t text_length = Be16(p + 2);
    p += 4;
    if (end - p < text_length) {
      break;
    }
    if (id == 0x8000) {
      out.title.assign(reinterpret_cast<const char*>(p), std::min<size_t>(text_length, 128));
      for (char& c : out.title) {
        if (static_cast<unsigned char>(c) < 0x20) {
          c = '?';
        }
      }
      break;
    }
    p += text_length;
  }
  return out;
}

const char* LanguageName(uint32_t language) {
  static constexpr const char* kNames[] = {"invalid", "English", "Japanese", "German", "French", "Spanish", "Italian",
                                           "Korean", "Traditional Chinese", "Portuguese", "Simplified Chinese",
                                           "Polish", "Russian"};
  return language < std::size(kNames) ? kNames[language] : "unknown";
}

}  // namespace iron_man_2::xex
