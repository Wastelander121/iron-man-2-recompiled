#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

#include "game_files.h"
#include "sha256.h"
#include "xdvdfs.h"

namespace fs = std::filesystem;
using namespace iron_man_2;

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

#define CHECK_INSTALL(expression, expected)                                                            \
  do {                                                                                                 \
    ++g_checks;                                                                                        \
    const InstallResult result_ = (expression);                                                        \
    if (result_.status != (expected)) {                                                                \
      ++g_failures;                                                                                    \
      std::printf("  FAIL %s:%d  status %d, wanted %d (%s)\n", __FILE__, __LINE__, int(result_.status), \
                  int(expected), result_.detail.c_str());                                              \
    }                                                                                                  \
  } while (0)

#define CHECK_IMAGE(expression, expected)                                                              \
  do {                                                                                                 \
    ++g_checks;                                                                                        \
    const xdvdfs::Result result_ = (expression);                                                       \
    if (result_.status != (expected)) {                                                                \
      ++g_failures;                                                                                    \
      std::printf("  FAIL %s:%d  image status %d, wanted %d (%s)\n", __FILE__, __LINE__,               \
                  int(result_.status), int(expected), result_.detail.c_str());                         \
    }                                                                                                  \
  } while (0)

void Section(const char* name) {
  std::printf("%s\n", name);
}

using Bytes = std::vector<uint8_t>;
using std::chrono::milliseconds;

// ---- Files and folders ----

void WriteFile(const fs::path& path, const Bytes& data) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

Bytes ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

Bytes Pattern(size_t size, uint32_t seed) {
  Bytes data(size);
  uint32_t x = seed * 2654435761u + 1;
  for (uint8_t& b : data) {
    x = x * 1664525u + 1013904223u;
    b = uint8_t(x >> 24);
  }
  return data;
}

Bytes Text(const char* text) {
  return Bytes(text, text + std::strlen(text));
}

fs::path g_scratch_base;

void RemoveScratch(const fs::path& path) {
  std::error_code ec;
  const auto resolved = fs::canonical(path, ec);
  if (ec || resolved != path || !content_fs::IsInside(g_scratch_base.parent_path(), resolved) ||
      !content_fs::IsSameOrInside(g_scratch_base, resolved) || content_fs::ContainsLink(resolved)) {
    std::fprintf(stderr, "Unsafe test cleanup refused.\n");
    std::abort();
  }
  fs::remove_all(resolved, ec);
  if (ec) {
    std::fprintf(stderr, "Test cleanup failed.\n");
    std::abort();
  }
}

class Scratch {
 public:
  explicit Scratch(const fs::path& base) {
    static int counter = 0;
    path_ = base / ("case" + std::to_string(++counter));
    if (!fs::create_directory(path_)) {
      throw std::runtime_error("could not create an isolated test case");
    }
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  ~Scratch() { RemoveScratch(path_); }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

std::set<std::string> Listing(const fs::path& root) {
  std::set<std::string> out;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    out.insert(it->path().lexically_relative(root).generic_string());
  }
  return out;
}

#if defined(_WIN32)
void MarkSparse(const fs::path& path) {
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD returned = 0;
  DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
  CloseHandle(file);
}
#endif

// ---- Synthetic XDVDFS images ----

struct Node {
  std::string name;
  bool dir = false;
  Bytes data;
  std::vector<Node> children;
};

Node MakeFile(std::string name, Bytes data) {
  return {std::move(name), false, std::move(data), {}};
}

Node MakeDir(std::string name, std::vector<Node> children = {}) {
  return {std::move(name), true, {}, std::move(children)};
}

enum class Shape { kBalanced, kRightChain, kLeftChain };

struct ImageOptions {
  uint64_t partition_offset = 0;
  Shape shape = Shape::kBalanced;
  size_t cut = 0;  // bytes dropped from the end of the image
  bool trailing_magic = true;
};

struct BuiltImage {
  Bytes bytes;  // from the start of the partition
  uint64_t partition_offset = 0;
  uint32_t root_sector = 0;
  std::map<std::string, size_t> entry_at;     // path -> offset of its entry within `bytes`
  std::map<std::string, uint32_t> sector_of;  // path -> first sector of a directory or file
};

constexpr uint32_t kSector = 2048;
constexpr size_t kNone = size_t(-1);
constexpr size_t kDescriptorAt = 32 * kSector;
constexpr size_t kRootFieldsAt = kDescriptorAt + 20;
constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";

void PutLe16(Bytes& b, size_t at, uint16_t v) {
  b[at] = uint8_t(v);
  b[at + 1] = uint8_t(v >> 8);
}

void PutLe32(Bytes& b, size_t at, uint32_t v) {
  PutLe16(b, at, uint16_t(v));
  PutLe16(b, at + 2, uint16_t(v >> 16));
}

std::string Lower(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = char(c - 'A' + 'a');
    }
  }
  return text;
}

