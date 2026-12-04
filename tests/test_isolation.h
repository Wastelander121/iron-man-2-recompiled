#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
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
#include <unistd.h>
#endif

namespace iron_man_2::test_isolation {

inline constexpr int kBlockedExitCode = 78;

inline std::string NormalizeForPrefixCompare(const std::filesystem::path& path) {
  const std::u8string u8 = path.lexically_normal().generic_u8string();
  std::string text(u8.begin(), u8.end());
  while (text.size() > 1 && text.back() == '/') {
#if defined(_WIN32)
    if (text.size() == 3 && text[1] == ':') {
      break;
    }
#endif
    text.pop_back();
  }
#if defined(_WIN32)
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
  return text;
}

inline bool IsSameOrChildPath(const std::filesystem::path& candidate, const std::filesystem::path& parent) {
  if (candidate.empty() || parent.empty()) {
    return false;
  }
  const std::string child = NormalizeForPrefixCompare(candidate);
  const std::string root = NormalizeForPrefixCompare(parent);
  if (child == root) {
    return true;
  }
  if (child.size() > root.size() && child.compare(0, root.size(), root) == 0) {
    return root.back() == '/' || child[root.size()] == '/';
  }
  return false;
}

inline bool HasForbiddenSegment(const std::filesystem::path& path) {
  for (const auto& part : path) {
    const std::string name = NormalizeForPrefixCompare(part);
    if (name == "." || name == ".." || name == ".git" || name == ".claude") {
      return true;
    }
  }
  return false;
}

inline bool IsLinkOrReparse(const std::filesystem::path& path) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec || std::filesystem::is_symlink(status)) {
    return true;
  }
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(path.c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
      FindClose(find);
      return data.dwReserved0 == IO_REPARSE_TAG_SYMLINK || data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
    }
    return true;
  }
#endif
  return false;
}

inline std::filesystem::path RepoRoot() {
#if defined(IM2_REPO_ROOT)
  return std::filesystem::path(IM2_REPO_ROOT);
#else
  return {};
#endif
}

// A usable test root is absolute, outside the repository and its ancestors, and not a link.
inline bool ValidateIsolatedTestRoot(const std::filesystem::path& candidate,
                                     const std::filesystem::path& repo_root,
                                     std::filesystem::path* canonical_out = nullptr) {
  if (candidate.empty() || !candidate.is_absolute() || HasForbiddenSegment(candidate) ||
      candidate == candidate.root_path() || repo_root.empty()) {
    return false;
  }
  if (IsSameOrChildPath(candidate, repo_root) || IsSameOrChildPath(repo_root, candidate)) {
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(candidate, ec) || ec || IsLinkOrReparse(candidate)) {
    return false;
  }
  if (std::filesystem::exists(candidate / ".git", ec) || std::filesystem::exists(candidate / ".claude", ec)) {
    return false;
  }
  const auto canonical = std::filesystem::canonical(candidate, ec);
  if (ec || canonical.empty() || canonical == canonical.root_path() || HasForbiddenSegment(canonical)) {
    return false;
  }
  const auto canonical_repo = std::filesystem::weakly_canonical(repo_root, ec);
  if (ec || IsSameOrChildPath(canonical, canonical_repo) || IsSameOrChildPath(canonical_repo, canonical)) {
    return false;
  }
  if (canonical_out) {
    *canonical_out = canonical;
  }
  return true;
}

