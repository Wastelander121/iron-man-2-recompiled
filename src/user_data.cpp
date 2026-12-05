#include "user_data.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>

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
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace iron_man_2 {
namespace {

constexpr char kPortableFolder[] = "user_data";
constexpr char kStagingSuffix[] = ".migrating";
constexpr char kWriteProbe[] = ".write_test";
constexpr char kCacheFolder[] = "cache";

std::string Reason(const char* step, const std::error_code& ec) {
  return ec ? std::string(step) + ": " + ec.message() : std::string(step);
}

// At the top of a user data folder: what the runtime rebuilds and the probe of CanWrite.
bool IsDisposable(const fs::path& name) {
  return name == kCacheFolder || name == kWriteProbe;
}

// True for anything but folders; also when the folder cannot be read, so that it is never mistaken for empty.
bool HoldsPlayerData(const fs::path& folder) {
  std::error_code ec;
  for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    if (it.depth() == 0 && IsDisposable(it->path().filename())) {
      it.disable_recursion_pending();
      continue;
    }
    std::error_code entry_ec;
    if (it->symlink_status(entry_ec).type() != fs::file_type::directory || entry_ec) {
      return true;
    }
  }
  return bool(ec);
}

bool CanWrite(const fs::path& folder) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  if (ec || !fs::is_directory(folder, ec)) {
    return false;
  }
  const fs::path probe = folder / kWriteProbe;
  {
    std::ofstream file(probe, std::ios::binary | std::ios::trunc);
    file << 'x';
    file.flush();
    if (!file) {
      return false;
    }
  }
  fs::remove(probe, ec);
  return true;
}

struct TreeEntry {
  fs::file_type type = fs::file_type::none;
  std::uintmax_t size = 0;
  bool operator==(const TreeEntry&) const = default;
};
using TreeListing = std::map<fs::path, TreeEntry>;

bool ListTree(const fs::path& root, TreeListing& listing, std::error_code& ec) {
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (it.depth() == 0 && IsDisposable(it->path().filename())) {
      it.disable_recursion_pending();
      continue;
    }
    const fs::file_status status = it->symlink_status(ec);
    if (ec) {
      return false;
    }
    TreeEntry entry{status.type(), 0};
    if (fs::is_regular_file(status)) {
      entry.size = it->file_size(ec);
      if (ec) {
        return false;
      }
    }
    listing[it->path().lexically_relative(root)] = entry;
  }
  return !ec;
}

bool CopyTree(const fs::path& from, const fs::path& to, bool top, const UserDataFileOps& ops, std::error_code& ec) {
  fs::create_directory(to, ec);
  if (ec) {
    return false;
  }
  for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
    if (top && IsDisposable(it->path().filename())) {
      continue;
    }
    const fs::path target = to / it->path().filename();
    const fs::file_status status = it->symlink_status(ec);
    if (!ec) {
      if (fs::is_directory(status)) {
        CopyTree(it->path(), target, false, ops, ec);
      } else if (fs::is_symlink(status)) {
        fs::copy_symlink(it->path(), target, ec);
      } else if (fs::is_regular_file(status)) {
        ops.copy_file(it->path(), target, ec);
      } else {
        ec = std::make_error_code(std::errc::not_supported);
      }
    }
    // increment() clears the code, so a failed entry has to stop the loop here.
    if (ec) {
      return false;
    }
  }
  return !ec;
}

bool SameBytes(const fs::path& first, const fs::path& second) {
  std::ifstream a(first, std::ios::binary);
  std::ifstream b(second, std::ios::binary);
  std::vector<char> left(64 * 1024);
  std::vector<char> right(left.size());
  while (a && b) {
    a.read(left.data(), std::streamsize(left.size()));
    b.read(right.data(), std::streamsize(right.size()));
    if (a.gcount() != b.gcount() || std::memcmp(left.data(), right.data(), size_t(a.gcount())) != 0) {
      return false;
    }
  }
  return a.eof() && b.eof() && !a.bad() && !b.bad();
}

// The copy is complete, identical and on the disk, or the reason it is not.
std::string CopyVerified(const fs::path& from, const fs::path& to, const UserDataFileOps& ops) {
  std::error_code ec;
  if (!CopyTree(from, to, true, ops, ec)) {
    return Reason("cannot copy the data", ec);
  }
  TreeListing original;
  TreeListing copy;
  if (!ListTree(from, original, ec) || !ListTree(to, copy, ec)) {
    return Reason("cannot verify the copy", ec);
  }
  if (original != copy) {
    return "the copy does not match the original";
  }
  for (const auto& [name, entry] : copy) {
    if (entry.type == fs::file_type::regular && !SameBytes(from / name, to / name)) {
      return "the copy does not match the original";
    }
    if ((entry.type == fs::file_type::regular || entry.type == fs::file_type::directory) && !ops.flush(to / name)) {
      return "cannot write the copy to the disk";
    }
  }
  return ops.flush(to) ? std::string() : "cannot write the copy to the disk";
}

bool IsWithin(const fs::path& child, const fs::path& parent) {
  std::error_code ec;
  const fs::path inner = fs::weakly_canonical(child, ec);
  if (ec) {
    return true;
  }
  const fs::path outer = fs::weakly_canonical(parent, ec);
  if (ec) {
    return true;
  }
  const fs::path relative = inner.lexically_relative(outer);
  return !relative.empty() && *relative.begin() != "..";
}