struct Flat {
  const Node* node;
  std::string path;
  std::vector<size_t> children;
  uint32_t sector = 0;
  uint32_t size = 0;
};

size_t Flatten(const Node& node, const std::string& path, std::vector<Flat>& flat) {
  const size_t index = flat.size();
  flat.push_back({&node, path, {}, 0, 0});
  for (const Node& child : node.children) {
    const size_t child_index = Flatten(child, path.empty() ? child.name : path + "/" + child.name, flat);
    flat[index].children.push_back(child_index);
  }
  return index;
}

struct Linked {
  size_t flat_index;
  size_t left = kNone;
  size_t right = kNone;
};

size_t LinkBalanced(const std::vector<size_t>& sorted, size_t lo, size_t hi, std::vector<Linked>& out) {
  if (lo >= hi) {
    return kNone;
  }
  const size_t mid = lo + (hi - lo) / 2;
  const size_t at = out.size();
  out.push_back({sorted[mid]});
  const size_t left = LinkBalanced(sorted, lo, mid, out);
  const size_t right = LinkBalanced(sorted, mid + 1, hi, out);
  out[at].left = left;
  out[at].right = right;
  return at;
}

// The entries of one directory in storage order (the tree root first), linked as the shape asks.
std::vector<Linked> LinkDirectory(const std::vector<Flat>& flat, const Flat& dir, Shape shape) {
  std::vector<std::pair<std::string, size_t>> keyed;
  for (const size_t child : dir.children) {
    keyed.emplace_back(Lower(flat[child].node->name), child);
  }
  std::sort(keyed.begin(), keyed.end(), [&](const auto& a, const auto& b) {
    return a.first != b.first ? a.first < b.first : flat[a.second].node->name < flat[b.second].node->name;
  });
  std::vector<size_t> sorted;
  for (const auto& entry : keyed) {
    sorted.push_back(entry.second);
  }
  std::vector<Linked> out;
  switch (shape) {
    case Shape::kBalanced:
      LinkBalanced(sorted, 0, sorted.size(), out);
      break;
    case Shape::kRightChain:
      for (size_t i = 0; i < sorted.size(); ++i) {
        out.push_back({sorted[i], kNone, i + 1 < sorted.size() ? i + 1 : kNone});
      }
      break;
    case Shape::kLeftChain:
      for (size_t i = 0; i < sorted.size(); ++i) {
        out.push_back({sorted[sorted.size() - 1 - i], i + 1 < sorted.size() ? i + 1 : kNone, kNone});
      }
      break;
  }
  return out;
}

size_t EntryBytes(const std::string& name) {
  return (14 + name.size() + 3) & ~size_t(3);
}

// Entry offsets within a directory; an entry never straddles a sector.
std::vector<size_t> PlaceEntries(const std::vector<Flat>& flat, const std::vector<Linked>& linked, size_t& total) {
  std::vector<size_t> offsets;
  size_t at = 0;
  for (const Linked& item : linked) {
    const size_t bytes = EntryBytes(flat[item.flat_index].node->name);
    if (at % kSector + bytes > kSector) {
      at = (at + kSector - 1) / kSector * kSector;
    }
    offsets.push_back(at);
    at += bytes;
  }
  total = std::max<size_t>(kSector, (at + kSector - 1) / kSector * kSector);
  return offsets;
}

