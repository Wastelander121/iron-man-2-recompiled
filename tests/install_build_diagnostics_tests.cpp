#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "build_diagnostics.h"
#include "build_locators.h"
#include "game_files.h"
#include "game_manifest.h"
#include "log_policy.h"
#include "lzx_decoder.h"
#include "sha256.h"
#include "stfs.h"
#include "test_isolation.h"
#include "updater/update_journal.h"
#include "xdvdfs_image_fixture.h"
#include "xex_info.h"

#include "TinySHA1.hpp"
extern "C" {
#include "rijndael-alg-fst.h"
}

namespace fs = std::filesystem;
using namespace iron_man_2;
using namespace iron_man_2::xdvdfs_fixture;
namespace isolation = iron_man_2::test_isolation;

namespace {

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

#define CHECK_STATUS(expression, expected)                                                             \
  do {                                                                                                 \
    ++g_checks;                                                                                        \
    const InstallStatus status_ = (expression);                                                        \
    if (status_ != (expected)) {                                                                       \
      ++g_failures;                                                                                    \
      std::printf("  FAIL %s:%d  status %d, wanted %d\n", __FILE__, __LINE__, int(status_), int(expected)); \
    }                                                                                                  \
  } while (0)

isolation::TestSandbox* g_sandbox = nullptr;

fs::path NewCase(const char* tag) {
  return g_sandbox->NewDir(tag);
}

// ---- Bytes and files ----

void Be16At(Bytes& b, size_t at, uint16_t v) {
  b[at] = uint8_t(v >> 8);
  b[at + 1] = uint8_t(v);
}

void Be32At(Bytes& b, size_t at, uint32_t v) {
  Be16At(b, at, uint16_t(v >> 16));
  Be16At(b, at + 2, uint16_t(v));
}

void PutBytes(Bytes& b, size_t at, const void* data, size_t size) {
  std::memcpy(&b[at], data, size);
}

Bytes Pattern(size_t size, uint32_t seed) {
  Bytes data(size);
  uint32_t x = seed * 2654435761u + 1;
  for (uint8_t& c : data) {
    x = x * 1664525u + 1013904223u;
    c = uint8_t(x >> 24);
  }
  return data;
}

void WriteBytes(const fs::path& path, const Bytes& data) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

std::string FileSha(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  Sha256 hash;
  char buffer[1 << 16];
  while (in) {
    in.read(buffer, sizeof(buffer));
    hash.Update(buffer, size_t(in.gcount()));
  }
  return ToHex(hash.Finish());
}

// Every file under `root` with its SHA-256: equal before and after means nothing was changed.
std::map<std::string, std::string> TreeDigest(const fs::path& root) {
  std::map<std::string, std::string> out;
  std::error_code ec;
  if (fs::is_regular_file(root, ec)) {
    out[""] = FileSha(root);
    return out;
  }
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::string name = isolation::Utf8(it->path().lexically_relative(root));
    std::replace(name.begin(), name.end(), '\\', '/');
    out[name] = it->is_regular_file() ? FileSha(it->path()) : "<dir>";
  }
  return out;
}

Sha256Digest Digest(const Bytes& data) {
  Sha256 hash;
  hash.Update(data.data(), data.size());
  return hash.Finish();
}

bool Contains(const std::vector<std::string>& lines, const std::string& text) {
  return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
}

// ---- Synthetic PE images and XEX2 files ----

constexpr uint32_t kBase = manifest::kImageBase;
constexpr uint32_t kTitle = manifest::kTitleId;
constexpr uint32_t kMedia = manifest::kMediaId;
constexpr uint32_t kFullImage = 0x480000;  // reaches past every production fingerprint
constexpr uint32_t kSmallImage = 0x10000;
constexpr uint32_t kPage = 0x1000;
constexpr uint32_t kFunctionBytes = 0x800;
constexpr uint32_t kImportsAt = 0x400;
constexpr uint32_t kXdbfAt = 0x800;
constexpr char kSyntheticTitle[] = "Synthetic Iron";

struct Function {
  uint32_t address = 0;
  uint32_t length = kFunctionBytes;
};

class PeImage {
 public:
  explicit PeImage(uint32_t size) : bytes_(size, 0), size_(size) {}

  Bytes& bytes() { return bytes_; }
  uint32_t pdata() const { return size_ - kPage; }

  void Put(uint32_t address, uint32_t value) { Be32At(bytes_, address - kBase, value); }

  // The spec's words at `address`, and a .pdata entry for it.
  void Place(const locators::Spec& spec, uint32_t address, uint32_t length = kFunctionBytes) {
    for (const locators::Word& word : spec.words) {
      Put(address + word.offset, word.value);
    }
    functions_.push_back({address, length});
  }

  void AddFunction(uint32_t address, uint32_t length = kFunctionBytes) { functions_.push_back({address, length}); }

  Bytes Finish() {
    Bytes& b = bytes_;
    b[0] = 'M';
    b[1] = 'Z';
    PutLe32(b, 0x3C, 0x80);
    PutBytes(b, 0x80, "PE\0\0", 4);
    PutLe16(b, 0x84, 0x1F2);
    PutLe16(b, 0x86, 2);
    PutLe32(b, 0x88, manifest::kPeTimestamp);
    PutLe16(b, 0x94, 224);
    PutLe16(b, 0x96, 0x0102);
    const size_t opt = 0x98;
    PutLe16(b, opt, 0x10B);
    PutLe32(b, opt + 16, 0x1000);
    PutLe32(b, opt + 28, kBase);
    PutLe32(b, opt + 32, kPage);
    PutLe32(b, opt + 36, 0x200);
    PutLe32(b, opt + 56, size_);
    PutLe32(b, opt + 60, kPage);
    PutLe32(b, opt + 92, 16);
    PutLe32(b, opt + 96 + 3 * 8, pdata());
    PutLe32(b, opt + 96 + 3 * 8 + 4, uint32_t(functions_.size() * 8));
    const size_t sections = opt + 224;
    Section(sections, ".text", 0x1000, pdata() - 0x1000, 0x60000020);
    Section(sections + 40, ".pdata", pdata(), kPage, 0x40000040);
    size_t at = pdata();
    for (const Function& f : functions_) {
      Be32At(b, at, f.address);
      Be32At(b, at + 4, (f.length / 4) << 8 | 3);
      at += 8;
    }
    // Import records: xam.xex ordinals 0x10 and 0x20, xboxkrnl.exe 0x05 and 0x07.
    const uint32_t records[] = {0x01000010, 0x01000020, 0x00010005, 0x01010007};
    for (size_t i = 0; i < std::size(records); ++i) {
      Be32At(b, kImportsAt + i * 4, records[i]);
    }
    WriteXdbf();
    return b;
  }

  uint32_t xdbf_size() const { return xdbf_size_; }

 private:
  void Section(size_t at, const char* name, uint32_t va, uint32_t size, uint32_t flags) {
    PutBytes(bytes_, at, name, std::strlen(name));
    PutLe32(bytes_, at + 8, size);
    PutLe32(bytes_, at + 12, va);
    PutLe32(bytes_, at + 16, size);
    PutLe32(bytes_, at + 20, va);
    PutLe32(bytes_, at + 36, flags);
  }

  void WriteXdbf() {
    Bytes& b = bytes_;
    const size_t content = kXdbfAt + 24 + 2 * 18;
    PutBytes(b, kXdbfAt, "XDBF", 4);
    Be32At(b, kXdbfAt + 8, 2);
    Be32At(b, kXdbfAt + 12, 2);
    const auto entry = [&](size_t index, uint16_t section, uint32_t id, uint32_t offset, uint32_t length) {
      const size_t e = kXdbfAt + 24 + index * 18;
      Be16At(b, e, section);
      Be32At(b, e + 6, id);
      Be32At(b, e + 10, offset);
      Be32At(b, e + 14, length);
    };
    entry(0, 1, 0x58535443, 0, 16);
    PutBytes(b, content, "XSTC", 4);
    Be32At(b, content + 12, 1);
    const uint16_t text = uint16_t(std::strlen(kSyntheticTitle));
    const uint32_t xstr = 14 + 4 + text;
    entry(1, 3, 1, 16, xstr);
    PutBytes(b, content + 16, "XSTR", 4);
    Be16At(b, content + 16 + 12, 1);
    Be16At(b, content + 16 + 14, 0x8000);
    Be16At(b, content + 16 + 16, text);
    PutBytes(b, content + 16 + 18, kSyntheticTitle, text);
    xdbf_size_ = uint32_t(content - kXdbfAt + 16 + xstr);
  }

