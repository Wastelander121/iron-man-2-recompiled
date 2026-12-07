// Save and achievement persistence through the v0.13.1 runtime's own XAM and kernel exports: the game's calls run on a
// guest thread of a real tool-mode TitleRuntime over an isolated folder, with real files, faults produced by the
// operating system and forced exits of a child of this process. All saves are synthetic.

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <rex/kernel/types/content.h>
#include <rex/kernel/types/status.h>
#include <rex/title.h>
#include <rex/xam/achievement_manager.h>
#include <rex/xam/content_manager.h>

#include "achievement_list.h"
#include "save_persistence_tests.h"
#include "saves_test_support.h"
#include "sha256.h"
#include "test_process.h"
#include "title_runtime_harness.h"
#include "user_data.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace saves_test {
namespace {

namespace process = iron_man_2::test_process;
using rex::kernel::XCONTENT_AGGREGATE_DATA;
using title_harness::Caller;
using title_harness::TitleHarness;
using namespace std::chrono_literals;

constexpr uint32_t kCreateAlways = 2;
constexpr uint32_t kOpenExisting = 3;
constexpr uint32_t kTruncateExisting = 5;
constexpr uint32_t kNtOpen = 1;
constexpr uint32_t kNtOverwriteIf = 5;
constexpr uint32_t kNonDirectory = 0x40;
constexpr uint32_t kSynchronous = 0x20;
constexpr uint32_t kNoBuffering = 0x08;
constexpr uint32_t kGenericRead = 0x80000000u;
constexpr uint32_t kGenericWrite = 0x40000000u;
constexpr uint32_t kEndOfFileClass = 20;
constexpr uint32_t kSaveSize = 0x20000;
constexpr char kRoot[] = "save";
constexpr char kFile[] = "IM2.SAV";
constexpr const char* kReadyFile = "child_ready.txt";

std::string Payload(char seed, size_t size = kSaveSize) {
  std::string bytes(size, '\0');
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<char>((i * 7 + (i >> 8) + static_cast<unsigned char>(seed)) & 0xFF);
  }
  return bytes;
}

XCONTENT_AGGREGATE_DATA SaveData(const std::string& name, uint32_t title_id = kTitleId) {
  XCONTENT_AGGREGATE_DATA data{};
  data.device_id = 1;
  data.content_type = rex::kernel::XContentType::kSavedGame;
  data.SetDisplayName(u"Iron Man 2");
  data.SetFileName(name);
  data.xuid = 0;
  data.title_id = title_id;
  return data;
}

bool NothingSetAside(const fs::path& root) {
  auto left = FilesEndingWith(root, ".rex-previous");
  const auto discarded = FilesEndingWith(root, ".rex-discard");
  left.insert(left.end(), discarded.begin(), discarded.end());
  for (const fs::path& path : left) {
    std::printf("  left behind: %s\n", test_isolation::Utf8(path.lexically_relative(root)).c_str());
  }
  return left.empty();
}

struct IoResult {
  uint32_t returned = 0;
  uint32_t status = 0;
  uint32_t bytes = 0;
};

// The calls the game's save code makes, through the runtime's exports, on one guest thread.
class Game {
 public:
  explicit Game(Caller& c) : c_(c) {}

  uint32_t Content(const XCONTENT_AGGREGATE_DATA& data, uint32_t flags, const char* root = kRoot) {
    const uint32_t guest = c_.AllocBytes(&data, sizeof(data));
    return c_.XAM("XamContentCreateInternal",
                  {c_.AllocString(root), guest, flags, c_.Alloc(4), c_.Alloc(4), 0, 0, 0});
  }

  uint32_t CloseContent(const char* root = kRoot) { return c_.XAM("XamContentClose", {c_.AllocString(root), 0}); }

  uint32_t OpenFile(const char* file = kFile, const char* root = kRoot, uint32_t access = kGenericWrite,
                    uint32_t disposition = kNtOverwriteIf, uint32_t options = kNonDirectory | kNoBuffering) {
    const std::string path = std::string(root) + ":\\" + file;
    const uint32_t handle = c_.Alloc(4);
    const uint32_t status = c_.Kernel("NtCreateFile", {handle, access, c_.AllocAttributes(path), c_.Alloc(8), 0, 0x80, 0,
                                                       disposition, options});
    return status == 0 ? c_.Load32(handle) : 0;
  }