BuiltImage BuildImage(const std::vector<Node>& top, const ImageOptions& options = {}) {
  const Node root = MakeDir("", top);
  std::vector<Flat> flat;
  Flatten(root, "", flat);

  std::vector<std::vector<Linked>> links(flat.size());
  std::vector<std::vector<size_t>> offsets(flat.size());
  for (size_t i = 0; i < flat.size(); ++i) {
    if (flat[i].node->dir) {
      links[i] = LinkDirectory(flat, flat[i], options.shape);
      size_t total = 0;
      offsets[i] = PlaceEntries(flat, links[i], total);
      flat[i].size = uint32_t(total);
      if (total > 0x3FFFC) {
        std::printf("  test bug: directory '%s' is too large\n", flat[i].path.c_str());
        std::abort();
      }
    }
  }

  uint32_t next = 33;
  for (Flat& item : flat) {
    if (item.node->dir) {
      item.sector = next;
      next += item.size / kSector;
    }
  }
  for (Flat& item : flat) {
    if (!item.node->dir) {
      item.size = uint32_t(item.node->data.size());
      item.sector = item.size == 0 ? 0 : next;
      next += (item.size + kSector - 1) / kSector;
    }
  }

  BuiltImage image;
  image.partition_offset = options.partition_offset;
  image.root_sector = flat[0].sector;
  image.bytes.assign(size_t(next) * kSector, 0);
  std::memcpy(&image.bytes[kDescriptorAt], kMagic, 20);
  PutLe32(image.bytes, kRootFieldsAt, flat[0].sector);
  PutLe32(image.bytes, kRootFieldsAt + 4, flat[0].size);
  if (options.trailing_magic) {
    std::memcpy(&image.bytes[kDescriptorAt + 0x7EC], kMagic, 20);
  }

  for (size_t i = 0; i < flat.size(); ++i) {
    const Flat& item = flat[i];
    image.sector_of[item.path] = item.sector;
    if (!item.node->dir) {
      if (item.size > 0) {
        std::memcpy(&image.bytes[size_t(item.sector) * kSector], item.node->data.data(), item.size);
      }
      continue;
    }
    const size_t base = size_t(item.sector) * kSector;
    std::memset(&image.bytes[base], 0xFF, item.size);
    for (size_t k = 0; k < links[i].size(); ++k) {
      const Flat& entry = flat[links[i][k].flat_index];
      const size_t at = base + offsets[i][k];
      const auto child_offset = [&](size_t position) {
        return position == kNone ? uint16_t(0) : uint16_t(offsets[i][position] / 4);
      };
      PutLe16(image.bytes, at, child_offset(links[i][k].left));
      PutLe16(image.bytes, at + 2, child_offset(links[i][k].right));
      PutLe32(image.bytes, at + 4, entry.sector);
      PutLe32(image.bytes, at + 8, entry.size);
      image.bytes[at + 12] = entry.node->dir ? 0x10 : 0x20;
      image.bytes[at + 13] = uint8_t(entry.node->name.size());
      std::memcpy(&image.bytes[at + 14], entry.node->name.data(), entry.node->name.size());
      image.entry_at[entry.path] = at;
    }
  }
  image.bytes.resize(image.bytes.size() - std::min(options.cut, image.bytes.size()));
  return image;
}

void WriteImage(const fs::path& path, const BuiltImage& image) {
  fs::create_directories(path.parent_path());
  {
    std::ofstream create(path, std::ios::binary | std::ios::trunc);
  }
#if defined(_WIN32)
  if (image.partition_offset > 0) {
    MarkSparse(path);
  }
#endif
  std::error_code ec;
  fs::resize_file(path, image.partition_offset + image.bytes.size(), ec);
  std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
  out.seekp(std::streamoff(image.partition_offset));
  out.write(reinterpret_cast<const char*>(image.bytes.data()), std::streamsize(image.bytes.size()));
}

xdvdfs::Result OpenImage(const BuiltImage& built, xdvdfs::Image& image, const fs::path& dir) {
  const fs::path path = dir / "image.iso";
  WriteImage(path, built);
  return image.Open(path);
}

bool DataMatches(xdvdfs::Image& image, const std::string& path, const Bytes& expected) {
  const xdvdfs::File* file = image.Find(path);
  if (!file || file->size != expected.size() || !image.Contains(*file)) {
    return false;
  }
  Bytes data(expected.size());
  return image.ReadAt(file->offset, data.data(), data.size()) && data == expected;
}