  Bytes bytes_;
  uint32_t size_;
  std::vector<Function> functions_;
  uint32_t xdbf_size_ = 0;
};

// Every production fingerprint at the supported build's address.
Bytes SupportedImage(uint32_t* xdbf_size = nullptr) {
  PeImage image(kFullImage);
  for (const locators::Spec& spec : locators::ProductionSpecs()) {
    image.Place(spec, spec.address);
  }
  Bytes bytes = image.Finish();
  if (xdbf_size) {
    *xdbf_size = image.xdbf_size();
  }
  return bytes;
}

struct XexOptions {
  uint32_t title = kTitle;
  uint32_t media = kMedia;
  uint32_t version = manifest::kVersion;
  uint32_t base_version = manifest::kBaseVersion;
  uint16_t encryption = 0;  // 1: AES with the development key
  uint16_t compression = 1;
  bool real_lzx = false;  // the chunks hold a real LZX stream, for the SDK decoder
  bool patch = false;
  uint32_t delta_source = manifest::kVersion;
};

void EncryptCbc(const uint8_t key[16], Bytes& data) {
  uint32_t rk[4 * (MAXNR + 1)];
  const int rounds = rijndaelKeySetupEnc(rk, key, 128);
  uint8_t iv[16] = {};
  for (size_t at = 0; at + 16 <= data.size(); at += 16) {
    uint8_t block[16];
    for (int i = 0; i < 16; ++i) {
      block[i] = uint8_t(data[at + i] ^ iv[i]);
    }
    rijndaelEncrypt(rk, rounds, block, &data[at]);
    std::memcpy(iv, &data[at], 16);
  }
}

constexpr uint32_t kLzxWindow = 0x8000;

// A real LZX stream for the SDK decoder: one uncompressed block, which carries the image verbatim after the block header.
Bytes UncompressedLzxStream(const Bytes& image) {
  const uint32_t size = uint32_t(image.size());
  Bytes stream;
  const uint16_t first = uint16_t((0x3u << 12) | (size >> 12));
  const uint16_t second = uint16_t((size & 0xFFF) << 4);
  for (const uint16_t word : {first, second}) {
    stream.push_back(uint8_t(word));
    stream.push_back(uint8_t(word >> 8));
  }
  for (int i = 0; i < 3; ++i) {
    stream.insert(stream.end(), {1, 0, 0, 0});
  }
  stream.insert(stream.end(), image.begin(), image.end());
  if (size & 1) {
    stream.push_back(0);
  }
  return stream;
}

// The block chain XexModule::ReadImageCompressed walks. The chunks hold the image as is, which StoredLzx "decodes".
Bytes LzxPayload(const Bytes& image, Bytes& format, bool real) {
  const Bytes source = real ? UncompressedLzxStream(image) : image;
  constexpr size_t kChunk = 0x2000, kChunksPerBlock = 3;
  std::vector<Bytes> blocks;
  for (size_t at = 0; at < source.size();) {
    Bytes block(24, 0);
    for (size_t n = 0; n < kChunksPerBlock && at < source.size(); ++n) {
      const size_t size = std::min(kChunk, source.size() - at);
      block.push_back(uint8_t(size >> 8));
      block.push_back(uint8_t(size));
      block.insert(block.end(), source.begin() + at, source.begin() + at + size);
      at += size;
    }
    block.insert(block.end(), {0, 0});
    blocks.push_back(std::move(block));
  }
  uint32_t next_size = 0;
  uint8_t next_sha1[20] = {};
  for (auto it = blocks.rbegin(); it != blocks.rend(); ++it) {
    Be32At(*it, 0, next_size);
    PutBytes(*it, 4, next_sha1, sizeof(next_sha1));
    next_size = uint32_t(it->size());
    sha1::SHA1().processBytes(it->data(), it->size()).finalize(next_sha1);
  }
  format.assign(36, 0);
  Be32At(format, 0, 36);
  Be16At(format, 6, 2);
  Be32At(format, 8, kLzxWindow);
  Be32At(format, 12, next_size);
  PutBytes(format, 16, next_sha1, sizeof(next_sha1));
  Bytes payload;
  for (const Bytes& block : blocks) {
    payload.insert(payload.end(), block.begin(), block.end());
  }
  payload.resize((payload.size() + 15) & ~size_t(15), 0);
  return payload;
}

int StoredLzx(const void* data, size_t size, void* out, size_t out_size, uint32_t window, void*, size_t) {
  if (window != kLzxWindow || size != out_size) {
    return 1;
  }
  std::memcpy(out, data, size);
  return 0;
}

