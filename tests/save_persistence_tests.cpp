// Save and achievement persistence through the patched runtime's own XAM and file system exports, with real files,
// faults at the host file boundary and forced exits of a child of this process. All saves are synthetic.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/devices/host_path_file.h>
#include <rex/filesystem/vfs.h>
#include <rex/logging/api.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/info/file.h>
#include <rex/system/user_module.h>
#include <rex/system/xam/app_manager.h>
#include <rex/system/xfile.h>
#include <rex/system/xio.h>

#include "achievement_list.h"
#include "achievement_notice.h"
#include "save_persistence_tests.h"
#include "saves_test_support.h"
#include "test_process.h"
#include "user_data.h"

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace rex::kernel::xam {
u32 XamContentCreateInternal_entry(mapped_string root_name, mapped_void content_data_ptr, u32 flags,
                                   mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr, u32 cache_size,
                                   u64 content_size, mapped_void overlapped_ptr);
u32 XamContentClose_entry(mapped_string root_name, mapped_void overlapped_ptr);
u32 XamContentCreateEnumerator_entry(u32 user_index, u32 device_id, u32 content_type, u32 content_flags,
                                     u32 items_per_enumerate, mapped_u32 buffer_size_ptr, mapped_u32 handle_out);
u32 XamEnumerate_entry(u32 handle, u32 flags, mapped_void buffer, u32 buffer_length, mapped_u32 items_returned,
                       ppc_ptr_t<rex::system::XAM_OVERLAPPED> overlapped);
}  // namespace rex::kernel::xam

namespace rex::kernel::xboxkrnl {
u32 NtCreateFile_entry(mapped_u32 handle_out, u32 desired_access,
                       ppc_ptr_t<rex::system::X_OBJECT_ATTRIBUTES> object_attrs,
                       ppc_ptr_t<rex::system::X_IO_STATUS_BLOCK> io_status_block, mapped_u64 allocation_size_ptr,
                       u32 file_attributes, u32 share_access, u32 creation_disposition, u32 create_options);
u32 NtReadFile_entry(u32 file_handle, u32 event_handle, mapped_void apc_routine_ptr, mapped_void apc_context,
                     ppc_ptr_t<rex::system::X_IO_STATUS_BLOCK> io_status_block, mapped_void buffer, u32 buffer_length,
                     mapped_u64 byte_offset_ptr);
u32 NtWriteFile_entry(u32 file_handle, u32 event_handle, u32 apc_routine, mapped_void apc_context,
                      ppc_ptr_t<rex::system::X_IO_STATUS_BLOCK> io_status_block, mapped_void buffer,
                      u32 buffer_length, mapped_u64 byte_offset_ptr);
u32 NtSetInformationFile_entry(u32 file_handle, ppc_ptr_t<rex::system::X_IO_STATUS_BLOCK> io_status_block,
                               mapped_void info_ptr, u32 info_length, u32 info_class);
u32 NtFlushBuffersFile_entry(u32 file_handle, ppc_ptr_t<rex::system::X_IO_STATUS_BLOCK> io_status_block_ptr);
u32 NtClose_entry(u32 handle);
}  // namespace rex::kernel::xboxkrnl

namespace saves_test {
namespace {

namespace kxam = rex::kernel::xam;
namespace krnl = rex::kernel::xboxkrnl;
namespace process = iron_man_2::test_process;
using rex::filesystem::FileAccess;
using rex::filesystem::FileHandle;
using rex::system::X_IO_STATUS_BLOCK;
using rex::system::xam::ContentManager;
using rex::system::xam::XCONTENT_AGGREGATE_DATA;
using namespace std::chrono_literals;

constexpr uint32_t kCreateAlways = 2;
constexpr uint32_t kOpenExisting = 3;
constexpr uint32_t kTruncateExisting = 5;
constexpr uint32_t kNtOpen = 1;
constexpr uint32_t kNtOverwriteIf = 5;
constexpr uint32_t kNonDirectory = 0x40;
constexpr uint32_t kSynchronous = 0x20;
constexpr uint32_t kNoBuffering = 0x08;
constexpr uint32_t kEndOfFileClass = 20;
// What the game writes in one request.
constexpr uint32_t kSaveSize = 0x20000;
constexpr char kRoot[] = "save";
constexpr char kFile[] = "IM2.SAV";
constexpr uint32_t kXgiApp = 0xFB;
constexpr uint32_t kXgiWriteAchievements = 0x000B0008;
constexpr const char* kReadyFile = "child_ready.txt";

std::string Payload(char seed, size_t size = kSaveSize) {
  std::string bytes(size, '\0');
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<char>((i * 7 + (i >> 8) + static_cast<unsigned char>(seed)) & 0xFF);
  }
  return bytes;
}

fs::path PackagePath(const Harness& h, const XCONTENT_AGGREGATE_DATA& data) {
  char xuid[17];
  char title[9];
  const uint64_t owner = static_cast<uint64_t>(data.xuid) ? static_cast<uint64_t>(data.xuid)
                                                          : h.kernel().user_profile()->xuid();
  std::snprintf(xuid, sizeof(xuid), "%016llX", static_cast<unsigned long long>(owner));
  std::snprintf(title, sizeof(title), "%08X", static_cast<uint32_t>(data.title_id));
  return h.user / xuid / title / "00000001" / data.file_name();
}

fs::path HeaderPath(const Harness& h, const XCONTENT_AGGREGATE_DATA& data) {
  const fs::path package = PackagePath(h, data);
  return package.parent_path().parent_path() / "Headers" / "00000001" / (data.file_name() + ".header");
}

fs::path Suffixed(const fs::path& path, const char* suffix) {
  fs::path result = path;
  result += suffix;
  return result;
}

bool NothingSetAside(const Harness& h) {
  return FilesEndingWith(h.user, ".rex-previous").empty() && FilesEndingWith(h.user, ".rex-discard").empty();
}

struct IoResult {
  uint32_t returned = 0;
  uint32_t status = 0;
  uint32_t bytes = 0;
};

// The calls the game's save code makes, through the runtime's exports.
class Game {
 public:
  explicit Game(Harness& h) : h_(h) {}