// ---- The synthetic game ----

constexpr size_t kBigSize = (5u << 19) + 17;  // 2.5 MiB and a bit: three copy chunks
constexpr size_t kXexSize = 700;
const std::string kCopying = "Copying the game files";
const std::string kVerifying = "Verifying the copy";
const std::string kFinishing = "Finishing";

Bytes TestXex() {
  Bytes xex = Pattern(kXexSize, 1);
  std::memcpy(xex.data(), "XEX2", 4);
  const auto write = [&](size_t at, uint32_t value) {
    for (int byte = 0; byte < 4; ++byte) {
      xex[at + byte] = uint8_t(value >> (24 - 8 * byte));
    }
  };
  write(8, 64);
  write(20, 1);
  write(24, 0x40006);
  write(28, 32);
  write(32, 0x2DF670B9);
  write(44, 0x53450836);
  return xex;
}

std::vector<Node> GameTree(const Bytes& xex) {
  return {
      MakeFile("Default.xex", xex),
      MakeDir("AUDIO", {MakeFile("a.bin", Pattern(3000, 2)), MakeDir("Deep", {MakeFile("b.bin", Pattern(10, 3))})}),
      MakeDir("Local", {MakeDir("en-US", {MakeFile("Strings.str", Pattern(5000, 4))})}),
      MakeDir("Big", {MakeFile("big.bin", Pattern(kBigSize, 5))}),
      MakeFile("empty.txt", {}),
      MakeDir("$SystemUpdate", {MakeFile("su123", Pattern(4096, 6))}),
      MakeDir("Extra", {MakeFile("ignored.bin", Pattern(100, 7))}),
  };
}

GameDescriptor TinyGame(const Bytes& xex) {
  GameDescriptor game;
  game.xex_name = "default.xex";
  game.xex_size = xex.size();
  game.title_id = 0x53450836;
  game.media_id = 0x2DF670B9;
  Sha256 hash;
  hash.Update(xex.data(), xex.size());
  game.xex_sha256 = hash.Finish();
  game.required_files = {{"default.xex", xex.size()}, {"Audio/a.bin", 3000}, {"Audio/Deep/b.bin", 10},
                         {"Local/en-US/Strings.str", 5000}, {"Big/big.bin", kBigSize}, {"empty.txt", 0}};
  return game;
}

uint64_t TotalBytes(const GameDescriptor& game) {
  uint64_t total = 0;
  for (const GameDescriptor::File& file : game.required_files) {
    total += file.size;
  }
  return total;
}

// What an install of GameTree leaves, with the casing of the image.
const std::set<std::string> kInstalledListing = {
    "AUDIO",         "AUDIO/Deep",       "AUDIO/Deep/b.bin", "AUDIO/a.bin", "Big",       "Big/big.bin",
    "default.xex",   "Local",            "Local/en-US",      "Local/en-US/Strings.str", "empty.txt"};

void WriteTree(const fs::path& root, const std::vector<Node>& nodes) {
  for (const Node& node : nodes) {
    if (node.dir) {
      fs::create_directories(root / node.name);
      WriteTree(root / node.name, node.children);
    } else {
      WriteFile(root / node.name, node.data);
    }
  }
}

std::vector<Node> LowerCased(std::vector<Node> nodes) {
  for (Node& node : nodes) {
    node.name = Lower(node.name);
    node.children = LowerCased(std::move(node.children));
  }
  return nodes;
}

// A scratch area with a game folder whose parent exists, the synthetic disc, and the descriptor it matches.
struct Site {
  Scratch scratch{g_scratch_base};
  fs::path parent = scratch.path() / "program";
  fs::path game = parent / "game";
  fs::path staging = parent / "game-install-temp";
  fs::path backup = parent / "game-install-backup";
  fs::path image = scratch.path() / "disc.iso";
  fs::path folder = scratch.path() / "disc";
  Bytes xex = TestXex();
  GameDescriptor descriptor = TinyGame(xex);

  Site() { fs::create_directories(parent); }