Bytes BuildXex(const Bytes& image, const XexOptions& o = {}) {
  constexpr uint32_t kHeaderSize = 0x1000;
  constexpr uint32_t kExecutionAt = 0x200, kImportsBlobAt = 0x220, kResourcesAt = 0x300, kNameAt = 0x340,
                     kDeltaAt = 0x380, kFormatAt = 0x500, kSecurityAt = 0x800;
  Bytes x(kHeaderSize, 0);
  std::vector<std::pair<uint32_t, uint32_t>> optional = {
      {xex::kHeaderExecutionInfo, kExecutionAt}, {xex::kHeaderFileFormat, kFormatAt}, {0x000103FF, kImportsBlobAt},
      {0x00010100, kBase + 0x1000},             {0x00010201, kBase},                 {0x000002FF, kResourcesAt},
      {0x000183FF, kNameAt}};
  if (o.patch) {
    optional.push_back({xex::kHeaderDeltaPatch, kDeltaAt});
  }
  PutBytes(x, 0, "XEX2", 4);
  Be32At(x, 4, o.patch ? (1 | xex::kModulePatchDelta) : 1);
  Be32At(x, 8, kHeaderSize);
  Be32At(x, 16, kSecurityAt);
  Be32At(x, 20, uint32_t(optional.size()));
  for (size_t i = 0; i < optional.size(); ++i) {
    Be32At(x, 24 + i * 8, optional[i].first);
    Be32At(x, 28 + i * 8, optional[i].second);
  }
  Be32At(x, kExecutionAt, o.media);
  Be32At(x, kExecutionAt + 4, o.version);
  Be32At(x, kExecutionAt + 8, o.base_version);
  Be32At(x, kExecutionAt + 12, o.title);
  x[kExecutionAt + 18] = 1;
  x[kExecutionAt + 19] = 1;

  // Imports: two names, then one library record each with two record addresses.
  const char names[] = "xam.xex\0xboxkrnl.exe\0\0\0";
  const uint32_t table = 24;
  uint32_t at = kImportsBlobAt + 12;
  PutBytes(x, at, names, table);
  at += table;
  for (uint16_t lib = 0; lib < 2; ++lib) {
    const uint32_t size = 0x28 + 8;
    Be32At(x, at, size);
    Be32At(x, at + 0x1C, 0x20247000);
    Be32At(x, at + 0x20, 0x2022FB00);
    Be16At(x, at + 0x24, lib);
    Be16At(x, at + 0x26, 2);
    Be32At(x, at + 0x28, kBase + kImportsAt + lib * 8);
    Be32At(x, at + 0x2C, kBase + kImportsAt + lib * 8 + 4);
    at += size;
  }
  Be32At(x, kImportsBlobAt, at - kImportsBlobAt);
  Be32At(x, kImportsBlobAt + 4, table);
  Be32At(x, kImportsBlobAt + 8, 2);

  char resource[9];
  std::snprintf(resource, sizeof(resource), "%08X", o.title);
  Be32At(x, kResourcesAt, 20);
  PutBytes(x, kResourcesAt + 4, resource, 8);
  Be32At(x, kResourcesAt + 12, kBase + kXdbfAt);
  Be32At(x, kResourcesAt + 16, 0x100);
  Be32At(x, kNameAt, 16);
  PutBytes(x, kNameAt + 4, "default.exe", 11);
  if (o.patch) {
    Be32At(x, kDeltaAt, 0x4C);
    Be32At(x, kDeltaAt + 4, o.version);
    Be32At(x, kDeltaAt + 8, o.delta_source);
  }

  // Security info: 4 KiB pages, one read-only header page, code pages, one data page for .pdata.
  const uint32_t pages = uint32_t(image.size() / kPage);
  Be32At(x, kSecurityAt + 4, uint32_t(image.size()));
  Be32At(x, kSecurityAt + 0x10C, 0x10000000);
  Be32At(x, kSecurityAt + 0x110, kBase);
  if (o.encryption == 1) {
    uint8_t session[16];
    for (int i = 0; i < 16; ++i) {
      session[i] = uint8_t(0x31 + i * 7);
    }
    Bytes wrapped(session, session + 16);
    const uint8_t development[16] = {};
    EncryptCbc(development, wrapped);  // one block: CBC with a zero IV is ECB
    PutBytes(x, kSecurityAt + 0x150, wrapped.data(), 16);
    Bytes payload = image;
    Be32At(x, kFormatAt, 8);
    if (o.compression == 2) {
      Bytes format;
      payload = LzxPayload(image, format, o.real_lzx);
      PutBytes(x, kFormatAt, format.data(), format.size());
    }
    EncryptCbc(session, payload);
    Be16At(x, kFormatAt + 4, 1);
    Be16At(x, kFormatAt + 6, o.compression == 2 ? 2 : 0);
    Be32At(x, kSecurityAt + 0x180, image.empty() ? 0 : 3);
    if (!image.empty()) {
      Be32At(x, kSecurityAt + 0x184, 1u << 4 | 3);
      Be32At(x, kSecurityAt + 0x184 + 24, (pages - 2) << 4 | 1);
      Be32At(x, kSecurityAt + 0x184 + 48, 1u << 4 | 2);
    }
    x.insert(x.end(), payload.begin(), payload.end());
    return x;
  }
  Be32At(x, kSecurityAt + 0x180, image.empty() ? 0 : 3);
  if (!image.empty()) {
    Be32At(x, kSecurityAt + 0x184, 1u << 4 | 3);
    Be32At(x, kSecurityAt + 0x184 + 24, (pages - 2) << 4 | 1);
    Be32At(x, kSecurityAt + 0x184 + 48, 1u << 4 | 2);
  }

  Bytes payload;
  Be16At(x, kFormatAt + 4, o.encryption);
  Be16At(x, kFormatAt + 6, o.patch ? 3 : o.compression);
  if (o.patch || o.compression == 0) {
    Be32At(x, kFormatAt, 8);
    payload = o.patch ? Pattern(4096, 77) : image;
  } else if (o.compression == 2) {
    Bytes format;
    payload = LzxPayload(image, format, o.real_lzx);
    PutBytes(x, kFormatAt, format.data(), 4);
    PutBytes(x, kFormatAt + 8, format.data() + 8, format.size() - 8);
  } else {
    const auto zero_page = [&](size_t page) {
      return std::all_of(image.begin() + page, image.begin() + page + kPage, [](uint8_t c) { return c == 0; });
    };
    std::vector<std::pair<uint32_t, uint32_t>> blocks;
    for (size_t p = 0; p < image.size();) {
      size_t data_end = p;
      while (data_end < image.size() && !zero_page(data_end)) {
        data_end += kPage;
      }
      size_t zero_end = data_end;
      while (zero_end < image.size() && zero_page(zero_end)) {
        zero_end += kPage;
      }
      blocks.emplace_back(uint32_t(data_end - p), uint32_t(zero_end - data_end));
      payload.insert(payload.end(), image.begin() + p, image.begin() + data_end);
      p = zero_end;
    }
    if (blocks.size() > 60) {
      std::printf("  test bug: too many basic blocks\n");
      std::abort();
    }
    Be32At(x, kFormatAt, uint32_t(8 + blocks.size() * 8));
    for (size_t i = 0; i < blocks.size(); ++i) {
      Be32At(x, kFormatAt + 8 + i * 8, blocks[i].first);
      Be32At(x, kFormatAt + 12 + i * 8, blocks[i].second);
    }
  }
  x.insert(x.end(), payload.begin(), payload.end());
  return x;
}

GameDescriptor DescriptorFor(const Bytes& xex) {
  GameDescriptor game;
  game.xex_name = "default.xex";
  game.xex_size = xex.size();
  game.xex_sha256 = Digest(xex);
  game.title_id = kTitle;
  game.media_id = kMedia;
  game.required_files = {{"default.xex", xex.size()}, {"data/a.bin", 3000}, {"data/deep/b.bin", 10}};
  return game;
}

std::vector<Node> Disc(const Bytes& xex, bool complete = true) {
  std::vector<Node> data = {MakeDir("Deep", {MakeFile("b.bin", Pattern(10, 3))})};
  if (complete) {
    data.push_back(MakeFile("a.bin", Pattern(3000, 2)));
  }
  return {MakeFile("Default.xex", xex), MakeDir("Data", data), MakeFile("Readme.txt", Pattern(50, 9))};
}

fs::path WriteDisc(const fs::path& dir, const std::vector<Node>& nodes, const ImageOptions& options = {}) {
  const fs::path path = dir / "disc.iso";
  WriteImage(path, BuildImage(nodes, options));
  return path;
}

void WriteFolder(const fs::path& root, const std::vector<Node>& nodes) {
  for (const Node& node : nodes) {
    if (node.dir) {
      fs::create_directories(root / node.name);
      WriteFolder(root / node.name, node.children);
    } else {
      WriteBytes(root / node.name, node.data);
    }
  }
}

// ---- Synthetic STFS packages ----

struct PackageOptions {
  const char* magic = "LIVE";
  uint32_t content_type = stfs::kContentTitleUpdate;
  uint32_t title = kTitle;
  uint32_t media = kMedia;
  uint32_t version = 0x00000002;
  uint32_t base_version = manifest::kVersion;
};

Bytes BuildPackage(const PackageOptions& o, const std::vector<std::pair<std::string, Bytes>>& files) {
  constexpr uint32_t kHeader = 0xA000;
  const auto block_at = [](uint32_t block) { return size_t(kHeader) + size_t(block + 1) * kPage; };
  uint32_t next = 1;
  std::vector<uint32_t> starts;
  for (const auto& [name, data] : files) {
    starts.push_back(next);
    next += uint32_t((data.size() + kPage - 1) / kPage);
  }
  Bytes p(block_at(next), 0);
  PutBytes(p, 0, o.magic, 4);
  Be32At(p, 0x340, kHeader);
  Be32At(p, 0x344, o.content_type);
  Be32At(p, 0x348, 2);
  Be32At(p, 0x354, o.media);
  Be32At(p, 0x358, o.version);
  Be32At(p, 0x35C, o.base_version);
  Be32At(p, 0x360, o.title);
  p[0x379] = 0x24;
  p[0x37B] = 1;
  PutLe16(p, 0x37C, 1);
  for (size_t i = 0; i < 20; ++i) {
    p[0x32C + i] = uint8_t(0xA0 + i);
  }
  const char display[] = "Synthetic Update";
  for (size_t i = 0; display[i]; ++i) {
    p[0x411 + i * 2 + 1] = uint8_t(display[i]);
  }
  for (size_t i = 0; i < files.size(); ++i) {
    const auto& [name, data] = files[i];
    const size_t e = block_at(0) + i * 0x40;
    PutBytes(p, e, name.data(), name.size());
    p[e + 0x28] = uint8_t(name.size() | 0x40);
    p[e + 0x2F] = uint8_t(starts[i]);
    Be16At(p, e + 0x32, 0xFFFF);
    Be32At(p, e + 0x34, uint32_t(data.size()));
    PutBytes(p, block_at(starts[i]), data.data(), data.size());
  }
  return p;
}

// ---- Running a diagnosis ----

DiagnosticsContext Context() {
  DiagnosticsContext context;
  context.port_version = "0.13.0-test";
  return context;
}

BuildDiagnosis Diagnose(const fs::path& source, const GameDescriptor& game, const DiagnosticsContext& context = Context()) {
  return DiagnoseSource(source, context, game);
}