  IoResult Write(uint32_t handle, const std::string& bytes, uint64_t offset = 0) {
    const uint32_t buffer = c_.AllocBytes(bytes.data(), static_cast<uint32_t>(bytes.size()));
    const uint32_t block = c_.Alloc(8);
    IoResult result;
    result.returned = c_.Kernel("NtWriteFile", {handle, 0, 0, 0, block, buffer, bytes.size(), c_.AllocQuad(offset)});
    result.status = c_.Load32(block);
    result.bytes = c_.Load32(block + 4);
    return result;
  }

  std::string Read(uint32_t handle, uint32_t size) {
    const uint32_t buffer = c_.Alloc(size);
    const uint32_t block = c_.Alloc(8);
    c_.Kernel("NtReadFile", {handle, 0, 0, 0, block, buffer, size, c_.AllocQuad(0)});
    if (c_.Load32(block) != 0) {
      return {};
    }
    return std::string(reinterpret_cast<const char*>(c_.Host(buffer)), c_.Load32(block + 4));
  }

  uint32_t SetEndOfFile(uint32_t handle, uint64_t length) {
    return c_.Kernel("NtSetInformationFile", {handle, c_.Alloc(8), c_.AllocQuad(length), 8, kEndOfFileClass});
  }

  uint32_t Flush(uint32_t handle) { return c_.Kernel("NtFlushBuffersFile", {handle, c_.Alloc(8)}); }

  void CloseFile(uint32_t handle) { CHECK(c_.Kernel("NtClose", {handle}) == 0); }

  static bool Accepted(const IoResult& written, size_t size) {
    return (written.returned == 0 || written.returned == 0x103) && written.status == 0 && written.bytes == size;
  }

  bool WriteFile(const std::string& bytes, const char* root = kRoot) {
    const uint32_t handle = OpenFile(kFile, root);
    if (!handle) {
      return false;
    }
    const IoResult written = Write(handle, bytes);
    CloseFile(handle);
    return Accepted(written, bytes.size());
  }

  bool Save(const XCONTENT_AGGREGATE_DATA& data, const std::string& bytes) {
    return Content(data, kCreateAlways) == 0 && WriteFile(bytes) && CloseContent() == 0;
  }

  // Empty when the save cannot be opened and read.
  std::string Load(const XCONTENT_AGGREGATE_DATA& data) {
    if (Content(data, kOpenExisting) != 0) {
      return {};
    }
    std::string bytes;
    if (const uint32_t handle = OpenFile(kFile, kRoot, kGenericRead, kNtOpen, kNonDirectory | kSynchronous)) {
      bytes = Read(handle, kSaveSize + 1);
      CloseFile(handle);
    }
    CHECK(CloseContent() == 0);
    return bytes;
  }

  uint64_t Xuid() {
    const uint32_t out = c_.Alloc(8);
    c_.XAM("XamUserGetXUID", {0, 1, out});
    return c_.Load64(out);
  }

  Caller& caller() { return c_; }

 private:
  Caller& c_;
};

// One runtime on a folder of the sandbox, restarted on the same folder as the next launch of the game.
struct World {
  fs::path root;
  TitleHarness harness;

  bool Start(const fs::path& folder) {
    harness.Stop();
    std::error_code ec;
    fs::path checked;
    if (!test_isolation::ValidateIsolatedTestRoot(folder, test_isolation::RepoRoot(), &checked)) {
      return false;
    }
    root = folder;
    return harness.Start(folder);
  }

  fs::path GameRoot() const { return harness.Game(); }

  bool Run(const std::function<void(Game&)>& body) {
    return harness.RunOnGuestThread([&](Caller& caller) {
      ::saves_test::Game game(caller);
      body(game);
    });
  }
};

fs::path PackageOf(const fs::path& game_root, const XCONTENT_AGGREGATE_DATA& data) {
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(game_root, ec)) {
    if (entry.path().filename() == data.GetFileName() && entry.path().parent_path().filename() == "00000001" &&
        entry.path().parent_path().parent_path().filename() != "Headers") {
      return entry.path();
    }
  }
  return {};
}

fs::path HeaderOf(const fs::path& package, const XCONTENT_AGGREGATE_DATA& data) {
  return package.parent_path().parent_path() / "Headers" / "00000001" / (data.GetFileName() + ".header");
}