  BuiltImage MakeImage(const ImageOptions& options = {}) {
    BuiltImage built = BuildImage(GameTree(xex), options);
    WriteImage(image, built);
    return built;
  }
  void MakeFolder(bool lower_case = false) {
    WriteTree(folder, lower_case ? LowerCased(GameTree(xex)) : GameTree(xex));
  }
  InstallResult Install(const fs::path& source, const InstallHooks& hooks = {}, const FileOps& ops = {}) {
    return InstallGame(source, game, hooks, descriptor, ops);
  }
};

bool NoLeftovers(const Site& site) {
  return !fs::exists(site.staging) && !fs::exists(site.backup);
}

bool InstalledFromTree(const fs::path& game, bool lower_case = false) {
  auto at = [&](std::initializer_list<const char*> parts) {
    fs::path path = game;
    for (const char* part : parts) {
      path /= lower_case ? Lower(part) : std::string(part);
    }
    return path;
  };
  return ReadFile(at({"AUDIO", "a.bin"})) == Pattern(3000, 2) &&
         ReadFile(at({"AUDIO", "Deep", "b.bin"})) == Pattern(10, 3) &&
         ReadFile(at({"Local", "en-US", "Strings.str"})) == Pattern(5000, 4) &&
         ReadFile(at({"Big", "big.bin"})) == Pattern(kBigSize, 5) && fs::file_size(at({"empty.txt"})) == 0;
}

struct Recorder {
  std::vector<InstallProgress> calls;
  InstallHooks hooks() {
    InstallHooks hooks;
    hooks.progress = [this](const InstallProgress& progress) {
      calls.push_back(progress);
      return true;
    };
    return hooks;
  }
};

FileOps FailingRenames(std::function<bool(const fs::path&, const fs::path&)> fails, int* calls = nullptr) {
  FileOps ops;
  ops.retry_delay = milliseconds(0);
  ops.rename = [fails = std::move(fails), calls](const fs::path& from, const fs::path& to, std::error_code& ec) {
    if (calls) {
      ++*calls;
    }
    if (fails(from, to)) {
      ec = std::make_error_code(std::errc::permission_denied);
      return;
    }
    fs::rename(from, to, ec);
  };
  return ops;
}

bool IsStagingToTarget(const fs::path& from, const fs::path& to) {
  return from.filename() == "game-install-temp" && to.filename() == "game";
}

bool IsTargetToBackup(const fs::path& from, const fs::path& to) {
  return from.filename() == "game" && to.filename() == "game-install-backup";
}

bool IsBackupToTarget(const fs::path& from, const fs::path& to) {
  return from.filename() == "game-install-backup" && to.filename() == "game";
}

const std::set<std::string> kUnsafeNames = {
    "..",         ".",       "a\\b",     "a/b",       "C:evil",   "C:\\evil", "\\\\srv\\share", "/abs",
    "NUL",        "com1.txt", "con",     "Aux.dat",   "file.",    "file ",    "x:stream",       "a*b",
    "a?b",        "a\"b",    "a<b",      "a|b",       "\001ctl",  "caf\xE9",  "CONOUT$",        "lpt9",
    "CON .txt",   "COM1.tar.gz", "prn",  "CONIN$",    "~\x7F"};

void TestSafeNames() {
  Section("entry names: one printable-ASCII component, no device names, no trailing dot or space");
  for (const std::string& name : kUnsafeNames) {
    if (xdvdfs::IsSafeName(name)) {
      std::printf("  accepted: %s\n", name.c_str());
    }
    CHECK(!xdvdfs::IsSafeName(name));
  }
  CHECK(!xdvdfs::IsSafeName(""));
  for (const char* name : {"Default.xex", "$SystemUpdate", "DonDomingoGarcia_ INTRO.bik", "con1", "a.b.c", "~tmp",
                           "a b", "COM0", "LPT10", "...x", "Game_Font.dds", "su20076000_00000000"}) {
    if (!xdvdfs::IsSafeName(name)) {
      std::printf("  rejected: %s\n", name);
    }
    CHECK(xdvdfs::IsSafeName(name));
  }
  CHECK(xdvdfs::IsSafeName(std::string(255, 'a')));
}