void CheckReportShape(const BuildDiagnosis& d, const fs::path& sandbox) {
  static const char* kSections[] = {
      "[REPORT SCHEMA]",     "[PORT VERSION]",          "[HOST PLATFORM]",        "[SOURCE FORMAT]",
      "[TITLE IDENTITY]",    "[EXECUTION ID]",          "[PACKAGE METADATA]",     "[XEX METADATA]",
      "[PE SECTIONS]",       "[IMPORT LIBRARIES]",      "[IMPORT ORDINALS]",      "[MODULE INVENTORY]",
      "[REQUIRED FILES]",    "[CONTENT CLASSIFICATION]", "[TITLE UPDATE COMPATIBILITY]", "[BUILD FINGERPRINTS]",
      "[LOCATOR RESULTS]",   "[FEATURE COMPATIBILITY]", "[INSTALL DECISION]",     "[ERRORS AND LIMITATIONS]"};
  CHECK(!d.lines.empty() && d.lines.front() == kDiagnosticsBegin && d.lines.back() == kDiagnosticsEnd);
  for (const char* section : kSections) {
    if (!Contains(d.lines, section)) {
      std::printf("  missing section %s\n", section);
      CHECK(false);
    }
  }
  CHECK(Contains(d.lines, std::string("schema: ") + kDiagnosticsSchema));
  CHECK(d.lines.size() <= kMaxReportLines);
  size_t bytes = 0;
  const std::string native = isolation::Utf8(sandbox);
  std::string generic = native;
  std::replace(generic.begin(), generic.end(), '\\', '/');
  for (const std::string& line : d.lines) {
    bytes += line.size() + 1;
    CHECK(line.size() <= 403);
    if (line.find(native) != std::string::npos || line.find(generic) != std::string::npos) {
      std::printf("  private path in: %s\n", line.c_str());
      CHECK(false);
    }
  }
  CHECK(bytes <= kMaxReportBytes);
}

const locators::Result* LocatorNamed(const std::vector<locators::Result>& results, const std::string& name) {
  for (const locators::Result& r : results) {
    if (r.spec && r.spec->name == name) {
      return &r;
    }
  }
  return nullptr;
}

bool AllLocators(const std::vector<locators::Result>& results, locators::Status status) {
  return results.size() == locators::ProductionSpecs().size() &&
         std::all_of(results.begin(), results.end(), [&](const locators::Result& r) { return r.status == status; });
}

// ---- Formats, identity and classification ----

void TestSupportedSources() {
  std::printf("Supported disc image and extracted folder\n");
  const fs::path dir = NewCase("im2ibd_supported");
  uint32_t xdbf = 0;
  const Bytes xex = BuildXex(SupportedImage(&xdbf));
  const GameDescriptor game = DescriptorFor(xex);
  const fs::path iso = WriteDisc(dir, Disc(xex));
  const auto before = TreeDigest(iso);

  const BuildDiagnosis d = Diagnose(iso, game);
  CHECK(d.format == SourceFormat::kXdvdfsImage);
  CHECK(d.format_class == FormatClass::kSupportedInstall);
  CHECK(d.build == BuildClass::kSupportedBuild);
  CHECK(d.install_allowed && d.status == InstallStatus::kOk);
  CHECK(d.execution && d.execution->title_id == kTitle && d.execution->media_id == kMedia);
  CHECK(d.xex_sha256 == ToHex(game.xex_sha256));
  CHECK(AllLocators(d.locators, locators::Status::kExactMatch));
  CHECK(d.identity.find("Title ID 53450836") != std::string::npos);
  CHECK(d.identity.find("Media ID 2DF670B9") != std::string::npos);
  CHECK(d.identity.find("Version 0.0.0.1") != std::string::npos);
  CHECK(d.identity.find(ToHex(game.xex_sha256)) != std::string::npos);
  CHECK(Contains(d.lines, "title name: Synthetic Iron"));
  CHECK(Contains(d.lines, "import ordinals: differs"));  // a synthetic import set
  CHECK(Contains(d.lines, "xam.xex: 2 distinct ordinals"));
  CHECK(Contains(d.lines, "decision: INSTALL"));
  CHECK(Contains(d.lines, "present: 3 of 3"));
  CHECK(Contains(d.lines, "Experimental frame rate: available on the approved build"));
  CheckReportShape(d, dir);
  CHECK(TreeDigest(iso) == before);

  const fs::path program = dir / "program";
  fs::create_directories(program);
  const InstallResult installed = ImportGame(iso, program / "game", {}, Context(), game);
  CHECK_STATUS(installed.status, InstallStatus::kOk);
  CHECK(!installed.diagnostics.empty() && installed.identity == d.identity);
  CHECK(CheckGameFiles(program / "game", game).state == GameFiles::kReady);
  CHECK(TreeDigest(iso) == before);

  const fs::path folder = dir / "extracted";
  WriteFolder(folder, Disc(xex));
  const BuildDiagnosis f = Diagnose(folder, game);
  CHECK(f.format == SourceFormat::kExtractedFolder && f.build == BuildClass::kSupportedBuild && f.install_allowed);
  CHECK(Contains(f.lines, "default.xex") || Contains(f.lines, "Default.xex"));
  CheckReportShape(f, dir);
}

void TestUnknownBuilds() {
  std::printf("Unknown builds, other discs and other titles\n");
  const fs::path dir = NewCase("im2ibd_unknown");
  const Bytes supported = BuildXex(SupportedImage());
  const GameDescriptor game = DescriptorFor(supported);

  // An installed game that must survive every refused import.
  const fs::path program = dir / "program";
  fs::create_directories(program);
  const fs::path good = WriteDisc(dir / "good", Disc(supported));
  CHECK_STATUS(ImportGame(good, program / "game", {}, Context(), game).status, InstallStatus::kOk);
  const auto installed = TreeDigest(program / "game");

  struct Case {
    const char* name;
    XexOptions options;
    BuildClass build;
    InstallStatus status;
  };
  XexOptions newer;
  newer.version = 0x00000002;
  XexOptions other_media;
  other_media.media = 0x11223344;
  XexOptions other_title;
  other_title.title = 0x4D530001;
  const Case cases[] = {
      {"same title and disc", newer, BuildClass::kUnknownBuildSameTitle, InstallStatus::kUnsupportedBuild},
      {"other disc", other_media, BuildClass::kKnownTitleDifferentMedia, InstallStatus::kUnsupportedBuild},
      {"other title", other_title, BuildClass::kWrongTitle, InstallStatus::kWrongTitle},
  };
  int index = 0;
  for (const Case& c : cases) {
    const Bytes xex = BuildXex(SupportedImage(), c.options);
    const fs::path iso = WriteDisc(dir / ("case" + std::to_string(++index)), Disc(xex));
    const auto source = TreeDigest(iso);
    const BuildDiagnosis d = Diagnose(iso, game);
    if (d.build != c.build) {
      std::printf("  %s: %s\n", c.name, BuildClassName(d.build));
    }
    CHECK(d.build == c.build);
    CHECK(d.status == c.status && !d.install_allowed);
    CHECK(d.identity.find(ToHex(Digest(xex))) != std::string::npos);
    CHECK(Contains(d.lines, "decision: BLOCKED"));
    CheckReportShape(d, dir);
    if (c.build == BuildClass::kWrongTitle) {
      CHECK(d.locators.empty() && Contains(d.lines, "not run: a different title"));
    } else {
      CHECK(AllLocators(d.locators, locators::Status::kExactMatch));
      CHECK(Contains(d.lines, "blocked: only the approved build runs"));
    }
    const InstallResult result = ImportGame(iso, program / "game", {}, Context(), game);
    CHECK_STATUS(result.status, c.status);
    CHECK(!result.diagnostics.empty() && !result.identity.empty());
    CHECK(TreeDigest(program / "game") == installed);
    CHECK(TreeDigest(iso) == source);
    CHECK(!fs::exists(program / "game-install-temp") && !fs::exists(program / "game-install-backup"));
  }

  // The Play gate: a folder holding an unknown executable is never ready.
  const fs::path unknown = dir / "unknown-game";
  WriteFolder(unknown, Disc(BuildXex(SupportedImage(), newer)));
  CHECK(CheckGameFiles(unknown, game).state == GameFiles::kUnsupported);
  CHECK(CheckGameFiles(program / "game", game).state == GameFiles::kReady);

  const InstallMessage message = DescribeInstall(InstallStatus::kUnsupportedBuild);
  CHECK(message.title == "Iron Man 2 version not supported yet");
  CHECK(message.text.find("installed game was not changed") != std::string::npos);
  CHECK(message.text.find("Bug Report") != std::string::npos);
  CHECK(!DescribeInstall(InstallStatus::kUnsupportedContent).text.empty());
}