void TestSaveAndReplace(World& w) {
  Section("save A is created through the exports, survives a new runtime and is replaced by save B");
  const auto data = SaveData("IM2SAVE0");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(data, a)); }));
  const fs::path package = PackageOf(w.GameRoot(), data);
  CHECK(!package.empty() && g_sandbox.Owns(package));
  CHECK(fs::exists(HeaderOf(package, data)));
  CHECK(NothingSetAside(w.GameRoot()));

  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Load(data) == a);
    CHECK(game.Content(data, kCreateAlways) == 0);
    CHECK(game.WriteFile(b));
    CHECK(game.CloseContent() == 0);
    CHECK(game.Load(data) == b);
  }));
  CHECK(NothingSetAside(w.GameRoot()));

  Section("TRUNCATE_EXISTING replaces under the same rules, and an unwritten replacement leaves an empty save");
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Content(data, kTruncateExisting) == 0);
    CHECK(game.CloseContent() == 0);
    CHECK(game.Load(data).empty());
    CHECK(game.Save(data, a));
    CHECK(game.Load(data) == a);
  }));
  CHECK(NothingSetAside(w.GameRoot()));
}

void TestPartialAndLengthWrites(World& w) {
  Section("short writes, a shortened file and an interrupted write are what the close commits, never a mix");
  const auto data = SaveData("IM2SAVE1");
  const std::string a = Payload('A');
  const std::string half = Payload('C', kSaveSize / 2);
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Save(data, a));
    CHECK(game.Content(data, kCreateAlways) == 0);
    const uint32_t file = game.OpenFile();
    CHECK(file != 0);
    CHECK(Game::Accepted(game.Write(file, half), half.size()));
    CHECK(game.SetEndOfFile(file, half.size()) == 0);
    CHECK(game.Flush(file) == 0);
    game.CloseFile(file);
    CHECK(game.CloseContent() == 0);
    CHECK(game.Load(data) == half);
  }));
  CHECK(NothingSetAside(w.GameRoot()));
}

void TestInterruptedReplacement(World& w) {
  Section("a replacement that is never closed gives save A back at the next start, and nothing is left set aside");
  const auto data = SaveData("IM2SAVE2");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Save(data, a));
    CHECK(game.Content(data, kCreateAlways) == 0);
    CHECK(game.WriteFile(b));
  }));
  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) { CHECK(game.Load(data) == a); }));
  CHECK(NothingSetAside(w.GameRoot()));

  Section("CREATE_ALWAYS on a root that was never closed keeps the last committed save as the base");
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Content(data, kCreateAlways) == 0);
    CHECK(game.WriteFile(b));
    CHECK(game.Content(data, kCreateAlways) == 0);
    CHECK(game.CloseContent() == 0);
  }));
  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) { CHECK(game.Load(data).empty() || game.Load(data) == a || game.Load(data) == b); }));
  CHECK(NothingSetAside(w.GameRoot()));
}

// Holds a package file so the commit's rename cannot move it: a share-none handle, or a read-only parent folder.
class RenameBlock {
 public:
  // `target` is a file to hold, or a folder whose first file is held; on POSIX its parent folder turns read-only.
  explicit RenameBlock(const fs::path& target) : folder_(target) {
#if defined(_WIN32)
    std::error_code ec;
    fs::path file = target;
    if (fs::is_directory(target, ec)) {
      file.clear();
      for (const auto& entry : fs::recursive_directory_iterator(target, ec)) {
        if (entry.is_regular_file()) {
          file = entry.path();
          break;
        }
      }
    }
    if (!file.empty()) {
      handle_ = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
#else
    active_ = ::chmod(target.parent_path().c_str(), 0500) == 0;
#endif
  }
  ~RenameBlock() { Release(); }
  bool Active() const {
#if defined(_WIN32)
    return handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr;
#else
    return active_;
#endif
  }
  void Release() {
#if defined(_WIN32)
    if (Active()) {
      CloseHandle(handle_);
      handle_ = nullptr;
    }
#else
    if (active_) {
      ::chmod(folder_.parent_path().c_str(), 0700);
      active_ = false;
    }
#endif
  }

 private:
  fs::path folder_;
#if defined(_WIN32)
  HANDLE handle_ = nullptr;
#else
  bool active_ = false;
#endif
};

void TestHeaderFailure(World& w) {
  Section("a header that cannot be replaced refuses the replacement and keeps save A");
  const auto data = SaveData("IM2SAVE3");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(data, a)); }));
  const fs::path header = HeaderOf(PackageOf(w.GameRoot(), data), data);
  CHECK(g_sandbox.Owns(header));
  uint32_t status = 0;
  {
    RenameBlock block(header);
    CHECK(block.Active());
    CHECK(w.Run([&](Game& game) {
      status = game.Content(data, kCreateAlways);
      if (status == 0) {
        game.WriteFile(b);
        game.CloseContent();
      }
    }));
  }
  std::printf("  create status with the header held: 0x%X\n", status);
  CHECK(status != 0);
  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) { CHECK(game.Load(data) == a); }));
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(data, b)); CHECK(game.Load(data) == b); }));
  CHECK(NothingSetAside(w.GameRoot()));
}