void TestPartitionOffsets() {
  Section("the volume is found at every known partition offset, with the same files");
  Scratch scratch(g_scratch_base);
  for (const uint64_t offset : {uint64_t(0), uint64_t(0xFD90000), uint64_t(0x2090000), uint64_t(0x18300000)}) {
    ImageOptions options;
    options.partition_offset = offset;
    xdvdfs::Image image;
    CHECK_IMAGE(OpenImage(BuildImage(GameTree(TestXex()), options), image, scratch.path()), xdvdfs::Status::kOk);
    CHECK(image.partition_offset() == offset);
    CHECK(image.files().size() == 8);
    CHECK(DataMatches(image, "Default.xex", TestXex()));
    CHECK(DataMatches(image, "AUDIO/Deep/b.bin", Pattern(10, 3)));
    CHECK(DataMatches(image, "Big/big.bin", Pattern(kBigSize, 5)));
    CHECK(DataMatches(image, "empty.txt", {}));
  }
}

void TestIronMan2Descriptor() {
  Section("the real descriptor is well formed");
  const GameDescriptor& game = IronMan2Game();
  CHECK(game.xex_name == "default.xex");
  CHECK(game.xex_size == 9285632);
  CHECK(ToHex(game.xex_sha256) == "EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C");
  CHECK(game.required_files.size() == 75);
  CHECK(TotalBytes(game) == 6388297312ull);

  std::set<std::string> seen;
  bool sorted = true, safe = true, has_xex = false, optional_listed = false;
  std::string previous;
  for (const GameDescriptor::File& file : game.required_files) {
    sorted = sorted && (previous.empty() || previous < file.path);
    previous = file.path;
    safe = safe && seen.insert(Lower(file.path)).second;
    size_t start = 0;
    while (start <= file.path.size()) {
      const size_t end = std::min(file.path.find('/', start), file.path.size());
      safe = safe && xdvdfs::IsSafeName(file.path.substr(start, end - start));
      start = end + 1;
    }
    has_xex = has_xex || (Lower(file.path) == game.xex_name && file.size == game.xex_size);
    optional_listed = optional_listed || Lower(file.path).starts_with("$systemupdate/");
  }
  CHECK(sorted);
  CHECK(safe);
  CHECK(has_xex);
  CHECK(!optional_listed);
}


void TestInstallFromImage() {
  Section("install from a disc image: only the required files, with the image's casing");
  Site site;
  site.MakeImage();
  Recorder recorder;
  const InstallResult result = site.Install(site.image, recorder.hooks());
  CHECK_INSTALL(result, InstallStatus::kOk);
  CHECK(result.ok());
  CHECK(CheckGameFiles(site.game, site.descriptor).state == GameFiles::kReady);
  CHECK(Listing(site.game) == kInstalledListing);
  CHECK(InstalledFromTree(site.game));
  CHECK(ReadFile(site.game / "default.xex") == site.xex);
  CHECK(NoLeftovers(site));
  CHECK(Listing(site.parent).size() == kInstalledListing.size() + 1);

  Section("progress: phases in order, bytes never decrease, the last call is complete");
  const uint64_t total = TotalBytes(site.descriptor);
  CHECK(!recorder.calls.empty());
  std::vector<std::string> phases;
  uint64_t previous = 0;
  bool monotonic = true, constant_total = true;
  for (const InstallProgress& call : recorder.calls) {
    monotonic = monotonic && call.done_bytes >= previous && call.done_bytes <= call.total_bytes;
    constant_total = constant_total && call.total_bytes == total;
    previous = call.done_bytes;
    if (phases.empty() || phases.back() != call.phase) {
      phases.push_back(call.phase);
    }
  }
  CHECK(monotonic);
  CHECK(constant_total);
  CHECK(phases == (std::vector<std::string>{kCopying, kVerifying, kFinishing}));
  CHECK(recorder.calls.front().done_bytes == 0);
  CHECK(recorder.calls.back().done_bytes == total);
  CHECK(recorder.calls.back().total_bytes == total);
  CHECK(recorder.calls.size() == 10);
}

