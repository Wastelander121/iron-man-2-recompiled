#include "install_source.h"

#include <algorithm>

#include "content_fs.h"

namespace iron_man_2::install_source {
namespace {

using namespace content_fs;

constexpr size_t kChunkBytes = 1 << 20;
constexpr int kMaxListDepth = 32;

std::optional<fs::path> FindEntry(const fs::path& dir, std::string_view name) {
  const fs::path::string_type wanted = LowerNative(fs::path(std::string(name)).native());
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (LowerNative(it->path().filename().native()) == wanted) {
      return it->path();
    }
  }
  return std::nullopt;
}

}  // namespace

std::vector<std::string_view> SplitPath(std::string_view path) {
  std::vector<std::string_view> parts;
  while (!path.empty()) {
    const size_t end = path.find('/');
    if (end != 0) {
      parts.push_back(path.substr(0, end));
    }
    path = end == std::string_view::npos ? std::string_view{} : path.substr(end + 1);
  }
  return parts;
}

bool IsSafeRelativePath(std::string_view path) {
  const auto parts = SplitPath(path);
  return !parts.empty() && std::all_of(parts.begin(), parts.end(), xdvdfs::IsSafeName) &&
         !path.starts_with('/') && !path.ends_with('/') && path.find("//") == std::string_view::npos;
}

fs::path FromPortable(std::string_view path) {
  fs::path out;
  for (const std::string_view part : SplitPath(path)) {
    out /= fs::path(std::string(part));
  }
  return out;
}

std::optional<fs::path> FindFile(const fs::path& root, std::string_view relative) {
  if (!IsSafeRelativePath(relative)) {
    return std::nullopt;
  }
  fs::path current = root;
  for (const std::string_view part : SplitPath(relative)) {
    const fs::path direct = current / fs::path(std::string(part));
    const auto next = IsAbsent(direct) ? FindEntry(current, part) : direct;
    if (!next || IsLink(*next)) {
      return std::nullopt;
    }
    current = *next;
  }
  if (!IsPlainFile(current)) {
    return std::nullopt;
  }
  return current;
}

bool Source::Hash(const SourceFile& file, Sha256Digest& digest, const std::function<bool()>& stop) {
  Sha256 hash;
  std::vector<char> buffer(kChunkBytes);
  for (uint64_t position = 0; position < file.size;) {
    const size_t want = size_t(std::min<uint64_t>(buffer.size(), file.size - position));
    if ((stop && stop()) || !Read(file, position, buffer.data(), want)) {
      return false;
    }
    hash.Update(buffer.data(), want);
    position += want;
  }
  digest = hash.Finish();
  return true;
}

std::optional<SourceFile> ImageSource::Find(std::string_view path) {
  const xdvdfs::File* found = image_.Find(path);
  if (!found) {
    return std::nullopt;
  }
  SourceFile file;
  file.path = found->path;
  file.size = found->size;
  file.complete = image_.Contains(*found);
  file.offset = found->offset;
  return file;
}

bool ImageSource::Read(const SourceFile& file, uint64_t position, void* out, size_t length) {
  return position <= file.size && length <= file.size - position && image_.ReadAt(file.offset + position, out, length);
}

std::vector<SourceFile> ImageSource::List(size_t most, bool& truncated) {
  std::vector<SourceFile> files;
  truncated = image_.files().size() > most;
  for (const xdvdfs::File& found : image_.files()) {
    if (files.size() >= most) {
      break;
    }
    files.push_back({found.path, found.size, image_.Contains(found), {}, found.offset});
  }
  return files;
}

std::optional<SourceFile> FolderSource::Find(std::string_view path) {
  if (!IsSafeRelativePath(path)) {
    return std::nullopt;
  }
  SourceFile file;
  fs::path current = root_;
  for (const std::string_view part : SplitPath(path)) {
    const std::vector<fs::path>& names = Listing(current);
    const fs::path::string_type key = LowerNative(fs::path(std::string{part}).native());
    const auto same = [&](const fs::path& name) { return LowerNative(name.native()) == key; };
    const auto match = std::find_if(names.begin(), names.end(), same);
    if (match == names.end()) {
      return std::nullopt;
    }
    // Two names that differ only in case (possible on Linux) leave no single file the game would open.
    if (std::find_if(std::next(match), names.end(), same) != names.end()) {
      ambiguous_ = file.path + (file.path.empty() ? "" : "/") + std::string(part);
      return std::nullopt;
    }
    current /= *match;
    if (IsLink(current)) {
      return std::nullopt;
    }
    file.path += (file.path.empty() ? "" : "/") + PathToUtf8(*match);
  }
  std::error_code ec;
  if (!IsPlainFile(current)) {
    return std::nullopt;
  }
  file.size = fs::file_size(current, ec);
  if (ec) {
    return std::nullopt;
  }
  file.real_path = std::move(current);
  return file;
}

bool FolderSource::Read(const SourceFile& file, uint64_t position, void* out, size_t length) {
  if (position > file.size || length > file.size - position) {
    return false;
  }
  if (open_path_ != file.real_path) {
    if (!IsPlainFile(file.real_path)) {
      return false;
    }
    open_.close();
    open_.clear();
    open_.open(file.real_path, std::ios::binary);
    open_path_ = file.real_path;
  }
  open_.clear();
  open_.seekg(std::streamoff(position));
  open_.read(static_cast<char*>(out), std::streamsize(length));
  return open_.gcount() == std::streamsize(length);
}

// Links are listed by name only and never followed.
std::vector<SourceFile> FolderSource::List(size_t most, bool& truncated) {
  std::vector<SourceFile> files;
  truncated = false;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root_, fs::directory_options::none, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (it.depth() >= kMaxListDepth || IsLink(it->path())) {
      it.disable_recursion_pending();
      continue;
    }
    std::error_code item_ec;
    if (!it->is_regular_file(item_ec) || item_ec) {
      continue;
    }
    if (files.size() >= most) {
      truncated = true;
      break;
    }
    SourceFile file;
    file.path = PathToUtf8(it->path().lexically_relative(root_));
#if defined(_WIN32)
    std::replace(file.path.begin(), file.path.end(), '\\', '/');
#endif
    file.size = it->file_size(item_ec);
    file.real_path = it->path();
    files.push_back(std::move(file));
  }
  return files;
}

const std::vector<fs::path>& FolderSource::Listing(const fs::path& dir) {
  auto [it, added] = listings_.try_emplace(dir);
  if (added) {
    std::error_code ec;
    for (fs::directory_iterator entry(dir, ec), end; !ec && entry != end; entry.increment(ec)) {
      it->second.push_back(entry->path().filename());
    }
  }
  return it->second;
}

}  // namespace iron_man_2::install_source