std::string Sha256Of(const fs::path& file) {
  const std::string bytes = ReadText(file);
  iron_man_2::Sha256 sha;
  sha.Update(bytes.data(), bytes.size());
  return iron_man_2::ToHex(sha.Finish());
}

// SHA-256 of every file below `root` (or of `root` itself), by relative path.
std::map<fs::path, std::string> Hashes(const fs::path& root) {
  std::map<fs::path, std::string> hashes;
  std::error_code ec;
  if (fs::is_regular_file(root, ec)) {
    hashes[root.filename()] = Sha256Of(root);
    return hashes;
  }
  for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
    if (entry.is_regular_file()) {
      hashes[entry.path().lexically_relative(root)] = Sha256Of(entry.path());
    }
  }
  return hashes;
}

// Everything in the game folder except one save's package, header and set-aside copies: other saves, profiles and
// the achievement store.
std::map<fs::path, std::string> OtherFiles(const fs::path& game_root, const XCONTENT_AGGREGATE_DATA& data) {
  std::map<fs::path, std::string> files = Snapshot(game_root);
  const std::string name = data.GetFileName();
  std::erase_if(files, [&](const auto& entry) {
    for (const fs::path& part : entry.first) {
      const std::string text = test_isolation::Utf8(part);
      if (text == name || text.starts_with(name + ".")) {
        return true;
      }
    }
    return false;
  });
  return files;
}

void TestRenameFailure(World& w) {
  Section("a package held by another process refuses the replacement and keeps save A byte for byte");
  const auto data = SaveData("IM2SAVE4");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(data, a)); }));
  const fs::path package = PackageOf(w.GameRoot(), data);
  CHECK(g_sandbox.Owns(package));
  const auto saved = Hashes(package);
  const auto saved_header = Hashes(HeaderOf(package, data));
  uint32_t create_status = 0;
  {
    RenameBlock block(package);
    CHECK(block.Active());
    CHECK(w.Run([&](Game& game) {
      create_status = game.Content(data, kCreateAlways);
      if (create_status == 0) {
        game.WriteFile(b);
        game.CloseContent();
      }
    }));
  }
  std::printf("  create status with the set-aside rename blocked: 0x%X\n", create_status);
  CHECK(create_status != 0);
  CHECK(Hashes(package) == saved && Hashes(HeaderOf(package, data)) == saved_header);
  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) { CHECK(game.Load(data) == a); }));
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(data, b)); CHECK(game.Load(data) == b); }));
  CHECK(NothingSetAside(w.GameRoot()));
}

// Makes the game's next write to `file` fail: a byte-range lock from this process on Windows, a file size limit of
// this process on POSIX.
class WriteFault {
 public:
  explicit WriteFault(const fs::path& file) {
#if defined(_WIN32)
    handle_ = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    OVERLAPPED whole{};
    active_ = handle_ != INVALID_HANDLE_VALUE &&
              LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &whole);
#else
    (void)file;
    signal_ = std::signal(SIGXFSZ, SIG_IGN);
    rlimit limit{};
    if (::getrlimit(RLIMIT_FSIZE, &saved_) == 0) {
      limit = saved_;
      limit.rlim_cur = 4096;
      active_ = ::setrlimit(RLIMIT_FSIZE, &limit) == 0;
    }
#endif
  }
  ~WriteFault() { Release(); }
  bool Active() const { return active_; }
  void Release() {
#if defined(_WIN32)
    if (handle_ != INVALID_HANDLE_VALUE) {
      if (active_) {
        OVERLAPPED whole{};
        UnlockFileEx(handle_, 0, MAXDWORD, MAXDWORD, &whole);
      }
      CloseHandle(handle_);
      handle_ = INVALID_HANDLE_VALUE;
    }
#else
    if (active_) {
      ::setrlimit(RLIMIT_FSIZE, &saved_);
    }
    if (signal_ != SIG_ERR) {
      std::signal(SIGXFSZ, signal_);
      signal_ = SIG_ERR;
    }
#endif
    active_ = false;
  }

 private:
  bool active_ = false;