void TestInstallFromFolder() {
  Section("install from a folder of extracted files, matched case-insensitively");
  for (const bool lower_case : {false, true}) {
    Site site;
    site.MakeFolder(lower_case);
    Recorder recorder;
    CHECK_INSTALL(site.Install(site.folder, recorder.hooks()), InstallStatus::kOk);
    CHECK(CheckGameFiles(site.game, site.descriptor).state == GameFiles::kReady);
    std::set<std::string> expected;
    for (const std::string& name : kInstalledListing) {
      expected.insert(lower_case ? Lower(name) : name);
    }
    CHECK(Listing(site.game) == expected);
    CHECK(!fs::exists(site.game / (lower_case ? "$systemupdate" : "$SystemUpdate")));
    CHECK(InstalledFromTree(site.game, lower_case));
    CHECK(NoLeftovers(site));
    CHECK(!recorder.calls.empty() && recorder.calls.back().done_bytes == TotalBytes(site.descriptor));
  }
}

void TestUserDataNextToGameSurvives() {
  Section("files next to the game folder are never touched");
  Site site;
  site.MakeImage();
  WriteFile(site.parent / "settings.toml", Text("fullscreen = true"));
  WriteFile(site.parent / "user_data" / "save.bin", Pattern(900, 9));
  WriteFile(site.parent / "logs" / "run.log", Pattern(200, 10));
  CHECK_INSTALL(site.Install(site.image), InstallStatus::kOk);
  const auto others_before = [&] {
    std::set<std::string> out;
    for (const std::string& path : Listing(site.parent)) {
      if (path != "game" && path.rfind("game/", 0) != 0) {
        out.insert(path);
      }
    }
    return out;
  };
  const auto before = others_before();
  CHECK_INSTALL(site.Install(site.image), InstallStatus::kOk);
  CHECK(others_before() == before);
  CHECK(ReadFile(site.parent / "user_data" / "save.bin") == Pattern(900, 9));
}

void TestSwapFailures() {
  Section("a failed swap restores the old install");
  {
    Site site;
    site.MakeImage();
    CHECK_INSTALL(site.Install(site.image), InstallStatus::kOk);
    int attempts = 0;
    const FileOps ops = FailingRenames(IsTargetToBackup, &attempts);
    CHECK_INSTALL(site.Install(site.image, {}, ops), InstallStatus::kIoError);
    CHECK(attempts == 10);
    CHECK(CheckGameFiles(site.game, site.descriptor).state == GameFiles::kReady);
    CHECK(NoLeftovers(site));
  }
  {
    Site site;
    site.MakeImage();
    CHECK_INSTALL(site.Install(site.image), InstallStatus::kOk);
    int attempts = 0;
    const FileOps ops = FailingRenames(
        [&](const fs::path& from, const fs::path& to) {
          if (IsStagingToTarget(from, to)) {
            ++attempts;
            return true;
          }
          return false;
        });
    CHECK_INSTALL(site.Install(site.image, {}, ops), InstallStatus::kIoError);
    CHECK(attempts == 10);
    CHECK(CheckGameFiles(site.game, site.descriptor).state == GameFiles::kReady);
    CHECK(NoLeftovers(site));
  }
  {
    Site site;
    site.MakeImage();
    int attempts = 0;
    const FileOps ops = FailingRenames(IsStagingToTarget, &attempts);
    CHECK_INSTALL(site.Install(site.image, {}, ops), InstallStatus::kIoError);
    CHECK(attempts == 10);
    CHECK(!fs::exists(site.game));
    CHECK(NoLeftovers(site));
  }
  {
    Site site;
    site.MakeImage();
    CHECK_INSTALL(site.Install(site.image), InstallStatus::kOk);
    const FileOps ops = FailingRenames(
        [](const fs::path& from, const fs::path& to) { return IsStagingToTarget(from, to) || IsBackupToTarget(from, to); });
    const InstallResult result = site.Install(site.image, {}, ops);
    CHECK_INSTALL(result, InstallStatus::kIoError);
    CHECK(result.detail.find("previous install") != std::string::npos);
    CHECK(!fs::exists(site.game));
    CHECK(!fs::exists(site.staging));
    CHECK(CheckGameFiles(site.backup, site.descriptor).state == GameFiles::kReady);
    CHECK(RecoverInterruptedInstall(site.game, site.descriptor));
    CHECK(CheckGameFiles(site.game, site.descriptor).state == GameFiles::kReady);
    CHECK(NoLeftovers(site));
    CHECK(!RecoverInterruptedInstall(site.game, site.descriptor));
  }
}