  X_RESULT Content(const XCONTENT_AGGREGATE_DATA& data, uint32_t flags, const char* root = kRoot) {
    auto guest = h_.Alloc<void>(sizeof(data));
    std::memcpy(guest.host_address(), &data, sizeof(data));
    return kxam::XamContentCreateInternal_entry(Text(root), guest, flags, h_.Alloc<rex::be_u32>(4),
                                                h_.Alloc<rex::be_u32>(4), 0, 0, nullptr);
  }

  X_RESULT CloseContent(const char* root = kRoot) { return kxam::XamContentClose_entry(Text(root), nullptr); }

  // Zero when the file cannot be opened.
  uint32_t OpenFile(const char* file = kFile, const char* root = kRoot, uint32_t access = FileAccess::kGenericWrite,
                    uint32_t disposition = kNtOverwriteIf, uint32_t options = kNonDirectory | kNoBuffering) {
    const std::string path = std::string(root) + ":\\" + file;
    auto text = Text(path.c_str());
    auto name = h_.Alloc<rex::system::X_ANSI_STRING>(sizeof(rex::system::X_ANSI_STRING));
    name->length = static_cast<uint16_t>(path.size());
    name->maximum_length = static_cast<uint16_t>(path.size() + 1);
    name->pointer = text.guest_address();
    auto attributes = h_.Alloc<rex::system::X_OBJECT_ATTRIBUTES>(sizeof(rex::system::X_OBJECT_ATTRIBUTES));
    attributes->name_ptr = name.guest_address();
    auto handle = h_.Alloc<rex::be_u32>(4);
    const uint32_t status = krnl::NtCreateFile_entry(handle, access, attributes, StatusBlock(), nullptr, 0x80, 0,
                                                     disposition, options);
    return status == X_STATUS_SUCCESS ? static_cast<uint32_t>(*handle) : 0;
  }

  IoResult Write(uint32_t handle, const std::string& bytes, uint64_t offset = 0) {
    auto buffer = h_.Alloc<void>(static_cast<uint32_t>(bytes.size()));
    std::memcpy(buffer.host_address(), bytes.data(), bytes.size());
    auto block = StatusBlock();
    IoResult result;
    result.returned = krnl::NtWriteFile_entry(handle, 0, 0, nullptr, block, buffer,
                                              static_cast<uint32_t>(bytes.size()), Offset(offset));
    result.status = block->status;
    result.bytes = block->information;
    return result;
  }

  std::string Read(uint32_t handle, uint32_t size) {
    auto buffer = h_.Alloc<void>(size);
    auto block = StatusBlock();
    krnl::NtReadFile_entry(handle, 0, nullptr, nullptr, block, buffer, size, Offset(0));
    if (static_cast<uint32_t>(block->status) != X_STATUS_SUCCESS) {
      return {};
    }
    return std::string(static_cast<const char*>(buffer.host_address()), static_cast<uint32_t>(block->information));
  }

  uint32_t SetEndOfFile(uint32_t handle, uint64_t length) {
    auto record = h_.Alloc<void>(sizeof(rex::system::X_FILE_END_OF_FILE_INFORMATION));
    record.as<rex::system::X_FILE_END_OF_FILE_INFORMATION*>()->end_of_file = length;
    return krnl::NtSetInformationFile_entry(handle, StatusBlock(), record,
                                            sizeof(rex::system::X_FILE_END_OF_FILE_INFORMATION),
                                            kEndOfFileClass);
  }

  uint32_t Flush(uint32_t handle) { return krnl::NtFlushBuffersFile_entry(handle, StatusBlock()); }

  void CloseFile(uint32_t handle) { CHECK(krnl::NtClose_entry(handle) == X_STATUS_SUCCESS); }

  // Writes `bytes` into the open content and closes the file, leaving the content open.
  bool WriteFile(const std::string& bytes, const char* root = kRoot) {
    const uint32_t handle = OpenFile(kFile, root);
    if (!handle) {
      return false;
    }
    const IoResult written = Write(handle, bytes);
    CloseFile(handle);
    return written.returned == X_STATUS_PENDING && written.status == X_STATUS_SUCCESS && written.bytes == bytes.size();
  }