void TestIncompleteAndInvalidMedia() {
  std::printf("Missing modules, truncated, unknown and empty sources\n");
  const fs::path dir = NewCase("im2ibd_invalid");
  const Bytes xex = BuildXex(SupportedImage());
  const GameDescriptor game = DescriptorFor(xex);

  const BuildDiagnosis missing = Diagnose(WriteDisc(dir / "missing", Disc(xex, false)), game);
  CHECK(missing.build == BuildClass::kMissingRequiredModule && missing.status == InstallStatus::kIncomplete);
  CHECK(Contains(missing.lines, "missing data/a.bin") && Contains(missing.lines, "present: 2 of 3"));

  const BuiltImage built = BuildImage(Disc(xex));
  ImageOptions cut;
  cut.cut = built.bytes.size() - 33 * kSector;
  const BuildDiagnosis truncated = Diagnose(WriteDisc(dir / "truncated", Disc(xex), cut), game);
  CHECK(truncated.format == SourceFormat::kXdvdfsImage && truncated.format_class == FormatClass::kInvalidPackage);
  CHECK(truncated.build == BuildClass::kInvalidMedia && truncated.status == InstallStatus::kIncomplete);
  CheckReportShape(truncated, dir);

  const fs::path random = dir / "random.bin";
  WriteBytes(random, Pattern(200000, 11));
  const BuildDiagnosis unknown = Diagnose(random, game);
  CHECK(unknown.format == SourceFormat::kUnknown && unknown.format_class == FormatClass::kUnrecognized);
  CHECK(unknown.status == InstallStatus::kNotAnInstallSource && !unknown.install_allowed);
  CheckReportShape(unknown, dir);

  const fs::path empty = dir / "empty.iso";
  WriteBytes(empty, {});
  CHECK(!Diagnose(empty, game).install_allowed);
  CHECK(Diagnose(dir / "absent.iso", game).status == InstallStatus::kNoSource);
  CHECK(Diagnose({}, game).status == InstallStatus::kNoSource);

  const fs::path no_xex = dir / "no-xex";
  WriteFolder(no_xex, {MakeFile("readme.txt", Pattern(10, 1))});
  const BuildDiagnosis folder = Diagnose(no_xex, game);
  CHECK(folder.status == InstallStatus::kNotAnInstallSource && folder.build == BuildClass::kInvalidMedia);

  // A header cut short, and an executable whose header claims more than the file holds.
  const fs::path short_xex = dir / "short.xex";
  WriteBytes(short_xex, Bytes(xex.begin(), xex.begin() + 0x600));
  const BuildDiagnosis cut_header = Diagnose(short_xex, game);
  CHECK(cut_header.format == SourceFormat::kXexFile && cut_header.build == BuildClass::kInvalidMedia);
  CHECK(cut_header.format_class == FormatClass::kInvalidPackage);
  CheckReportShape(cut_header, dir);
}

void TestExecutablesAndPackages() {
  std::printf("Lone XEX, XEXP and STFS packages\n");
  const fs::path dir = NewCase("im2ibd_packages");
  const Bytes xex = BuildXex(SupportedImage());
  const GameDescriptor game = DescriptorFor(xex);

  const fs::path lone = dir / "default.xex";
  WriteBytes(lone, xex);
  const BuildDiagnosis l = Diagnose(lone, game);
  CHECK(l.format == SourceFormat::kXexFile && l.format_class == FormatClass::kUnsupportedInstall);
  CHECK(l.build == BuildClass::kUnsupportedContent && l.status == InstallStatus::kUnsupportedContent);
  CHECK(Contains(l.lines, "executable alone: SUPPORTED_BUILD"));
  CHECK(AllLocators(l.locators, locators::Status::kExactMatch));
  CheckReportShape(l, dir);

  XexOptions patch;
  patch.patch = true;
  patch.version = 0x00000002;
  const Bytes xexp = BuildXex({}, patch);
  const fs::path update = dir / "default.xexp";
  WriteBytes(update, xexp);
  const BuildDiagnosis u = Diagnose(update, game);
  CHECK(u.format == SourceFormat::kXexpFile && u.build == BuildClass::kIncompatibleTitleUpdate);
  CHECK(u.status == InstallStatus::kUnsupportedContent && u.title_update_present);
  CHECK(Contains(u.lines, "targets the supported build: yes"));
  CHECK(Contains(u.lines, "decision: not applied; this port supports no Title Update"));
  CHECK(Contains(u.lines, "delta patch: target 0.0.0.2, source 0.0.0.1"));
  CheckReportShape(u, dir);

  XexOptions other_base = patch;
  other_base.delta_source = 0x00000005;
  WriteBytes(dir / "other.xexp", BuildXex({}, other_base));
  CHECK(Contains(Diagnose(dir / "other.xexp", game).lines, "targets the supported build: no"));

  // A Title Update package, DLC, a package of another title and a damaged package.
  const fs::path tu = dir / "tu.live";
  WriteBytes(tu, BuildPackage({}, {{"default.xexp", xexp}}));
  const BuildDiagnosis t = Diagnose(tu, game);
  CHECK(t.format == SourceFormat::kStfsLive && t.build == BuildClass::kIncompatibleTitleUpdate);
  CHECK(t.status == InstallStatus::kUnsupportedContent && !t.install_allowed);
  CHECK(Contains(t.lines, "content type: title update"));
  CHECK(Contains(t.lines, "display name: Synthetic Update"));
  CHECK(Contains(t.lines, "default.xexp"));
  CheckReportShape(t, dir);

  PackageOptions dlc;
  dlc.magic = "CON ";
  dlc.content_type = stfs::kContentMarketplace;
  const fs::path content = dir / "dlc.con";
  WriteBytes(content, BuildPackage(dlc, {{"suit.pkg", Pattern(5000, 3)}}));
  const BuildDiagnosis c = Diagnose(content, game);
  CHECK(c.format == SourceFormat::kStfsCon && c.build == BuildClass::kUnsupportedContent);
  CHECK(c.status == InstallStatus::kUnsupportedContent && !c.title_update_present);
  CHECK(c.identity.find("Title ID 53450836") != std::string::npos);

  PackageOptions foreign;
  foreign.magic = "PIRS";
  foreign.content_type = stfs::kContentMarketplace;
  foreign.title = 0x4D530001;
  const fs::path pirs = dir / "other.pirs";
  WriteBytes(pirs, BuildPackage(foreign, {{"x.bin", Pattern(10, 4)}}));
  const BuildDiagnosis p = Diagnose(pirs, game);
  CHECK(p.format == SourceFormat::kStfsPirs && p.build == BuildClass::kWrongTitle);
  CHECK(p.status == InstallStatus::kWrongTitle);

  Bytes damaged = BuildPackage({}, {{"default.xexp", xexp}});
  damaged.resize(0x300);
  const fs::path cut = dir / "cut.live";
  WriteBytes(cut, damaged);
  const BuildDiagnosis d = Diagnose(cut, game);
  CHECK(d.format_class == FormatClass::kInvalidPackage && d.status == InstallStatus::kIncomplete);
  CheckReportShape(d, dir);

  // A Title Update left in an extracted folder is recognized, never installed.
  const fs::path folder = dir / "tu-folder";
  WriteBytes(folder / "default.xexp", xexp);
  const BuildDiagnosis tf = Diagnose(folder, game);
  CHECK(tf.build == BuildClass::kIncompatibleTitleUpdate && !tf.install_allowed);
}