void TestUnsupportedSources() {
  Section("identify wrong titles, media and executable fingerprints before staging");
  Site site;
  const Bytes original = site.xex;
  site.xex[44] ^= 0x01;
  site.MakeImage();
  CHECK_INSTALL(site.Install(site.image), InstallStatus::kWrongTitle);
  site.xex = original;
  site.xex[32] ^= 0x01;
  site.MakeFolder();
  CHECK_INSTALL(site.Install(site.folder), InstallStatus::kWrongMedia);
  site.xex = original;
  site.xex.back() ^= 0x01;
  site.MakeFolder();
  CHECK_INSTALL(InspectGameSource(site.folder, site.descriptor), InstallStatus::kWrongVersion);
  CHECK(NoLeftovers(site));
  CHECK(!fs::exists(site.game));
}

void TestUnownedDestinations() {
  Section("refuse unrelated games, unowned staging and unexpected files");
  Site site;
  site.MakeFolder();
  WriteFile(site.game / "default.xex", Pattern(kXexSize, 3));
  CHECK_INSTALL(site.Install(site.folder), InstallStatus::kForeignFolder);
  CHECK(ReadFile(site.game / "default.xex") == Pattern(kXexSize, 3));
  WriteFile(site.game / "default.xex", site.xex);
  WriteFile(site.staging / "foreign.txt", Text("keep"));
  CHECK_INSTALL(site.Install(site.folder), InstallStatus::kUnsafeTarget);
  CHECK(ReadFile(site.staging / "foreign.txt") == Text("keep"));
  WriteFile(site.game / "save.bin", Text("keep"));
  CHECK_INSTALL(site.Install(site.folder), InstallStatus::kForeignFolder);
  CHECK(ReadFile(site.game / "save.bin") == Text("keep"));
  CHECK_INSTALL(InstallGame(site.folder, {}, {}, site.descriptor), InstallStatus::kNoGameFolder);
  CHECK_INSTALL(InstallGame(site.folder, site.parent / "..", {}, site.descriptor), InstallStatus::kNoGameFolder);
}

void TestCancelAndConcurrentCalls() {
  Section("cancel a reinstall and reject a second concurrent install");
  Site site;
  site.MakeFolder();
  CHECK_INSTALL(site.Install(site.folder), InstallStatus::kOk);
  InstallStatus concurrent = InstallStatus::kOk;
  InstallHooks hooks;
  hooks.progress = [&](const InstallProgress& progress) {
    if (progress.done_bytes == 0) {
      std::thread competing([&] { concurrent = site.Install(site.folder).status; });
      competing.join();
    }
    return progress.done_bytes == 0;
  };
  CHECK_INSTALL(site.Install(site.folder, hooks), InstallStatus::kCancelled);
  CHECK(concurrent == InstallStatus::kBusy);
  CHECK(CheckGameFiles(site.game, site.descriptor).state == GameFiles::kReady);
  CHECK(NoLeftovers(site));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--validate-source") {
    const auto result = InspectGameSource(fs::path(argv[2]));
    if (!result.ok()) {
      std::fprintf(stderr, "%s: %s\n", DescribeInstall(result.status).title.c_str(), result.detail.c_str());
      return 1;
    }
    std::puts("Supported Iron Man 2 disc files");
    return 0;
  }
  if (argc != 1) {
    return 2;
  }
  const auto temp = fs::canonical(fs::temp_directory_path());
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  g_scratch_base = temp / ("iron-man-2-installer-tests-" + std::to_string(nonce));
  if (!fs::create_directory(g_scratch_base)) {
    return 2;
  }
  TestSafeNames();
  TestPartitionOffsets();
  TestIronMan2Descriptor();
  TestInstallFromImage();
  TestInstallFromFolder();
  TestUserDataNextToGameSurvives();
  TestSwapFailures();
  TestUnsupportedSources();
  TestUnownedDestinations();
  TestCancelAndConcurrentCalls();
  RemoveScratch(g_scratch_base);
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}