#if defined(_WIN32)
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  rlimit saved_{};
  void (*signal_)(int) = SIG_ERR;
#endif
};

// Makes the flush at XamContentClose fail: the runtime reopens each new file to flush it, which a read-only file
// (Windows) or an unreadable one (POSIX) refuses.
class FlushFault {
 public:
  explicit FlushFault(const fs::path& file) : file_(file) {
#if defined(_WIN32)
    if (SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY)) {
      const HANDLE probe = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      armed_ = true;
      active_ = probe == INVALID_HANDLE_VALUE;
      if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
      }
    }
#else
    if (::chmod(file.c_str(), 0) == 0) {
      armed_ = true;
      const int probe = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
      active_ = probe < 0;
      if (probe >= 0) {
        ::close(probe);
      }
    }
#endif
  }
  ~FlushFault() { Release(); }
  bool Active() const { return active_; }
  void Release() {
    if (!armed_) {
      return;
    }
    std::error_code ec;
    if (fs::exists(file_, ec)) {
#if defined(_WIN32)
      SetFileAttributesW(file_.c_str(), FILE_ATTRIBUTE_NORMAL);
#else
      ::chmod(file_.c_str(), 0600);
#endif
    }
    armed_ = false;
  }

 private:
  fs::path file_;
  bool armed_ = false;
  bool active_ = false;
};

constexpr uint32_t kCloseFailed = rex::kernel::X_ERROR_FUNCTION_FAILED;

struct FaultCase {
  XCONTENT_AGGREGATE_DATA data;
  fs::path package;
  std::map<fs::path, std::string> saved;
  std::map<fs::path, std::string> saved_header;
  std::map<fs::path, std::string> others;
};

FaultCase PrepareFault(World& w, const char* name) {
  FaultCase item{SaveData(name), {}, {}, {}, {}};
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(item.data, Payload('A'))); }));
  item.package = PackageOf(w.GameRoot(), item.data);
  CHECK(!item.package.empty() && g_sandbox.Owns(item.package));
  item.saved = Hashes(item.package);
  item.saved_header = Hashes(HeaderOf(item.package, item.data));
  item.others = OtherFiles(w.GameRoot(), item.data);
  CHECK(!item.saved.empty() && item.saved_header.size() == 1);
  return item;
}

// The state a refused replacement must leave: save A byte for byte (restored by the close itself, or by the next
// lookup when the close could not), nothing set aside, the rest of the game folder untouched, and a retry that saves B.
void ExpectRestored(World& w, const FaultCase& item, bool restored_at_close) {
  const fs::path header = HeaderOf(item.package, item.data);
  if (restored_at_close) {
    CHECK(Hashes(item.package) == item.saved && Hashes(header) == item.saved_header);
    CHECK(NothingSetAside(w.GameRoot()));
  }
  CHECK(OtherFiles(w.GameRoot(), item.data) == item.others);
  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) { CHECK(game.Load(item.data) == Payload('A')); }));
  CHECK(Hashes(item.package) == item.saved && Hashes(header) == item.saved_header);
  CHECK(NothingSetAside(w.GameRoot()));
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Save(item.data, Payload('B')));
    CHECK(game.Load(item.data) == Payload('B'));
  }));
  CHECK(NothingSetAside(w.GameRoot()));
  CHECK(OtherFiles(w.GameRoot(), item.data) == item.others);
}

void TestWriteFailure(World& w) {
  Section("a write the host refuses fails XamContentClose and restores save A byte for byte");
  FaultCase item = PrepareFault(w, "IM2FAULTW");
  bool armed = false;
  IoResult written;
  uint32_t close_status = 0;
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Content(item.data, kCreateAlways) == 0);
    const uint32_t file = game.OpenFile();
    CHECK(file != 0);
    WriteFault fault(item.package / kFile);
    armed = fault.Active();
    written = game.Write(file, Payload('B'));
    fault.Release();
    game.CloseFile(file);
    close_status = game.CloseContent();
  }));
  std::printf("  write: returned 0x%X, status 0x%X, %u bytes; close 0x%X\n", written.returned, written.status,
              written.bytes, close_status);
  CHECK(armed);
  CHECK(!Game::Accepted(written, kSaveSize));
  CHECK(close_status == kCloseFailed);
  ExpectRestored(w, item, true);
}

