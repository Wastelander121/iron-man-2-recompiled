#include "content_fs.h"

#include <algorithm>
#include <thread>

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

namespace iron_man_2::content_fs {
namespace {

bool Protected(const fs::path& path) {
  const auto name = LowerNative(path.native());
  return name == fs::path(".git").native() || name == fs::path(".claude").native();
}

}  // namespace

std::string PathToUtf8(const fs::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

fs::path::string_type LowerNative(fs::path::string_type text) {
  for (auto& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<fs::path::value_type>(c - 'A' + 'a');
    }
  }
  return text;
}

bool IsLink(const fs::path& path) {
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
    return false;
  }
  WIN32_FIND_DATAW data;
  const HANDLE found = FindFirstFileW(path.c_str(), &data);
  if (found == INVALID_HANDLE_VALUE) {
    return true;
  }
  FindClose(found);
  return (data.dwReserved0 & 0x20000000u) != 0;
#else
  std::error_code ec;
  return fs::is_symlink(path, ec);
#endif
}

bool IsAbsent(const fs::path& path) {
  std::error_code ec;
  return fs::symlink_status(path, ec).type() == fs::file_type::not_found;
}

bool IsPlainFile(const fs::path& path) {
  std::error_code ec;
  return !IsLink(path) && fs::is_regular_file(fs::symlink_status(path, ec));
}

bool ContainsLink(const fs::path& dir) {
  std::error_code ec;
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (IsLink(it->path()) || Protected(it->path().filename())) {
      return true;
    }
  }
  return static_cast<bool>(ec);
}

bool IsPlainFolder(const fs::path& path) {
  std::error_code ec;
  return !IsLink(path) && fs::is_directory(fs::symlink_status(path, ec)) && !ContainsLink(path);
}

namespace {

bool SameComponent(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
  return LowerNative(a.native()) == LowerNative(b.native());
#else
  return a == b;
#endif
}

}  // namespace

fs::path Resolved(const fs::path& path) {
  std::error_code ec;
  if (path.empty()) {
    return {};
  }
  fs::path absolute = fs::absolute(path, ec);
  if (ec) {
    return {};
  }
  fs::path out = fs::weakly_canonical(absolute, ec);
  if (ec) {
    return {};
  }
  out = out.lexically_normal();
  if (!out.has_filename() && out.has_relative_path()) {
    out = out.parent_path();
  }
  return out;
}

bool IsSameOrInside(const fs::path& outer, const fs::path& inner) {
  auto o = outer.begin();
  auto i = inner.begin();
  for (; o != outer.end(); ++o, ++i) {
    if (i == inner.end() || !SameComponent(*o, *i)) {
      return false;
    }
  }
  return true;
}

bool IsInside(const fs::path& root, const fs::path& path) {
  const fs::path relative = path.lexically_relative(root);
  return !relative.empty() && relative != "." && *relative.begin() != "..";
}

bool IsPlainChildDirectory(const fs::path& parent, const fs::path& child) {
  std::error_code ec;
  const fs::path real_parent = fs::canonical(parent, ec);
  if (ec) {
    return false;
  }
  const fs::path real_child = fs::canonical(child, ec);
  if (ec) {
    return false;
  }
  return !ec && IsSameOrInside(real_parent, parent) && IsSameOrInside(parent, real_parent) &&
         IsSameOrInside(real_child, child) && IsSameOrInside(child, real_child) &&
         !IsLink(child) && fs::is_directory(child, ec);
}

bool FlushToDisk(const fs::path& path) {
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  // NTFS journals folder entries; only file data needs flushing.
  if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    return true;
  }
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  const bool flushed = FlushFileBuffers(file) != 0;
  return CloseHandle(file) != 0 && flushed;
#else
  const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    return false;
  }
  const bool flushed = fsync(file) == 0;
  return close(file) == 0 && flushed;
#endif
}

bool RenameWithRetry(const fs::path& from, const fs::path& to, const FileOps& ops, std::error_code& last) {
  const int attempts = std::max(1, ops.rename_attempts);
  for (int attempt = 0; attempt < attempts; ++attempt) {
    last.clear();
    if (!from.is_absolute() || !to.is_absolute() || from.parent_path() != to.parent_path() ||
        !to.has_filename() || to.filename() == "." || to.filename() == ".." ||
        std::any_of(from.begin(), from.end(), Protected) || std::any_of(to.begin(), to.end(), Protected) ||
        !IsPlainChildDirectory(from.parent_path(), from) || !IsPlainFolder(from) || !IsAbsent(to)) {
      last = std::make_error_code(std::errc::operation_not_permitted);
      return false;
    }
    if (ops.rename) {
      ops.rename(from, to, last);
    } else {
      fs::rename(from, to, last);
    }
    if (!last) {
      return true;
    }
    if (attempt + 1 < attempts && ops.retry_delay.count() > 0) {
      std::this_thread::sleep_for(ops.retry_delay);
    }
  }
  return false;
}

Removal RemoveWorkFolder(const fs::path& dir, const FileOps& ops) {
  const auto name = PathToUtf8(dir.filename());
  if (!dir.is_absolute() || (!name.ends_with("-install-temp") && !name.ends_with("-install-backup")) ||
      std::any_of(dir.begin(), dir.end(), Protected)) {
    return Removal::kUnsafe;
  }
  if (IsAbsent(dir)) {
    return Removal::kGone;
  }
  if (!IsPlainChildDirectory(dir.parent_path(), dir) || !IsPlainFolder(dir)) {
    return Removal::kUnsafe;
  }
  std::error_code ec;
  if (ops.remove_all) {
    ops.remove_all(dir, ec);
  } else {
    fs::remove_all(dir, ec);
  }
  return !ec && IsAbsent(dir) ? Removal::kGone : Removal::kFailed;
}

}  // namespace iron_man_2::content_fs