void TestEncodings() {
  std::printf("Image encodings\n");
  const fs::path dir = NewCase("im2ibd_encodings");
  PeImage small(kSmallImage);
  const Bytes image = small.Finish();

  XexOptions plain;
  plain.compression = 0;
  const Bytes uncompressed = BuildXex(image, plain);
  WriteBytes(dir / "plain.xex", uncompressed);
  const BuildDiagnosis a = Diagnose(dir / "plain.xex", DescriptorFor(uncompressed));
  CHECK(Contains(a.lines, "key: none") && Contains(a.lines, ".text: va 0x00001000"));
  CHECK(Contains(a.lines, "executable alone: SUPPORTED_BUILD"));
  // The supported addresses are not in a 64 KiB image: nothing to find, nothing claimed.
  CHECK(AllLocators(a.locators, locators::Status::kMissing));

  XexOptions encrypted;
  encrypted.encryption = 1;
  const Bytes aes = BuildXex(image, encrypted);
  WriteBytes(dir / "aes.xex", aes);
  const BuildDiagnosis b = Diagnose(dir / "aes.xex", DescriptorFor(aes));
  CHECK(Contains(b.lines, "key: development"));
  CHECK(Contains(b.lines, "encryption: normal (AES)"));
  CHECK(!Contains(b.lines, "image: not decoded"));

  XexOptions lzx;
  lzx.compression = 2;
  const Bytes packed = BuildXex(image, lzx);
  WriteBytes(dir / "lzx.xex", packed);
  const BuildDiagnosis c = Diagnose(dir / "lzx.xex", DescriptorFor(packed));
  CHECK(Contains(c.lines, "image: not decoded: LZX-compressed images need ReXGlue's decoder"));
  CHECK(Contains(c.lines, "limitation: LZX-compressed and delta images are not decoded"));
  CHECK(c.locators.empty() && Contains(c.lines, "not run: the image was not decoded"));
  CHECK(Contains(c.lines, "executable alone: SUPPORTED_BUILD"));  // the SHA-256 alone decides

  // With the runtime's decoder, as the launcher passes it, the block chain is followed and the image read.
  DiagnosticsContext with_lzx = Context();
  with_lzx.lzx = &StoredLzx;
  const BuildDiagnosis d = Diagnose(dir / "lzx.xex", DescriptorFor(packed), with_lzx);
  CHECK(!Contains(d.lines, "image: not decoded") && Contains(d.lines, "key: none"));
  CHECK(Contains(d.lines, ".text: va 0x00001000") && Contains(d.lines, "compression: normal (LZX)"));
  CHECK(Contains(d.lines, "limitation: delta images are not decoded"));
  CHECK(!Contains(d.lines, "limitation: LZX"));
  CHECK(AllLocators(d.locators, locators::Status::kMissing));

  XexOptions lzx_aes = lzx;
  lzx_aes.encryption = 1;
  const Bytes sealed = BuildXex(image, lzx_aes);
  WriteBytes(dir / "lzx-aes.xex", sealed);
  const BuildDiagnosis e = Diagnose(dir / "lzx-aes.xex", DescriptorFor(sealed), with_lzx);
  CHECK(Contains(e.lines, "key: development") && Contains(e.lines, ".text: va 0x00001000"));

  const auto decode = [&](const Bytes& xex, xex::LzxDecompress decoder, const xex::Cancelled& cancelled = {}) {
    const xex::Reader read = [&](uint64_t offset, void* out, size_t length) {
      if (offset > xex.size() || length > xex.size() - offset) {
        return false;
      }
      std::memcpy(out, xex.data() + offset, length);
      return true;
    };
    return xex::DecodeImage(xex::ParseHeader(xex.size(), read), read, cancelled, decoder);
  };
  CHECK(decode(packed, &StoredLzx).ok && decode(sealed, &StoredLzx).ok);

  // The SDK's own decoder on a real LZX stream: the decoded image is the original, and damage is refused.
  XexOptions real = lzx;
  real.real_lzx = true;
  const Bytes real_packed = BuildXex(image, real);
  real.encryption = 1;
  const Bytes real_sealed = BuildXex(image, real);
  for (const Bytes* xex : {&real_packed, &real_sealed}) {
    const xex::Reader read = [&](uint64_t offset, void* out, size_t length) {
      if (offset > xex->size() || length > xex->size() - offset) {
        return false;
      }
      std::memcpy(out, xex->data() + offset, length);
      return true;
    };
    const xex::Image decoded =
        xex::DecodeImage(xex::ParseHeader(xex->size(), read), read, {}, &iron_man_2::SdkLzxDecompress);
    CHECK(decoded.ok && decoded.bytes == image);
  }
  WriteBytes(dir / "lzx-real.xex", real_packed);
  DiagnosticsContext sdk_lzx = Context();
  sdk_lzx.lzx = &iron_man_2::SdkLzxDecompress;
  const BuildDiagnosis real_diagnosis = Diagnose(dir / "lzx-real.xex", DescriptorFor(real_packed), sdk_lzx);
  CHECK(!Contains(real_diagnosis.lines, "image: not decoded") && Contains(real_diagnosis.lines, ".text: va 0x00001000"));
  CHECK(AllLocators(real_diagnosis.locators, locators::Status::kMissing));
  CHECK(decode(real_packed, &iron_man_2::SdkLzxDecompress, [] { return true; }).error == "cancelled");
  Bytes real_cut = real_packed;
  real_cut.resize(real_packed.size() - 0x100);
  CHECK(!decode(real_cut, &iron_man_2::SdkLzxDecompress).ok);
  Bytes real_bad = real_packed;
  real_bad[0x1000 + 24 + 2] = 0xFF;  // the first block header word: an invalid block type
  CHECK(!decode(real_bad, &iron_man_2::SdkLzxDecompress).ok);
  const size_t first_block = 0x1000;
  Bytes second = packed;
  second[first_block + 0x6000 + 100] ^= 0x01;  // inside the second of three-chunk blocks
  CHECK(decode(second, &StoredLzx).error == "an LZX block does not match its hash");
  Bytes first = packed;
  first[first_block + 100] ^= 0x01;
  CHECK(decode(first, &StoredLzx).error == "the decoded data is not a PE image (unknown key or damaged data)");
  Bytes window = packed;
  Be32At(window, 0x500 + 8, 0x9000);
  CHECK(decode(window, &StoredLzx).error == "invalid LZX window size 0x00009000");
  Bytes chain = packed;
  Be32At(chain, 0x500 + 12, uint32_t(packed.size()));
  CHECK(decode(chain, &StoredLzx).error == "an LZX block leaves the file");
  const xex::LzxDecompress failing = [](const void*, size_t, void*, size_t, uint32_t, void*, size_t) { return 7; };
  CHECK(decode(packed, failing).error == "the LZX data does not decompress (code 7)");
  CHECK(decode(packed, &StoredLzx, [] { return true; }).error == "cancelled");
  Bytes cut = packed;
  cut.resize(packed.size() - 0x100);
  CHECK(!decode(cut, &StoredLzx).ok);
}

void TestCaseCollisions() {
  std::printf("Names that differ only in letter case\n");
  const fs::path dir = NewCase("im2ibd_case");
  const Bytes xex = BuildXex(SupportedImage());
  const GameDescriptor game = DescriptorFor(xex);
  std::vector<Node> nodes = Disc(xex);
  nodes.push_back(MakeFile("README.TXT", Pattern(5, 5)));
  const BuildDiagnosis image = Diagnose(WriteDisc(dir, nodes), game);
  CHECK(image.format_class == FormatClass::kInvalidPackage && !image.install_allowed);
  CHECK(image.status == InstallStatus::kNotAnInstallSource);

  // Only a case-sensitive file system can hold both names; elsewhere the second write lands on the first file.
  const fs::path folder = dir / "folder";
  WriteFolder(folder, Disc(xex));
  WriteBytes(folder / "Data" / "A.BIN", Pattern(3000, 8));
  const bool distinct = fs::exists(folder / "Data" / "a.bin") && FileSha(folder / "Data" / "a.bin") != FileSha(folder / "Data" / "A.BIN");
  if (distinct) {
    const BuildDiagnosis f = Diagnose(folder, game);
    CHECK(f.status == InstallStatus::kNotAnInstallSource && !f.install_allowed);
    CHECK(Contains(f.lines, "letter case"));
  } else {
    std::printf("  folder case collision: the file system ignores case here\n");
  }
}