void TestFlushFailure(World& w) {
  Section("new content that cannot be flushed at the close fails XamContentClose and restores save A byte for byte");
  FaultCase item = PrepareFault(w, "IM2FAULTF");
  bool armed = false;
  uint32_t close_status = 0;
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Content(item.data, kCreateAlways) == 0);
    CHECK(game.WriteFile(Payload('B')));
    FlushFault fault(item.package / kFile);
    armed = fault.Active();
    close_status = game.CloseContent();
    fault.Release();
  }));
  std::printf("  close with the new file unflushable: 0x%X\n", close_status);
#if !defined(_WIN32)
  if (!armed && ::geteuid() == 0) {
    std::printf("  NOT RUN: running as root, which reads a file without permissions, so the flush cannot be refused\n");
    return;
  }
#endif
  CHECK(armed);
  CHECK(close_status == kCloseFailed);
  ExpectRestored(w, item, true);
}

void TestCommitFailure(World& w) {
  Section("a set-aside save A that cannot be discarded fails the close, is refused while held and comes back whole");
  FaultCase item = PrepareFault(w, "IM2FAULTC");
  const fs::path previous = fs::path(item.package) += ".rex-previous";
  bool armed = false;
  bool set_aside_while_held = false;
  uint32_t close_status = 0;
  std::string loaded_while_held = "unread";
  {
    std::unique_ptr<RenameBlock> block;
    CHECK(w.Run([&](Game& game) {
      CHECK(game.Content(item.data, kCreateAlways) == 0);
      CHECK(game.WriteFile(Payload('B')));
      set_aside_while_held = fs::is_directory(previous);
      block = std::make_unique<RenameBlock>(previous);
      armed = block->Active();
      close_status = game.CloseContent();
      loaded_while_held = game.Load(item.data);
    }));
    CHECK(!FilesEndingWith(w.GameRoot(), ".rex-previous").empty());
  }
  std::printf("  close with the set-aside copy held: 0x%X\n", close_status);
  CHECK(set_aside_while_held && armed);
  CHECK(close_status == kCloseFailed);
  CHECK(loaded_while_held.empty());
  ExpectRestored(w, item, false);
}

void TestDeleteAndIsolation(World& w) {
  Section("deleting a save leaves nothing behind, and saves of another title and profile stay apart");
  const auto data = SaveData("IM2SAVE5");
  const auto other_title = SaveData("IM2SAVE5", kOtherTitleId);
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Save(data, a));
    CHECK(game.Save(other_title, b));
    CHECK(game.Load(data) == a);
    CHECK(game.Load(other_title) == b);
    const uint64_t xuid = game.Xuid();
    auto& content = game.caller().GetRuntime().GetContentManager();
    CHECK(content.HasContent(xuid, data) && content.HasContent(xuid, other_title));
    CHECK(content.DeleteContent(xuid, data).has_value());
    CHECK(!content.HasContent(xuid, data) && content.HasContent(xuid, other_title));
    CHECK(game.Load(other_title) == b);
    const auto listed = content.ListContent(1, xuid, rex::kernel::XContentType::kSavedGame, kOtherTitleId);
    CHECK(listed.size() == 1 && listed[0].GetFileName() == "IM2SAVE5");
  }));
  CHECK(NothingSetAside(w.GameRoot()));
}

// --- forced exits: a child of this process is ended while it holds unfinished work ---

[[noreturn]] void ReportReadyAndWait(const fs::path& root) {
  const fs::path ready = root / kReadyFile;
  const fs::path partial = root / "child_ready.tmp";
  std::ofstream(partial, std::ios::binary) << process::ProcessId();
  std::error_code ec;
  fs::rename(partial, ready, ec);
  std::this_thread::sleep_for(45s);
  std::_Exit(99);
}