  bool Save(const XCONTENT_AGGREGATE_DATA& data, const std::string& bytes) {
    return Content(data, kCreateAlways) == X_ERROR_SUCCESS && WriteFile(bytes) && CloseContent() == X_ERROR_SUCCESS;
  }

  // Empty when the save cannot be opened and read.
  std::string Load(const XCONTENT_AGGREGATE_DATA& data) {
    if (Content(data, kOpenExisting) != X_ERROR_SUCCESS) {
      return {};
    }
    std::string bytes;
    if (const uint32_t handle =
            OpenFile(kFile, kRoot, FileAccess::kGenericRead, kNtOpen, kNonDirectory | kSynchronous)) {
      bytes = Read(handle, kSaveSize + 1);
      CloseFile(handle);
    }
    CHECK(CloseContent() == X_ERROR_SUCCESS);
    return bytes;
  }

 private:
  rex::MappedPtr<char> Text(const char* text) {
    auto guest = h_.Alloc<char>(static_cast<uint32_t>(std::strlen(text) + 1));
    std::memcpy(guest.host_address(), text, std::strlen(text));
    return guest;
  }
  rex::MappedPtr<X_IO_STATUS_BLOCK> StatusBlock() { return h_.Alloc<X_IO_STATUS_BLOCK>(sizeof(X_IO_STATUS_BLOCK)); }
  rex::MappedPtr<rex::be_u64> Offset(uint64_t value) {
    auto offset = h_.Alloc<rex::be_u64>(8);
    *offset = value;
    return offset;
  }

  Harness& h_;
};

enum class Fault { kShortWrite, kFailedWrite, kFailedSetLength };

// The host file below a real runtime file, misbehaving in one way.
class FaultyHandle final : public FileHandle {
 public:
  FaultyHandle(const fs::path& path, std::unique_ptr<FileHandle> real, Fault fault)
      : FileHandle(path), real_(std::move(real)), fault_(fault) {}

  bool Read(size_t offset, void* buffer, size_t length, size_t* done) override {
    return real_->Read(offset, buffer, length, done);
  }
  bool Write(size_t offset, const void* buffer, size_t length, size_t* done) override {
    if (fault_ == Fault::kShortWrite) {
      return real_->Write(offset, buffer, length / 2, done);
    }
    if (fault_ == Fault::kFailedWrite) {
      real_->Write(offset, buffer, length / 4, done);
      *done = 0;
      return false;
    }
    return real_->Write(offset, buffer, length, done);
  }
  bool SetLength(size_t length) override { return fault_ != Fault::kFailedSetLength && real_->SetLength(length); }
  void Flush() override { real_->Flush(); }

 private:
  std::unique_ptr<FileHandle> real_;
  Fault fault_;
};

// A guest handle on an existing file of the open content whose host side has `fault`.
uint32_t OpenFaulty(Harness& h, Game& game, Fault fault) {
  const uint32_t created = game.OpenFile();
  if (!created) {
    return 0;
  }
  game.CloseFile(created);
  auto* entry = static_cast<rex::filesystem::HostPathEntry*>(
      h.kernel().file_system()->ResolvePath(std::string(kRoot) + ":\\" + kFile));
  if (!entry || !g_sandbox.Owns(entry->host_path())) {
    return 0;
  }
  const uint32_t access = FileAccess::kGenericWrite | FileAccess::kFileWriteData;
  auto real = FileHandle::OpenExisting(entry->host_path(), access, true);
  if (!real) {
    return 0;
  }
  auto* file = new rex::filesystem::HostPathFile(
      access, entry, std::make_unique<FaultyHandle>(entry->host_path(), std::move(real), fault));
  auto object = rex::system::object_ref<rex::system::XFile>(new rex::system::XFile(&h.kernel(), file, false));
  return object->handle();
}

// Makes the operating system itself refuse writes to `file` past `limit` bytes, as a full disk would.
class DiskRefusal {
 public:
  DiskRefusal(const fs::path& file, uint32_t limit) {
#if defined(_WIN32)
    file_ = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    OVERLAPPED range{};
    range.Offset = limit;
    engaged_ = file_ != INVALID_HANDLE_VALUE &&
               LockFileEx(file_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 0x40000000, 0, &range);
#else
    static_cast<void>(file);
    engaged_ = getrlimit(RLIMIT_FSIZE, &before_) == 0;
    handler_ = std::signal(SIGXFSZ, SIG_IGN);
    rlimit limited = before_;
    limited.rlim_cur = limit;
    engaged_ = engaged_ && setrlimit(RLIMIT_FSIZE, &limited) == 0;
#endif
  }
  ~DiskRefusal() {
#if defined(_WIN32)
    if (file_ != INVALID_HANDLE_VALUE) {
      CloseHandle(file_);
    }
#else
    setrlimit(RLIMIT_FSIZE, &before_);
    std::signal(SIGXFSZ, handler_);
#endif
  }
  DiskRefusal(const DiskRefusal&) = delete;
  DiskRefusal& operator=(const DiskRefusal&) = delete;
  bool engaged() const { return engaged_; }