// ---- Locators ----

void TestLocators() {
  std::printf("Locators\n");
  const std::vector<locators::Spec>& specs = locators::ProductionSpecs();
  CHECK(specs.size() == 6);
  CHECK(locators::RelocationMask(0x4BFFF4F9) == 0xFC000003u);  // bl
  CHECK(locators::RelocationMask(0x41820010) == 0xFFFF0003u);  // beq
  CHECK(locators::RelocationMask(0x394BC96C) == 0xFFFF0000u);  // addi r10,r11
  CHECK(locators::RelocationMask(0x38210050) == 0xFFFFFFFFu);  // addi r1,r1
  CHECK(locators::RelocationMask(0x7D8802A6) == 0xFFFFFFFFu);  // mflr

  const auto locate = [&](PeImage& pe, const locators::Limits& limits = {}, const xex::Cancelled& cancel = {}) {
    xex::Image image;
    image.ok = true;
    image.base = kBase;
    image.bytes = pe.Finish();
    xex::Header header;
    const xex::Pe parsed = xex::ParsePe(image);
    CHECK(parsed.valid);
    const std::vector<locators::Range> ranges = locators::ExecutableRanges(header, parsed, kBase);
    return locators::Locate(image, ranges, specs, parsed.functions, limits, cancel);
  };
  const locators::Spec& flip = specs[0];
  const locators::Spec& movie = specs[1];

  {
    PeImage pe(kFullImage);
    for (const locators::Spec& spec : specs) {
      pe.Place(spec, spec.address);
    }
    const locators::Scan scan = locate(pe);
    CHECK(AllLocators(scan.results, locators::Status::kExactMatch));
    CHECK(!scan.cancelled && !scan.limited && scan.bytes_scanned > 0);
  }
  {
    PeImage pe(kFullImage);
    pe.Place(flip, flip.address + 0x10000);
    pe.Place(movie, movie.address);
    pe.Place(movie, movie.address + 0x20000);
    // A copy outside any .pdata function is not a function.
    for (const locators::Word& word : specs[2].words) {
      pe.Put(specs[2].address - 0x40000 + word.offset, word.value);
    }
    // Words that differ at the supported address, and nowhere else.
    pe.Put(specs[3].address, 0x60000000);
    pe.AddFunction(specs[3].address);
    const locators::Scan scan = locate(pe);
    const locators::Result* moved = LocatorNamed(scan.results, flip.name);
    CHECK(moved && moved->status == locators::Status::kUniqueCandidate && moved->candidates.size() == 1 &&
          moved->candidates[0].address == flip.address + 0x10000 && moved->candidates[0].extent == kFunctionBytes);
    const locators::Result* twice = LocatorNamed(scan.results, movie.name);
    CHECK(twice && twice->status == locators::Status::kAmbiguous && twice->count == 2);
    const locators::Result* loose = LocatorNamed(scan.results, specs[2].name);
    CHECK(loose && loose->status == locators::Status::kFingerprintMismatch && loose->rejected == 1);
    const locators::Result* changed = LocatorNamed(scan.results, specs[3].name);
    CHECK(changed && changed->status == locators::Status::kFingerprintMismatch);
  }
  {
    // A branch target that moved: only the masked words match.
    PeImage pe(kFullImage);
    pe.Place(specs[2], specs[2].address);
    const auto branch = std::find_if(specs[2].words.begin(), specs[2].words.end(),
                                     [](const locators::Word& w) { return w.mask != 0xFFFFFFFFu; });
    CHECK(branch != specs[2].words.end());
    if (branch != specs[2].words.end()) {
      pe.Put(specs[2].address + branch->offset, branch->value ^ 0x00000100u);
    }
    // Misaligned, too short for its .pdata extent, and outside the code.
    pe.Place(specs[3], specs[3].address + 2);
    pe.Place(specs[4], specs[4].address, 8);
    for (const locators::Word& word : specs[5].words) {
      pe.Put(kBase + pe.pdata() + 0x800 + word.offset, word.value);
    }
    const locators::Scan scan = locate(pe);
    CHECK(LocatorNamed(scan.results, specs[2].name)->status == locators::Status::kAbiUnverified);
    CHECK(LocatorNamed(scan.results, specs[3].name)->status == locators::Status::kFingerprintMismatch);
    const locators::Result* small = LocatorNamed(scan.results, specs[4].name);
    CHECK(small->status == locators::Status::kFingerprintMismatch && small->rejected == 1);
    CHECK(LocatorNamed(scan.results, specs[5].name)->status == locators::Status::kFingerprintMismatch);
  }
  {
    PeImage pe(kSmallImage);
    const locators::Scan scan = locate(pe);
    CHECK(AllLocators(scan.results, locators::Status::kMissing));
  }
  {
    PeImage pe(kFullImage);
    locators::Limits limits;
    limits.max_bytes = 4096;
    const locators::Scan limited = locate(pe, limits);
    CHECK(limited.limited && AllLocators(limited.results, locators::Status::kNotAnalyzable));
    limits = {};
    limits.max_specs = 2;
    CHECK(AllLocators(locate(pe, limits).results, locators::Status::kNotAnalyzable));
    PeImage again(kFullImage);
    const locators::Scan cancelled = locate(again, {}, [] { return true; });
    CHECK(cancelled.cancelled && AllLocators(cancelled.results, locators::Status::kNotAnalyzable));
  }
  {
    xex::Image none;
    const locators::Scan scan = locators::Locate(none, {}, specs, {});
    CHECK(AllLocators(scan.results, locators::Status::kNotAnalyzable));
  }
}

// ---- The transactional import ----

struct Install {
  fs::path dir;
  fs::path program;
  fs::path game_dir;
  fs::path iso;
  GameDescriptor game;
  std::map<std::string, std::string> installed;
  std::map<std::string, std::string> source;
};

Install InstalledGame(const char* tag) {
  Install s;
  s.dir = NewCase(tag);
  s.program = s.dir / "program";
  s.game_dir = s.program / "game";
  fs::create_directories(s.program);
  const Bytes old = BuildXex(SupportedImage());
  s.game = DescriptorFor(old);
  CHECK_STATUS(ImportGame(WriteDisc(s.dir / "old", Disc(old)), s.game_dir, {}, Context(), s.game).status,
               InstallStatus::kOk);
  s.installed = TreeDigest(s.game_dir);
  s.iso = WriteDisc(s.dir / "new", Disc(old));
  s.source = TreeDigest(s.iso);
  return s;
}

void CheckUntouched(const Install& s) {
  CHECK(TreeDigest(s.game_dir) == s.installed);
  CHECK(TreeDigest(s.iso) == s.source);
  CHECK(!fs::exists(s.program / "game-install-temp") && !fs::exists(s.program / "game-install-backup"));
  CHECK(CheckGameFiles(s.game_dir, s.game).state == GameFiles::kReady);
}