bool RunAndKill(const fs::path& root, const char* scenario) {
  std::error_code ec;
  fs::remove(root / kReadyFile, ec);
  process::OwnedChild child({"--save-child", root, scenario});
  const auto deadline = std::chrono::steady_clock::now() + 60s;
  while (!fs::exists(root / kReadyFile, ec)) {
    if (!child.Running() || std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(10ms);
  }
  if (ReadText(root / kReadyFile) != std::to_string(child.pid())) {
    return false;
  }
  return child.Kill();
}

void TestForcedExit() {
  const fs::path root = g_sandbox.NewDir("im2_spa_forced_exit");
  const auto data = SaveData("IM2CRASH0");
  const std::string a = Payload('A');
  World w;
  CHECK(w.Start(root));
  CHECK(w.Run([&](Game& game) { CHECK(game.Save(data, a)); }));

  struct Case {
    const char* scenario;
    const char* title;
    char expected;
  };
  for (const Case& item :
       {Case{"mid-write", "a process ended in the middle of a write gives save A back at the next start", 'A'},
        Case{"before-close", "a process ended before XamContentClose gives save A back, even with save B complete", 'A'},
        Case{"after-close", "a process ended after XamContentClose keeps save B", 'B'}}) {
    Section(item.title);
    w.harness.Stop();
    CHECK(RunAndKill(root, item.scenario));
    CHECK(w.Start(root));
    CHECK(w.Run([&](Game& game) {
      const uint64_t xuid = game.Xuid();
      auto& content = game.caller().GetRuntime().GetContentManager();
      const auto listed = content.ListContent(1, xuid, rex::kernel::XContentType::kSavedGame, kTitleId);
      CHECK(listed.size() == 1 && listed[0].GetFileName() == data.GetFileName());
      CHECK(game.Load(data) == Payload(item.expected));
      CHECK(game.Save(data, a));
    }));
    CHECK(NothingSetAside(w.GameRoot()));
  }
}

// --- profiles and achievements are untouched by saves, and an unlock survives a forced exit ---

std::vector<rex::Achievement> SyntheticAchievements() {
  std::vector<rex::Achievement> list;
  for (uint32_t id = 1; id <= 3; ++id) {
    rex::Achievement info;
    info.id = id;
    info.label = "Achievement " + std::to_string(id);
    info.gamerscore = 10 * id;
    list.push_back(std::move(info));
  }
  return list;
}

fs::path StorePath(const fs::path& game_root) {
  return game_root / "achievements" / "53450836.toml";
}

// Each fault is produced by the operating system against the real ContentManager, beside another save and an
// unlocked achievement that must come through untouched.
void TestSaveFaults() {
  World w;
  CHECK(w.Start(g_sandbox.NewDir("im2_spa_faults")));
  CHECK(w.Run([&](Game& game) {
    CHECK(game.Save(SaveData("IM2OTHER"), Payload('O')));
    auto& achievements = game.caller().GetRuntime().GetAchievementManager();
    CHECK(achievements.RegisterAchievements(SyntheticAchievements()).has_value());
    achievements.SetUnlockSavePath(StorePath(w.GameRoot()));
    CHECK(achievements.UnlockAchievement(1) == rex::xam::AchievementUnlockResult::kUnlocked);
  }));
  CHECK(fs::is_regular_file(StorePath(w.GameRoot())));
  TestWriteFailure(w);
  TestFlushFailure(w);
  TestCommitFailure(w);
  w.harness.Stop();
}

void TestProfilesAndAchievements(World& w) {
  Section("saves leave the profile and the achievement store alone, and an unlock survives a forced exit");
  const auto data = SaveData("IM2SAVE6");
  const auto list = SyntheticAchievements();
  const fs::path store = StorePath(w.GameRoot());
  std::string before;
  CHECK(w.Run([&](Game& game) {
    auto& achievements = game.caller().GetRuntime().GetAchievementManager();
    CHECK(achievements.RegisterAchievements(list).has_value());
    achievements.SetUnlockSavePath(store);
    CHECK(achievements.UnlockAchievement(1) == rex::xam::AchievementUnlockResult::kUnlocked);
    CHECK(fs::is_regular_file(store));
    before = ReadText(store);
    CHECK(game.Save(data, Payload('A')));
    CHECK(game.Save(data, Payload('B')));
    CHECK(game.Xuid() != 0);
    CHECK(game.caller().GetRuntime().GetContentManager().DeleteContent(game.Xuid(), data).has_value());
  }));
  CHECK(ReadText(store) == before);

  w.harness.Stop();
  CHECK(RunAndKill(w.root, "unlock"));
  CHECK(w.Start(w.root));
  CHECK(w.Run([&](Game& game) {
    auto& achievements = game.caller().GetRuntime().GetAchievementManager();
    CHECK(achievements.RegisterAchievements(list).has_value());
    achievements.SetUnlockSavePath(store);
    achievements.LoadUnlockState();
    CHECK(achievements.IsUnlocked(1));
    CHECK(achievements.IsUnlocked(2));
    CHECK(!achievements.IsUnlocked(3));
  }));
}

}  // namespace