 private:
  bool engaged_ = false;
#if defined(_WIN32)
  HANDLE file_ = INVALID_HANDLE_VALUE;
#else
  rlimit before_{};
  void (*handler_)(int) = SIG_DFL;
#endif
};

// Permission faults do not apply to the superuser.
bool PermissionsAreEnforced() {
#if defined(_WIN32)
  return true;
#else
  return geteuid() != 0;
#endif
}

void ExpectKeptA(Harness& h, Game& game, const XCONTENT_AGGREGATE_DATA& data, const std::string& a) {
  CHECK(game.Load(data) == a);
  CHECK(NothingSetAside(h));
}

void TestSaveAndReplace(Harness& h) {
  Section("save A is created through the exports, survives a new runtime and reads back byte for byte");
  const auto data = SaveData("IM2REAL0");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  {
    Game game(h);
    CHECK(game.Save(data, a));
    CHECK(g_sandbox.Owns(PackagePath(h, data)));
    CHECK(ReadText(PackagePath(h, data) / kFile) == a);
    CHECK(fs::is_regular_file(HeaderPath(h, data)));
  }
  CHECK(h.StartIn(h.root));
  Game game(h);
  CHECK(game.Load(data) == a);

  Section("a replacement whose every write succeeds replaces save A with save B");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  const uint32_t file = game.OpenFile();
  CHECK(file != 0);
  const IoResult written = game.Write(file, b);
  CHECK(written.returned == X_STATUS_PENDING && written.status == X_STATUS_SUCCESS && written.bytes == b.size());
  CHECK(game.Flush(file) == X_STATUS_SUCCESS);
  game.CloseFile(file);
  CHECK(game.CloseContent() == X_ERROR_SUCCESS);
  CHECK(game.Load(data) == b);
  CHECK(NothingSetAside(h));

  Section("TRUNCATE_EXISTING replaces under the same rules, and an unwritten replacement is a valid one");
  CHECK(game.Content(data, kTruncateExisting) == X_ERROR_SUCCESS);
  CHECK(game.WriteFile(a));
  CHECK(game.CloseContent() == X_ERROR_SUCCESS);
  CHECK(game.Load(data) == a);
  CHECK(game.Content(SaveData("IM2NOSUCH"), kTruncateExisting) == X_ERROR_PATH_NOT_FOUND);
}

void TestWriteFaults(Harness& h) {
  Section("a write the operating system refuses halfway fails the close and keeps save A");
  const auto data = SaveData("IM2REAL1");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  Game game(h);
  CHECK(game.Save(data, a));
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  uint32_t file = game.OpenFile();
  CHECK(file != 0);
  {
    DiskRefusal refusal(PackagePath(h, data) / kFile, kSaveSize / 2);
    CHECK(refusal.engaged());
    const IoResult first = game.Write(file, b.substr(0, kSaveSize / 2), 0);
    CHECK(first.status == X_STATUS_SUCCESS && first.bytes == kSaveSize / 2);
    const IoResult second = game.Write(file, b.substr(kSaveSize / 2), kSaveSize / 2);
    CHECK(second.returned == X_STATUS_PENDING);
    CHECK(second.status != X_STATUS_SUCCESS);
  }
  game.CloseFile(file);
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  ExpectKeptA(h, game, data, a);

  for (const Fault fault : {Fault::kShortWrite, Fault::kFailedWrite}) {
    Section(fault == Fault::kShortWrite ? "a short write reported as success fails the close and keeps save A"
                                        : "a write that fails after part of the data fails the close and keeps save A");
    CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
    file = OpenFaulty(h, game, fault);
    CHECK(file != 0);
    const IoResult result = game.Write(file, b);
    CHECK((result.status == X_STATUS_SUCCESS) == (fault == Fault::kShortWrite));
    CHECK(result.bytes < b.size());
    game.CloseFile(file);
    CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
    ExpectKeptA(h, game, data, a);
  }

  Section("a failed change of length fails the close and keeps save A");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  file = OpenFaulty(h, game, Fault::kFailedSetLength);
  CHECK(file != 0);
  CHECK(game.Write(file, b).status == X_STATUS_SUCCESS);
  CHECK(game.SetEndOfFile(file, 16) != X_STATUS_SUCCESS);
  game.CloseFile(file);
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  ExpectKeptA(h, game, data, a);

  if (!PermissionsAreEnforced()) {
    std::printf("  SKIPPED permission faults: the superuser ignores them\n");
    return;
  }

  Section("a file that cannot be created inside the new content fails the close and keeps save A");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  const fs::path refused = PackagePath(h, data) / "locked.bin";
  CHECK(::saves_test::Write(refused, "occupied"));
  fs::permissions(refused, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                  fs::perm_options::remove);
  CHECK(game.OpenFile("locked.bin") == 0);
  fs::permissions(refused, fs::perms::owner_write, fs::perm_options::add);
  CHECK(game.WriteFile(b));
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  ExpectKeptA(h, game, data, a);

  Section("new content that cannot be flushed to the disk fails the close and keeps save A");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  CHECK(game.WriteFile(b));
  const fs::path unflushable = PackagePath(h, data) / kFile;
#if defined(_WIN32)
  const auto taken = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
#else
  const auto taken = fs::perms::all;
#endif
  fs::permissions(unflushable, taken, fs::perm_options::remove);
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  CHECK(game.Load(data) == a);
  for (const fs::path& left : FilesEndingWith(h.user, ".rex-discard")) {
    CHECK(g_sandbox.Owns(left));
    fs::permissions(left / kFile, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::add);
  }
  ContentManager sweeper(&h.kernel(), h.user);
  sweeper.ListContent(1, h.kernel().user_profile()->xuid(), rex::system::XContentType::kSavedGame, kTitleId);
  CHECK(NothingSetAside(h));
}

void TestHeaderFailure(Harness& h) {
  Section("a header that cannot be written refuses the replacement and keeps save A");
  const auto data = SaveData("IM2REAL2");
  const std::string a = Payload('A');
  Game game(h);
  CHECK(game.Save(data, a));
  const fs::path blocker = Suffixed(HeaderPath(h, data), ".tmp");
  CHECK(g_sandbox.Owns(blocker));
  fs::create_directories(blocker / "occupied");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_ACCESS_DENIED);
  CHECK(game.CloseContent() != X_ERROR_SUCCESS);
  fs::remove_all(blocker);
  ExpectKeptA(h, game, data, a);
  CHECK(fs::is_regular_file(HeaderPath(h, data)));
}