void TestInstallerFaults() {
  std::printf("Install faults keep the previous install\n");
  const struct {
    const char* name;
    CopyStep step;
  } steps[] = {{"read", CopyStep::kRead}, {"write", CopyStep::kWrite}, {"flush", CopyStep::kFlush}};
  for (const auto& fault : steps) {
    Install s = InstalledGame("im2ibd_fault");
    FileOps ops;
    ops.retry_delay = std::chrono::milliseconds(0);
    ops.fails = [&](CopyStep step, const fs::path& dest) { return step == fault.step && dest.filename() == "a.bin"; };
    const InstallResult r = ImportGame(s.iso, s.game_dir, {}, Context(), s.game, ops);
    if (r.status != InstallStatus::kIoError) {
      std::printf("  %s: %s\n", fault.name, r.detail.c_str());
    }
    CHECK_STATUS(r.status, InstallStatus::kIoError);
    CHECK(!r.diagnostics.empty());
    CheckUntouched(s);
  }
  {
    Install s = InstalledGame("im2ibd_rename");
    FileOps ops;
    ops.retry_delay = std::chrono::milliseconds(0);
    ops.rename = [](const fs::path& from, const fs::path& to, std::error_code& ec) {
      if (from.filename() == "game-install-temp") {
        ec = std::make_error_code(std::errc::permission_denied);
        return;
      }
      fs::rename(from, to, ec);
    };
    CHECK_STATUS(ImportGame(s.iso, s.game_dir, {}, Context(), s.game, ops).status, InstallStatus::kIoError);
    CheckUntouched(s);
  }
  {
    // The copy changes after it was written: verification refuses it.
    Install s = InstalledGame("im2ibd_verify");
    FileOps ops;
    ops.flush = [](const fs::path& path) {
      if (path.filename() == "a.bin") {
        std::ofstream(path, std::ios::binary | std::ios::app) << 'x';
      }
      return true;
    };
    const InstallResult r = ImportGame(s.iso, s.game_dir, {}, Context(), s.game, ops);
    CHECK(!r.ok() && r.status == InstallStatus::kIncomplete);
    CheckUntouched(s);
  }
  {
    Install s = InstalledGame("im2ibd_cancel");
    InstallHooks hooks;
    std::vector<std::string> phases;
    hooks.progress = [&](const InstallProgress& p) {
      phases.push_back(p.phase);
      return false;
    };
    CHECK_STATUS(ImportGame(s.iso, s.game_dir, hooks, Context(), s.game).status, InstallStatus::kCancelled);
    CHECK(!phases.empty() && phases.front() == "Checking the selected game files");
    CheckUntouched(s);

    DiagnosticsContext context = Context();
    context.cancelled = [] { return true; };
    CHECK_STATUS(ImportGame(s.iso, s.game_dir, {}, context, s.game).status, InstallStatus::kCancelled);
    // Cancelled once the diagnosis is running: the report still ends, and nothing is installed.
    int calls = 0;
    context.cancelled = [&] { return ++calls > 3; };
    const BuildDiagnosis d = DiagnoseSource(s.iso, context, s.game);
    CHECK(d.cancelled && d.status == InstallStatus::kCancelled && !d.install_allowed);
    CHECK(!d.lines.empty() && d.lines.back() == kDiagnosticsEnd);
    CheckUntouched(s);
  }
}

void TestUpdaterLock() {
  std::printf("The installer and the updater exclude each other\n");
  Install s = InstalledGame("im2ibd_lock");
  const fs::path parent = fs::canonical(s.program);

  // The updater holds its lock: the import is refused before anything is staged.
  {
    std::promise<void> taken;
    std::promise<void> release;
    std::atomic<bool> held{false};
    std::thread updater([&] {
      trg::update::UpdateInstallLock lock(parent);
      held = lock.held();
      taken.set_value();
      release.get_future().wait();
    });
    taken.get_future().wait();
    CHECK(held);
    CHECK_STATUS(ImportGame(s.iso, s.game_dir, {}, Context(), s.game).status, InstallStatus::kBusy);
    release.set_value();
    updater.join();
    CheckUntouched(s);
  }

  // The installer is copying: the updater cannot take its lock.
  {
    std::atomic<int> tried{0};
    std::atomic<bool> updater_held{true};
    InstallHooks hooks;
    hooks.progress = [&](const InstallProgress& p) {
      if (p.phase == "Copying the game files" && tried == 0) {
        ++tried;
        std::thread([&] { updater_held = trg::update::UpdateInstallLock(parent).held(); }).join();
      }
      return true;
    };
    CHECK_STATUS(ImportGame(s.iso, s.game_dir, hooks, Context(), s.game).status, InstallStatus::kOk);
    CHECK(tried == 1 && !updater_held);
    std::thread([&] { updater_held = trg::update::UpdateInstallLock(parent).held(); }).join();
    CHECK(updater_held);
  }
}

// ---- The report ----

void TestReportLimits() {
  std::printf("Report limits and privacy\n");
  const fs::path dir = NewCase("im2ibd_report");
  const Bytes xex = BuildXex(SupportedImage());
  const GameDescriptor game = DescriptorFor(xex);
  const fs::path folder = dir / "A folder with a long private name";
  std::vector<Node> nodes = Disc(xex);
  std::vector<Node> modules;
  for (int i = 0; i < 100; ++i) {
    modules.push_back(MakeFile("module" + std::to_string(i) + ".xex", Pattern(64, uint32_t(i))));
  }
  nodes.push_back(MakeDir("Modules", modules));
  WriteFolder(folder, nodes);
  const BuildDiagnosis d = Diagnose(folder, game);
  CheckReportShape(d, dir);
  CHECK(Contains(d.lines, "more not listed"));
  CHECK(d.build == BuildClass::kSupportedBuild);

  DiagnosticsContext context = Context();
  context.port_version = std::string(5000, 'v');
  context.host_platform = "Test platform";
  const BuildDiagnosis big = Diagnose(folder, game, context);
  CheckReportShape(big, dir);
  CHECK(Contains(big.lines, "host: Test platform"));
  CHECK(!Contains(big.lines, std::string(500, 'v')));

  // The full SHA-256, never a shortened one, and no key material.
  CHECK(Contains(d.lines, "sha256: " + ToHex(game.xex_sha256)));
  CHECK(!Contains(d.lines, "20B185A59D28FDC340583FBB0896BF91"));

  // The launcher logs each line with this prefix, which Detailed logging off still keeps.
  for (const std::string& line : d.lines) {
    CHECK(KeepWithoutDetailedLogging(LogSeverity::kInfo, "Build diagnostics: " + line));
  }
}

// ---- The real executable, read only ----

void TestRealExecutable() {
  std::printf("Supported executable from the local media (read only)\n");
  const fs::path xex = isolation::RepoRoot() / "game" / "xex" / "default.xex";
  std::error_code ec;
  if (!fs::is_regular_file(xex, ec) || fs::file_size(xex, ec) != manifest::kXexSize) {
    std::printf("  not present: skipped\n");
    return;
  }
  const auto written = fs::last_write_time(xex, ec);
  const BuildDiagnosis d = DiagnoseSource(xex, Context());
  if (d.xex_sha256 != ToHex(manifest::kXexSha256)) {
    std::printf("  a different executable: skipped\n");
    return;
  }
  CHECK(d.format == SourceFormat::kXexFile && d.build == BuildClass::kUnsupportedContent);
  CHECK(Contains(d.lines, "executable alone: SUPPORTED_BUILD"));
  // The render target fingerprint is three words that two other functions share: never a unique locator.
  CHECK(d.locators.size() == locators::ProductionSpecs().size());
  for (const locators::Result& r : d.locators) {
    const bool shared = r.spec->name == "render target";
    const bool expected = shared ? r.status == locators::Status::kAmbiguous && r.count == 3 &&
                                       std::any_of(r.candidates.begin(), r.candidates.end(),
                                                   [&](const locators::Candidate& c) {
                                                     return c.exact && c.address == r.spec->address;
                                                   })
                                 : r.status == locators::Status::kExactMatch;
    if (!expected) {
      std::printf("  %s: %s %s\n", r.spec->name.c_str(), locators::StatusName(r.status), r.reason.c_str());
    }
    CHECK(expected);
  }
  CHECK(Contains(d.lines, "import libraries: same"));
  CHECK(Contains(d.lines, "import ordinals: same"));
  CHECK(Contains(d.lines, "pe timestamp: same") && Contains(d.lines, "image size: same"));
  CHECK(Contains(d.lines, "code .text sha256 " + std::string(manifest::kCodeSections[0].sha256) + ": same"));
  CHECK(Contains(d.lines, "code PSFD00 sha256 " + std::string(manifest::kCodeSections[1].sha256) + ": same"));
  CHECK(Contains(d.lines, "title name: "));
  CHECK(fs::last_write_time(xex, ec) == written);
}

}  // namespace

int main() {
  isolation::TestSandbox sandbox;
  g_sandbox = &sandbox;
  TestSupportedSources();
  TestUnknownBuilds();
  TestIncompleteAndInvalidMedia();
  TestExecutablesAndPackages();
  TestEncodings();
  TestCaseCollisions();
  TestLocators();
  TestInstallerFaults();
  TestUpdaterLock();
  TestReportLimits();
  TestRealExecutable();
  if (!sandbox.CleanupAll()) {
    std::printf("FAIL: a temporary test directory could not be removed\n");
    return 1;
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