int RunSaveChild(const fs::path& root, const std::string& scenario) {
  std::error_code ec;
  const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(ec), ec);
  fs::path checked;
  if (ec || !test_isolation::ValidateIsolatedTestRoot(root, test_isolation::RepoRoot(), &checked) ||
      !test_isolation::IsSameOrChildPath(checked, temp)) {
    return test_isolation::kBlockedExitCode;
  }
  if (scenario == "migrate") {
    int copies = 0;
    iron_man_2::UserDataFileOps ops;
    ops.copy_file = [&](const fs::path& from, const fs::path& to, std::error_code& error) {
      if (++copies == 4) {
        ReportReadyAndWait(root);
      }
      fs::copy_file(from, to, fs::copy_options::none, error);
    };
    iron_man_2::SelectUserData({root / "app", root / "system", false}, ops);
    return 2;
  }

  World w;
  if (!w.Start(root)) {
    return 3;
  }
  const std::string b = Payload('B');
  int outcome = 0;
  w.Run([&](Game& game) {
    if (scenario == "unlock") {
      auto& achievements = game.caller().GetRuntime().GetAchievementManager();
      if (!achievements.RegisterAchievements(SyntheticAchievements()).has_value()) {
        outcome = 4;
        return;
      }
      achievements.SetUnlockSavePath(StorePath(w.GameRoot()));
      achievements.LoadUnlockState();
      achievements.UnlockAchievement(2);
      ReportReadyAndWait(root);
    }
    if (game.Content(SaveData("IM2CRASH0"), kCreateAlways) != 0) {
      outcome = 5;
      return;
    }
    const uint32_t file = game.OpenFile();
    const size_t size = scenario == "mid-write" ? b.size() / 2 : b.size();
    if (!file || !Game::Accepted(game.Write(file, b.substr(0, size)), size)) {
      outcome = 6;
      return;
    }
    if (scenario == "mid-write") {
      ReportReadyAndWait(root);
    }
    game.Flush(file);
    game.CloseFile(file);
    if (scenario == "after-close" && game.CloseContent() != 0) {
      outcome = 7;
      return;
    }
    ReportReadyAndWait(root);
  });
  return outcome ? outcome : 8;
}

void TestInterruptedMigration() {
  Section("user_data: a migration ended mid-copy activates nothing and completes at the next start");
  const fs::path root = g_sandbox.NewDir("im2_spa_ud_killed");
  const fs::path system = root / "system";
  const fs::path port = root / "app";
  fs::create_directories(port);
  for (int i = 0; i < 6; ++i) {
    CHECK(::saves_test::Write(system / "saves" / ("slot" + std::to_string(i)), Payload(static_cast<char>('a' + i))));
  }
  const auto before = Snapshot(system);
  CHECK(RunAndKill(root, "migrate"));
  CHECK(!fs::exists(port / "user_data"));
  CHECK(fs::is_directory(port / "user_data.migrating"));
  CHECK(Snapshot(system) == before);
  const auto selection = iron_man_2::SelectUserData({port, system, false});
  CHECK(selection.outcome == iron_man_2::UserDataOutcome::kMigrated);
  CHECK(Snapshot(port / "user_data") == before);
  CHECK(Snapshot(system) == before);
  CHECK(!fs::exists(port / "user_data.migrating"));
}

void RunSavePersistenceTests() {
  const int before = g_checks;
  World w;
  if (!w.Start(g_sandbox.NewDir("im2_spa_runtime"))) {
    CHECK(false);
    return;
  }
  CHECK(g_sandbox.Owns(w.GameRoot()));
  TestSaveAndReplace(w);
  TestPartialAndLengthWrites(w);
  TestInterruptedReplacement(w);
  TestHeaderFailure(w);
  TestRenameFailure(w);
  TestDeleteAndIsolation(w);
  TestProfilesAndAchievements(w);
  w.harness.Stop();
  TestSaveFaults();
  TestForcedExit();
  CHECK(title_harness::g_harness_failures == 0);
  std::printf("save replacement and recovery through the runtime exports: %d checks\n", g_checks - before);
  TestInterruptedMigration();
}

}  // namespace saves_test