// Empty when `portable` holds a complete copy of the player's data. The system folder is only read.
std::string CopyIntoPlace(const fs::path& system, const fs::path& portable, const UserDataFileOps& ops) {
  if (IsWithin(portable, system) || IsWithin(system, portable)) {
    return "user_data and the system folder are inside one another";
  }
  std::error_code ec;
  const fs::file_status existing = fs::symlink_status(portable, ec);
  if (fs::exists(existing) && !fs::is_directory(existing)) {
    return "user_data exists and is not a folder";
  }
  fs::path staging = portable;
  staging += kStagingSuffix;
  const fs::file_status leftover = fs::symlink_status(staging, ec);
  if (fs::exists(leftover) && !fs::is_directory(leftover)) {
    return "user_data.migrating exists and is not a folder";
  }
  ops.remove_all(staging, ec);
  if (ec) {
    return Reason("cannot clear an earlier migration attempt", ec);
  }
  std::string failure = CopyVerified(system, staging, ops);
  if (failure.empty() && fs::exists(existing)) {
    ops.remove_all(portable, ec);
    if (ec) {
      failure = Reason("cannot clear the empty user_data folder", ec);
    }
  }
  if (failure.empty()) {
    ops.rename(staging, portable, ec);
    if (!ec) {
      ops.flush(portable.parent_path());
      return {};
    }
    failure = Reason("cannot activate the copied data", ec);
  }
  ops.remove_all(staging, ec);
  return failure;
}

}  // namespace

bool FlushUserDataPath(const fs::path& path) {
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  // NTFS journals folder entries; only file data needs flushing.
  if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    return true;
  }
  const bool read_only = (attributes & FILE_ATTRIBUTE_READONLY) != 0;
  if (read_only && !SetFileAttributesW(path.c_str(), attributes & ~DWORD(FILE_ATTRIBUTE_READONLY))) {
    return false;
  }
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  bool flushed = false;
  if (file != INVALID_HANDLE_VALUE) {
    flushed = FlushFileBuffers(file) != 0;
    flushed = CloseHandle(file) != 0 && flushed;
  }
  if (read_only) {
    flushed = SetFileAttributesW(path.c_str(), attributes) != 0 && flushed;
  }
  return flushed;
#else
  const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    return false;
  }
  const bool flushed = fsync(file) == 0;
  return close(file) == 0 && flushed;
#endif
}

UserDataSelection SelectUserData(const UserDataRequest& request, const UserDataFileOps& ops) {
  UserDataSelection selection;
  selection.portable = request.port_folder / kPortableFolder;
  selection.system = request.system;
  selection.root = request.system;
  if (request.explicit_root) {
    selection.outcome = UserDataOutcome::kExplicit;
    return selection;
  }

  std::error_code ec;
  const bool system_has_data = fs::is_directory(request.system, ec) && HoldsPlayerData(request.system);
  const bool portable_has_data = fs::is_directory(selection.portable, ec) && HoldsPlayerData(selection.portable);

  if (system_has_data && !portable_has_data) {
    selection.detail = CopyIntoPlace(request.system, selection.portable, ops);
    if (!selection.detail.empty()) {
      selection.outcome = UserDataOutcome::kMigrationFailed;
      return selection;
    }
    selection.root = selection.portable;
    selection.outcome = UserDataOutcome::kMigrated;
    return selection;
  }

  if (!CanWrite(selection.portable)) {
    selection.outcome = UserDataOutcome::kPortableUnavailable;
    return selection;
  }
  selection.root = selection.portable;
  selection.outcome = system_has_data ? UserDataOutcome::kBothExist : UserDataOutcome::kPortable;
  return selection;
}

UserDataMessage DescribeUserData(const UserDataSelection& selection) {
  switch (selection.outcome) {
    case UserDataOutcome::kPortable:
      return {false, "User data: portable path selected"};
    case UserDataOutcome::kMigrated:
      return {false, "User data: copied legacy data into user_data; the legacy folder was kept"};
    case UserDataOutcome::kBothExist:
      return {true, "User data: portable and legacy data both exist; portable data selected"};
    case UserDataOutcome::kMigrationFailed:
      return {true, "User data: migrating legacy data into user_data failed (" + selection.detail +
                        "); using the legacy folder for this run"};
    case UserDataOutcome::kPortableUnavailable:
      return {true, "User data: portable path unavailable; using the legacy folder for this run"};
    case UserDataOutcome::kExplicit:
      return {false, "User data: --user_data_root selected"};
  }
  return {};
}

const char* UserDataFolderHelp(UserDataOutcome outcome) {
  switch (outcome) {
    case UserDataOutcome::kMigrationFailed:
      return "Saves, achievements and settings are stored in the previous system folder, because "
             "copying them into the portable user_data folder failed. It is tried again at the next start";
    case UserDataOutcome::kPortableUnavailable:
      return "Saves, achievements and settings are stored in the system user data folder, because "
             "the portable user_data folder is not writable";
    case UserDataOutcome::kExplicit:
      return "Saves, achievements and settings are stored in the folder given by --user_data_root";
    default:
      return "Saves, achievements and settings are stored in the portable user_data folder";
  }
}

}  // namespace iron_man_2