// Holds the set-aside copy in place, so that neither discarding nor restoring it can rename it.
class Pin {
 public:
  explicit Pin(const fs::path& folder) : folder_(folder) {
#if defined(_WIN32)
    file_ = CreateFileW((folder / kFile).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    engaged_ = file_ != INVALID_HANDLE_VALUE;
#else
    std::error_code ec;
    fs::permissions(folder.parent_path(), fs::perms::owner_write, fs::perm_options::remove, ec);
    engaged_ = !ec;
#endif
  }
  ~Pin() { Release(); }
  Pin(const Pin&) = delete;
  Pin& operator=(const Pin&) = delete;
  bool engaged() const { return engaged_; }
  void Release() {
    if (!engaged_) {
      return;
    }
    engaged_ = false;
#if defined(_WIN32)
    CloseHandle(file_);
#else
    std::error_code ec;
    fs::permissions(folder_.parent_path(), fs::perms::owner_write, fs::perm_options::add, ec);
#endif
  }

 private:
  fs::path folder_;
  bool engaged_ = false;
#if defined(_WIN32)
  HANDLE file_ = INVALID_HANDLE_VALUE;
#endif
};

void TestRenameAndRecoveryFailure(Harness& h) {
  if (!PermissionsAreEnforced()) {
    std::printf("  SKIPPED rename faults: the superuser ignores them\n");
    return;
  }
  Section("a commit and a recovery that cannot rename lose nothing, refuse to overwrite and succeed later");
  const auto data = SaveData("IM2REAL3");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  Game game(h);
  CHECK(game.Save(data, a));
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  CHECK(game.WriteFile(b));
  const fs::path previous = Suffixed(PackagePath(h, data), ".rex-previous");
  CHECK(g_sandbox.Owns(previous));
  Pin pin(previous);
  CHECK(pin.engaged());
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  CHECK(ReadText(previous / kFile) == a);
  CHECK(game.Content(data, kOpenExisting) != X_ERROR_SUCCESS);
  CHECK(game.Content(data, kCreateAlways) != X_ERROR_SUCCESS);
  CHECK(ReadText(previous / kFile) == a);
  pin.Release();
  ExpectKeptA(h, game, data, a);
}

void TestMountsAndRoots(Harness& h) {
  Section("two mounts of one replacement: nothing is decided before the last close, and one failure rolls back");
  const auto data = SaveData("IM2REAL4");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  Game game(h);
  CHECK(game.Save(data, a));
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  CHECK(game.Content(data, kCreateAlways, "other") != X_ERROR_SUCCESS);
  const uint32_t file = OpenFaulty(h, game, Fault::kFailedWrite);
  CHECK(file != 0);
  CHECK(game.Content(data, kOpenExisting, "second") == X_ERROR_SUCCESS);
  game.Write(file, b);
  game.CloseFile(file);
  CHECK(game.CloseContent() == X_ERROR_SUCCESS);
  CHECK(!FilesEndingWith(h.user, ".rex-previous").empty());
  CHECK(game.CloseContent("second") == X_ERROR_FUNCTION_FAILED);
  ExpectKeptA(h, game, data, a);

  Section("CREATE_ALWAYS on a root that was never closed keeps the last committed save");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  CHECK(game.WriteFile(b));
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  CHECK(ReadText(Suffixed(PackagePath(h, data), ".rex-previous") / kFile) == a);
  const uint32_t again = OpenFaulty(h, game, Fault::kShortWrite);
  CHECK(again != 0);
  game.Write(again, b);
  game.CloseFile(again);
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  ExpectKeptA(h, game, data, a);

  Section("deleting a save with a set-aside copy leaves nothing behind");
  CHECK(game.Content(data, kCreateAlways) == X_ERROR_SUCCESS);
  CHECK(h.kernel().content_manager()->UnmountAndDeleteContent(h.kernel().user_profile()->xuid(), data) ==
        X_ERROR_SUCCESS);
  CHECK(!fs::exists(PackagePath(h, data)));
  CHECK(NothingSetAside(h));
}

void TestIsolation(Harness& h) {
  Section("saves of another profile and another title are separate, also while one is being replaced");
  const auto mine = SaveData("IM2REAL5");
  auto other_profile = SaveData("IM2REAL5");
  other_profile.xuid = 0xE0000A1B2C3D4E5Full;
  const auto other_title = SaveData("IM2REAL5", kOtherTitleId);
  Game game(h);
  CHECK(game.Save(mine, Payload('1')));
  CHECK(game.Save(other_profile, Payload('2')));
  CHECK(game.Save(other_title, Payload('3')));
  CHECK(PackagePath(h, mine) != PackagePath(h, other_profile));
  CHECK(PackagePath(h, mine) != PackagePath(h, other_title));
  CHECK(game.Content(mine, kCreateAlways) == X_ERROR_SUCCESS);
  const uint32_t file = OpenFaulty(h, game, Fault::kFailedWrite);
  CHECK(file != 0);
  game.Write(file, Payload('X'));
  game.CloseFile(file);
  CHECK(ReadText(PackagePath(h, other_profile) / kFile) == Payload('2'));
  CHECK(ReadText(PackagePath(h, other_title) / kFile) == Payload('3'));
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  CHECK(game.Load(mine) == Payload('1'));
  CHECK(game.Load(other_profile) == Payload('2'));
  CHECK(game.Load(other_title) == Payload('3'));
}

// One recovery, then a second that must change nothing.
void RecoverAndCompare(Harness& h, const XCONTENT_AGGREGATE_DATA& data, const std::string& expected,
                       const std::u16string& display) {
  Game game(h);
  CHECK(game.Load(data) == expected);
  const uint64_t xuid = h.kernel().user_profile()->xuid();
  const auto list = [&] {
    ContentManager content(&h.kernel(), h.user);
    CHECK(content.ContentExists(xuid, data));
    return content.ListContent(1, xuid, rex::system::XContentType::kSavedGame, kTitleId);
  };
  const auto listed = list();
  const auto matches = [&](const auto& item) { return item.file_name() == data.file_name(); };
  const auto found = std::find_if(listed.begin(), listed.end(), matches);
  CHECK(found != listed.end() && found->display_name() == display);
  CHECK(std::count_if(listed.begin(), listed.end(), matches) == 1);
  const auto recovered = Snapshot(h.user);
  list();
  CHECK(game.Load(data) == expected);
  CHECK(Snapshot(h.user) == recovered);
  CHECK(!fs::exists(Suffixed(PackagePath(h, data), ".rex-previous")));
  CHECK(!fs::exists(Suffixed(PackagePath(h, data), ".rex-discard")));
}

void TestInterruptedRecovery(Harness& h) {
  Section("a recovery or a commit stopped between any two of its renames is finished by the next lookup");
  const auto a_data = SaveData("IM2REAL6", kTitleId, u"Save A");
  const auto b_data = SaveData("IM2REAL6", kTitleId, u"Save B");
  const std::string a = Payload('A');
  const std::string b = Payload('B');
  const fs::path package = PackagePath(h, a_data);
  const fs::path header = HeaderPath(h, a_data);
  const fs::path previous = Suffixed(package, ".rex-previous");
  const fs::path discard = Suffixed(package, ".rex-discard");
  const fs::path previous_header = Suffixed(header, ".rex-previous");
  CHECK(g_sandbox.Owns(package) && g_sandbox.Owns(header));
  Game game(h);

  for (int stopped_after = 0; stopped_after <= 3; ++stopped_after) {
    CHECK(game.Save(a_data, a));
    const std::string header_a = ReadText(header);
    CHECK(game.Save(b_data, b));
    const std::string header_b = ReadText(header);
    // What a replacement of A by B leaves on disk, advanced through the first steps of the recovery.
    fs::create_directories(previous);
    CHECK(::saves_test::Write(previous / kFile, a));
    CHECK(::saves_test::Write(previous_header, header_a));
    CHECK(::saves_test::Write(header, header_b));
    if (stopped_after >= 1) {
      fs::rename(package, discard);
    }
    if (stopped_after >= 2) {
      fs::rename(previous_header, header);
    }
    if (stopped_after >= 3) {
      fs::rename(previous, package);
    }
    RecoverAndCompare(h, a_data, a, u"Save A");
  }

  Section("once the commit rename happened the new save stays, and old leftovers never come back");
  CHECK(game.Save(a_data, a));
  const std::string header_a = ReadText(header);
  CHECK(game.Save(b_data, b));
  fs::create_directories(discard);
  CHECK(::saves_test::Write(discard / kFile, a));
  CHECK(::saves_test::Write(previous_header, header_a));
  RecoverAndCompare(h, b_data, b, u"Save B");

  CHECK(::saves_test::Write(previous_header, header_a));
  CHECK(game.Content(a_data, kCreateAlways) == X_ERROR_SUCCESS);
  const uint32_t file = OpenFaulty(h, game, Fault::kFailedWrite);
  CHECK(file != 0);
  game.Write(file, a);
  game.CloseFile(file);
  CHECK(game.CloseContent() == X_ERROR_FUNCTION_FAILED);
  RecoverAndCompare(h, b_data, b, u"Save B");
}

// --- forced exits: a child of this process is ended while it holds unfinished work ---

[[noreturn]] void ReportReadyAndWait(const fs::path& root) {
  const fs::path ready = root / kReadyFile;
  const fs::path partial = root / "child_ready.tmp";
  std::ofstream(partial, std::ios::binary) << process::ProcessId();
  std::error_code ec;
  fs::rename(partial, ready, ec);
  // The parent ends this process; the limit covers a parent that is gone.
  std::this_thread::sleep_for(45s);
  std::_Exit(99);
}

// True when the child reached its stopping point and was ended there, by this process.
bool RunAndKill(const fs::path& root, const char* scenario) {
  std::error_code ec;
  fs::remove(root / kReadyFile, ec);
  process::OwnedChild child({"--save-child", root, scenario});
  const auto deadline = std::chrono::steady_clock::now() + 30s;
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

void Unlock(Harness& h, uint32_t id) {
  auto entry = h.Alloc<uint8_t>(8);
  rex::memory::store_and_swap<uint32_t>(entry.host_address() + 4, id);
  auto message = h.Alloc<uint8_t>(8);
  rex::memory::store_and_swap<uint32_t>(message.host_address(), 1);
  rex::memory::store_and_swap<uint32_t>(message.host_address() + 4, entry.guest_address());
  CHECK(h.kernel().app_manager()->DispatchMessageSync(kXgiApp, kXgiWriteAchievements, message.guest_address(), 8) ==
        X_E_SUCCESS);
}

// The way the game and the launcher get their achievements: the runtime loads the XEX from the game folder.
bool LoadTitle(Harness& h) {
  std::error_code ec;
  const fs::path copy = h.game / "default.xex";
  if (!fs::exists(copy)) {
    if (!test_isolation::IsSameOrChildPath(copy, h.root)) {
      return false;
    }
    fs::copy_file(IM2_XEX_FILE, copy, ec);
    if (ec) {
      return false;
    }
  }
  return h.runtime->LoadXexImage("game:\\default.xex") == X_STATUS_SUCCESS;
}

struct Earned {
  size_t total = 0;
  size_t unlocked = 0;
  int gamerscore = 0;
};

Earned Tally(const rex::system::AchievementManager& manager) {
  const auto summary = iron_man_2::Summarize(iron_man_2::ListAchievements(manager));
  return {static_cast<size_t>(summary.total), static_cast<size_t>(summary.unlocked),
          static_cast<int>(summary.earned_gamerscore)};
}

void TestForcedExit() {
  const fs::path root = g_sandbox.NewDir("im2_spa_forced_exit");
  const auto data = SaveData("IM2CRASH0");
  const std::string a = Payload('A');
  Harness h;
  const auto restart = [&] { return h.StartIn(root); };
  CHECK(restart());
  {
    Game game(h);
    CHECK(game.Save(data, a));
  }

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
    h.runtime.reset();
    CHECK(RunAndKill(root, item.scenario));
    CHECK(restart());
    Game game(h);
    ContentManager lister(&h.kernel(), h.user);
    const auto listed = lister.ListContent(1, h.kernel().user_profile()->xuid(),
                                           rex::system::XContentType::kSavedGame, kTitleId);
    CHECK(listed.size() == 1 && listed[0].file_name() == data.file_name());
    CHECK(game.Load(data) == Payload(item.expected));
    CHECK(NothingSetAside(h));
    CHECK(game.Save(data, a));
  }
}

void TestAchievementPersistence() {
  Section("achievements loaded from the XEX persist per title in user_data across runtimes and a forced exit");
  const fs::path root = g_sandbox.NewDir("im2_spa_achievements");
  Harness h;
  CHECK(h.StartIn(root));
  CHECK(LoadTitle(h));
  if (!h.kernel().GetExecutableModule()) {
    return;
  }
  CHECK(h.kernel().title_id() == kTitleId);
  const auto list = h.kernel().achievements().ListAchievements();
  CHECK(list.size() == 50);
  if (list.size() < 3) {
    return;
  }
  const fs::path store = h.user / "achievements" / "53450836.toml";
  CHECK(Tally(h.kernel().achievements()).unlocked == 0);

  iron_man_2::AchievementNoticeFilter filter;
  size_t notices = 0;
  size_t toasts = 0;
  bool notifications = false;
  auto listener = h.kernel().achievements().RegisterNotificationCallback([&](const rex::system::AchievementEvent& e) {
    ++notices;
    toasts += filter.Accept(e.achievement.id, notifications, toasts) ? 1 : 0;
  });
  Unlock(h, list[0].id);
  CHECK(notices == 1 && toasts == 0);
  CHECK(fs::is_regular_file(store));
  const Earned first = Tally(h.kernel().achievements());
  CHECK(first.total == 50 && first.unlocked == 1 && first.gamerscore == static_cast<int>(list[0].gamerscore));
  notifications = true;
  Unlock(h, list[0].id);
  CHECK(notices == 1 && toasts == 0);
  CHECK(Tally(h.kernel().achievements()).gamerscore == first.gamerscore);
  Unlock(h, list[1].id);
  CHECK(notices == 2 && toasts == 1);
  h.kernel().achievements().UnregisterCallback(listener);

  h.runtime.reset();
  CHECK(RunAndKill(root, "unlock"));

  Section("a second runtime on the same user_data, as the launcher builds, reads exactly what the game wrote");
  CHECK(h.StartIn(root));
  CHECK(LoadTitle(h));
  auto& manager = h.kernel().achievements();
  CHECK(manager.IsUnlocked(list[0].id) && manager.IsUnlocked(list[1].id) && manager.IsUnlocked(list[2].id));
  const Earned after = Tally(manager);
  CHECK(after.unlocked == 3);
  CHECK(after.gamerscore == static_cast<int>(list[0].gamerscore + list[1].gamerscore + list[2].gamerscore));
  size_t repeated = 0;
  listener = manager.RegisterNotificationCallback([&](const rex::system::AchievementEvent&) { ++repeated; });
  for (size_t i = 0; i < 3; ++i) {
    Unlock(h, list[i].id);
  }
  CHECK(repeated == 0);
  CHECK(Tally(manager).gamerscore == after.gamerscore);
  manager.UnregisterCallback(listener);

  Section("another user_data folder shares nothing, and the title's content is enumerated through the export");
  Game game(h);
  CHECK(game.Save(SaveData("IM2ENUM0"), Payload('E')));
  auto handle = h.Alloc<rex::be_u32>(4);
  auto size = h.Alloc<rex::be_u32>(4);
  CHECK(kxam::XamContentCreateEnumerator_entry(0, 1, 1, 0, 4, size, handle) == X_ERROR_SUCCESS);
  auto buffer = h.Alloc<void>(4 * sizeof(rex::system::xam::XCONTENT_DATA));
  auto items = h.Alloc<rex::be_u32>(4);
  CHECK(kxam::XamEnumerate_entry(*handle, 0, buffer, 4 * sizeof(rex::system::xam::XCONTENT_DATA), items, nullptr) ==
        X_ERROR_SUCCESS);
  CHECK(static_cast<uint32_t>(*items) >= 1);
  CHECK(buffer.as<rex::system::xam::XCONTENT_DATA*>()->file_name() == "IM2ENUM0");
  CHECK(krnl::NtClose_entry(*handle) == X_STATUS_SUCCESS);

  Harness other;
  h.runtime.reset();
  CHECK(other.Start());
  CHECK(LoadTitle(other));
  CHECK(Tally(other.kernel().achievements()).unlocked == 0);
  CHECK(Game(other).Load(SaveData("IM2ENUM0")).empty());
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

  Harness h;
  if (!h.StartIn(root)) {
    return 3;
  }
  if (scenario == "unlock") {
    if (!LoadTitle(h)) {
      return 4;
    }
    Unlock(h, h.kernel().achievements().ListAchievements().at(2).id);
    ReportReadyAndWait(root);
  }
  Game game(h);
  const std::string b = Payload('B');
  if (game.Content(SaveData("IM2CRASH0"), kCreateAlways) != X_ERROR_SUCCESS) {
    return 5;
  }
  const uint32_t file = game.OpenFile();
  const size_t size = scenario == "mid-write" ? b.size() / 2 : b.size();
  if (!file || game.Write(file, b.substr(0, size)).status != X_STATUS_SUCCESS) {
    return 6;
  }
  if (scenario == "mid-write") {
    ReportReadyAndWait(root);
  }
  game.Flush(file);
  game.CloseFile(file);
  if (scenario == "after-close" && game.CloseContent() != X_ERROR_SUCCESS) {
    return 7;
  }
  ReportReadyAndWait(root);
}

void RunSavePersistenceTests() {
  const int before = g_checks;
  Harness h;
  if (!h.Start()) {
    CHECK(false);
    return;
  }
  CHECK(g_sandbox.Owns(h.user) && g_sandbox.Owns(h.game) && g_sandbox.Owns(h.cache));
  TestSaveAndReplace(h);
  TestWriteFaults(h);
  TestHeaderFailure(h);
  TestRenameAndRecoveryFailure(h);
  TestMountsAndRoots(h);
  TestIsolation(h);
  TestInterruptedRecovery(h);
  h.runtime.reset();
  TestForcedExit();
  std::printf("save replacement and recovery through the runtime exports: %d checks\n", g_checks - before);
  TestAchievementPersistence();
  TestInterruptedMigration();
}

}  // namespace saves_test