// A unique directory under the system temp folder, removed on destruction only after it is proven
// to still be the directory that was created.
class IsolatedTempDir {
 public:
  explicit IsolatedTempDir(std::string_view tag, const std::filesystem::path& repo_root = RepoRoot(),
                           const std::filesystem::path& base_override = {})
      : repo_root_(repo_root) {
    std::error_code ec;
    const auto base = base_override.empty() ? std::filesystem::temp_directory_path(ec) : base_override;
    const std::filesystem::path prefix(tag);
    if (ec || prefix.empty() || prefix.has_root_path() || prefix.has_parent_path() || HasForbiddenSegment(prefix) ||
        !ValidateIsolatedTestRoot(base, repo_root_, &parent_)) {
      return;
    }
    static std::atomic<unsigned> counter{0};
#if defined(_WIN32)
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    const auto tick = static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count());
    char suffix[80];
    std::snprintf(suffix, sizeof(suffix), "_p%lu_%u_%llx", pid, counter.fetch_add(1), tick);
    const auto candidate = parent_ / (std::string(tag) + suffix);
    if (!std::filesystem::create_directory(candidate, ec) || ec) {
      return;
    }
    std::filesystem::path canonical;
    if (ValidateIsolatedTestRoot(candidate, repo_root_, &canonical) &&
        NormalizeForPrefixCompare(canonical) == NormalizeForPrefixCompare(candidate)) {
      root_ = canonical;
    }
  }

  IsolatedTempDir(const IsolatedTempDir&) = delete;
  IsolatedTempDir& operator=(const IsolatedTempDir&) = delete;

  ~IsolatedTempDir() { Cleanup(); }

  bool ok() const { return !root_.empty(); }
  const std::filesystem::path& path() const { return root_; }

  // Empty for anything that would leave the directory.
  std::filesystem::path Child(const std::filesystem::path& relative) const {
    if (!ok() || relative.empty() || relative.has_root_path() || HasForbiddenSegment(relative)) {
      return {};
    }
    const auto full = root_ / relative;
    return IsSameOrChildPath(full, root_) ? full : std::filesystem::path();
  }

  bool Contains(const std::filesystem::path& candidate) const {
    return ok() && !HasForbiddenSegment(candidate) && candidate.is_absolute() && IsSameOrChildPath(candidate, root_);
  }

  bool Cleanup() {
    if (!ok()) {
      return false;
    }
    std::filesystem::path canonical;
    if (!ValidateIsolatedTestRoot(root_, repo_root_, &canonical) ||
        NormalizeForPrefixCompare(canonical) != NormalizeForPrefixCompare(root_) ||
        NormalizeForPrefixCompare(canonical.parent_path()) != NormalizeForPrefixCompare(parent_)) {
      return false;
    }
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(canonical, ec), end; !ec && it != end; it.increment(ec)) {
      if (IsLinkOrReparse(it->path())) {
        return false;
      }
    }
    if (ec) {
      return false;
    }
    std::filesystem::remove_all(canonical, ec);
    root_.clear();
    return !ec;
  }

 private:
  std::filesystem::path repo_root_;
  std::filesystem::path parent_;
  std::filesystem::path root_;
};

inline bool WriteText(const IsolatedTempDir& dir, const std::filesystem::path& file, std::string_view text) {
  if (!dir.Contains(file)) {
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  return !out.fail();
}

// The directories one test executable owns. A directory that cannot be proven isolated blocks the run.
class TestSandbox {
 public:
  std::filesystem::path NewDir(std::string_view tag) {
    dirs_.push_back(std::make_unique<IsolatedTempDir>(tag));
    if (!dirs_.back()->ok()) {
      std::printf("BLOCKED: no isolated temporary directory for %.*s\n", static_cast<int>(tag.size()), tag.data());
      std::exit(kBlockedExitCode);
    }
    return dirs_.back()->path();
  }

  bool Owns(const std::filesystem::path& candidate) const {
    return std::any_of(dirs_.begin(), dirs_.end(), [&](const auto& dir) { return dir->Contains(candidate); });
  }

  // Refuses every destination outside the owned directories.
  bool Write(const std::filesystem::path& file, std::string_view text) const {
    for (const auto& dir : dirs_) {
      if (dir->Contains(file)) {
        return WriteText(*dir, file, text);
      }
    }
    return false;
  }

  bool CleanupAll() {
    bool clean = true;
    for (const auto& dir : dirs_) {
      clean = dir->Cleanup() && clean;
    }
    dirs_.clear();
    return clean;
  }

 private:
  std::vector<std::unique_ptr<IsolatedTempDir>> dirs_;
};

inline std::string ReadText(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

inline std::string Utf8(const std::filesystem::path& path) {
  const auto u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

inline void SetEnvironment(const char* name, const char* value) {
#if defined(_WIN32)
  SetEnvironmentVariableA(name, value);
#else
  if (value) {
    setenv(name, value, 1);
  } else {
    unsetenv(name);
  }
#endif
}

inline std::string GetEnvironment(const char* name) {
#if defined(_WIN32)
  char value[1024]{};
  const DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
  return length < sizeof(value) ? std::string(value, length) : std::string();
#else
  const char* value = std::getenv(name);
  return value ? value : "";
#endif
}

inline void ClearSessionLogEnvironment() {
#if defined(_WIN32)
  for (const wchar_t* name : {L"IM2_SESSION_LOG", L"IM2_SESSION_PARENT", L"IM2_SESSION_ID", L"IM2_PARENT_SESSION_ID"}) {
    SetEnvironmentVariableW(name, nullptr);
  }
#else
  for (const char* name : {"IM2_SESSION_LOG", "IM2_SESSION_PARENT", "IM2_SESSION_ID", "IM2_PARENT_SESSION_ID"}) {
    unsetenv(name);
  }
#endif
}

}  // namespace iron_man_2::test_isolation
