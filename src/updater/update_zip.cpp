#include "updater/update_zip.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "updater/third_party/miniz/miniz.h"
#include "updater/update_paths.h"

#if defined(_WIN32)
#include <share.h>
#endif

namespace trg::update {
namespace {

class ZipArchive {
 public:
  ZipArchive() = default;
  ~ZipArchive() {
    if (open_) {
      mz_zip_reader_end(&archive_);
    }
    if (file_) {
      std::fclose(file_);
    }
  }
  ZipArchive(const ZipArchive&) = delete;
  ZipArchive& operator=(const ZipArchive&) = delete;

  bool Open(const std::filesystem::path& path) {
#if defined(_WIN32)
    file_ = _wfsopen(path.c_str(), L"rb", _SH_DENYWR);
#else
    file_ = std::fopen(path.c_str(), "rb");
#endif
    if (!file_) {
      return false;
    }
    open_ = mz_zip_reader_init_cfile(&archive_, file_, 0, 0) != MZ_FALSE;
    return open_;
  }

  mz_zip_archive& get() { return archive_; }

 private:
  mz_zip_archive archive_{};
  std::FILE* file_ = nullptr;
  bool open_ = false;
};

struct Entry {
  mz_uint index = 0;
  std::string path;
  bool directory = false;
  std::uint64_t size = 0;
};

// Windows and the default macOS file systems ignore case, so two names differing only in case are one file there.
std::string DuplicateKey(std::string path) {
  std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return path;
}

size_t Depth(const std::string& path) {
  return size_t(std::count(path.begin(), path.end(), '/')) + 1;
}

struct EntrySink {
  std::ofstream* out = nullptr;
  std::uint64_t expected = 0;
  std::uint64_t written = 0;
  const std::function<bool()>* cancelled = nullptr;
  bool stopped = false;
};

size_t WriteChunk(void* opaque, mz_uint64, const void* data, size_t size) {
  EntrySink& sink = *static_cast<EntrySink*>(opaque);
  if ((sink.cancelled && *sink.cancelled && (*sink.cancelled)()) || size > sink.expected - sink.written) {
    sink.stopped = true;
    return 0;
  }
  sink.out->write(static_cast<const char*>(data), std::streamsize(size));
  if (!*sink.out) {
    return 0;
  }
  sink.written += size;
  return size;
}

bool ReadEntries(mz_zip_archive& zip, const ZipLimits& limits, std::vector<Entry>& entries, std::string& error) {
  const mz_uint count = mz_zip_reader_get_num_files(&zip);
  if (count > limits.max_entries) {
    error = "The update archive holds too many files.";
    return false;
  }
  std::set<std::string> names;
  std::set<std::string> files;
  std::set<std::string> directories;
  std::uint64_t total = 0;
  for (mz_uint index = 0; index < count; ++index) {
    mz_zip_archive_file_stat stat{};
    if (mz_zip_reader_file_stat(&zip, index, &stat) == MZ_FALSE) {
      error = "The update archive is damaged.";
      return false;
    }
    const mz_uint name_size = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
    if (name_size <= 1) {
      error = "The update archive holds an entry without a name.";
      return false;
    }
    std::vector<char> name(name_size);
    mz_zip_reader_get_filename(&zip, index, name.data(), name_size);
    const std::string raw_name(name.data(), name_size - 1);
    if (raw_name.find('\0') != std::string::npos) {
      error = "The update archive contains an unsafe path (invalid character in path).";
      return false;
    }
    Entry entry;
    entry.index = index;
    entry.directory = stat.m_is_directory || raw_name.back() == '/' || raw_name.back() == '\\';
    entry.size = stat.m_uncomp_size;
    std::string reason;
    if (!NormalizeRelativePath(raw_name, entry.path, &reason)) {
      error = "The update archive contains an unsafe path (" + reason + ").";
      return false;
    }
    if (Depth(entry.path) > limits.max_depth) {
      error = "The update archive nests folders too deeply: " + entry.path + ".";
      return false;
    }
    if (IsProtectedRelativePath(entry.path)) {
      error = "The update archive contains a protected path: " + entry.path + ".";
      return false;
    }
    if (!names.insert(DuplicateKey(entry.path)).second) {
      error = "The update archive contains the same path twice: " + entry.path + ".";
      return false;
    }
    if (IsSymlinkZipEntry(stat.m_external_attr)) {
      error = "The update archive contains a symbolic link: " + entry.path + ".";
      return false;
    }
    if (IsSpecialZipEntry(stat.m_external_attr)) {
      error = "The update archive contains a special file: " + entry.path + ".";
      return false;
    }
    (entry.directory ? directories : files).insert(DuplicateKey(entry.path));
    if (!entry.directory) {
      if (stat.m_is_encrypted || !stat.m_is_supported) {
        error = "The update archive uses an unsupported entry.";
        return false;
      }
      if (stat.m_uncomp_size > limits.max_entry_bytes) {
        error = "The update archive holds a file that is too large: " + entry.path + ".";
        return false;
      }
      if (stat.m_uncomp_size > (1ull << 20) &&
          stat.m_uncomp_size / std::max<mz_uint64>(stat.m_comp_size, 1) > limits.max_ratio) {
        error = "The update archive is compressed suspiciously well: " + entry.path + ".";
        return false;
      }
      if (stat.m_uncomp_size > limits.max_total_bytes || total > limits.max_total_bytes - stat.m_uncomp_size) {
        error = "The update archive is too large when unpacked.";
        return false;
      }
      total += stat.m_uncomp_size;
    }
    entries.push_back(std::move(entry));
  }
  for (const std::string& file : files) {
    if (directories.contains(file)) {
      error = "The update archive uses one name for a file and a folder: " + file + ".";
      return false;
    }
    for (size_t slash = file.find('/'); slash != std::string::npos; slash = file.find('/', slash + 1)) {
      if (files.contains(file.substr(0, slash))) {
        error = "The update archive uses one name for a file and a folder: " + file.substr(0, slash) + ".";
        return false;
      }
    }
  }
  return true;
}

bool ReadPrefix(const std::filesystem::path& path, unsigned char* bytes, size_t size) {
  std::ifstream in(path, std::ios::binary);
  return in.read(reinterpret_cast<char*>(bytes), std::streamsize(size)) && size_t(in.gcount()) == size;
}

}  // namespace

bool HasZipSignature(const std::filesystem::path& path) {
  unsigned char bytes[4] = {};
  return ReadPrefix(path, bytes, sizeof(bytes)) && bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4;
}

bool HasElfX86_64Signature(const std::filesystem::path& path) {
  unsigned char bytes[20] = {};
  return ReadPrefix(path, bytes, sizeof(bytes)) && bytes[0] == 0x7f && bytes[1] == 'E' && bytes[2] == 'L' &&
         bytes[3] == 'F' && bytes[4] == 2 && bytes[5] == 1 && bytes[18] == 0x3e && bytes[19] == 0;
}

bool IsSymlinkZipEntry(std::uint32_t external_attributes) {
  const std::uint32_t mode = external_attributes >> 16;
  return (mode & 0170000u) == 0120000u;
}

bool IsSpecialZipEntry(std::uint32_t external_attributes) {
  constexpr std::uint32_t kDosReparsePoint = 0x400;
  const std::uint32_t type = (external_attributes >> 16) & 0170000u;
  return (external_attributes & kDosReparsePoint) != 0 ||
         (type != 0 && type != 0100000u && type != 0040000u && type != 0120000u);
}

bool ExtractZip(const std::filesystem::path& archive, const std::filesystem::path& destination,
                const ZipLimits& limits, std::string& error, const std::function<bool()>& cancelled) {
  error.clear();
  std::error_code ec;
  const std::uintmax_t archive_size = std::filesystem::file_size(archive, ec);
  if (ec) {
    error = "Cannot read the downloaded update.";
    return false;
  }
  if (archive_size > limits.max_archive_bytes) {
    error = "The downloaded update is too large.";
    return false;
  }
  std::filesystem::create_directories(destination, ec);
  if (ec || !std::filesystem::is_directory(destination, ec)) {
    error = "Cannot create the update staging folder.";
    return false;
  }

  ZipArchive zip;
  if (!zip.Open(archive)) {
    error = "The downloaded update is not a valid ZIP archive.";
    return false;
  }
  std::vector<Entry> entries;
  if (!ReadEntries(zip.get(), limits, entries, error)) {
    return false;
  }

  for (const Entry& entry : entries) {
    if (cancelled && cancelled()) {
      error = "The update was cancelled.";
      return false;
    }
    const std::filesystem::path target = destination / PathFromUtf8(entry.path);
    if (!PathIsWithin(target, destination) || HasReparseAncestor(target, destination)) {
      error = "The update archive contains a path outside the staging folder.";
      return false;
    }
    if (entry.directory) {
      std::filesystem::create_directories(target, ec);
      if (ec) {
        error = "Cannot create the update staging folder.";
        return false;
      }
      continue;
    }
    if (std::filesystem::symlink_status(target, ec).type() != std::filesystem::file_type::not_found) {
      error = "The update archive writes " + entry.path + " twice.";
      return false;
    }
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
      error = "Cannot create the update staging folder.";
      return false;
    }
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
      error = "Cannot write the update file " + entry.path + ".";
      return false;
    }
    EntrySink sink;
    sink.out = &out;
    sink.expected = entry.size;
    sink.cancelled = &cancelled;
    const bool extracted = mz_zip_reader_extract_to_callback(&zip.get(), entry.index, WriteChunk, &sink, 0) != MZ_FALSE;
    out.close();
    if (sink.stopped && cancelled && cancelled()) {
      error = "The update was cancelled.";
      return false;
    }
    if (!extracted || sink.written != entry.size) {
      error = out ? "The update archive is damaged: " + entry.path + "." : "Cannot write the update file " + entry.path + ".";
      return false;
    }
    if (!out) {
      error = "Cannot write the update file " + entry.path + ".";
      return false;
    }
  }
  return true;
}

bool ValidateStaging(const std::filesystem::path& staging, const std::vector<std::string>& required_files,
                     std::string& error) {
  error.clear();
  std::error_code ec;
  if (!std::filesystem::is_directory(staging, ec)) {
    error = "The update staging folder is missing.";
    return false;
  }
  size_t count = 0;
  std::uint64_t total = 0;
  for (std::filesystem::recursive_directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::file_status status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (std::filesystem::is_symlink(status) || HasReparseAncestor(it->path() / ".", staging)) {
      error = "The update staging folder contains a symbolic link.";
      return false;
    }
    if (std::filesystem::is_directory(status)) {
      continue;
    }
    if (!std::filesystem::is_regular_file(status)) {
      error = "The update staging folder contains an unsupported file.";
      return false;
    }
    const std::filesystem::path relative = it->path().lexically_relative(staging);
    std::string path;
    std::string reason;
    if (!NormalizeRelativePath(Utf8Path(relative), path, &reason)) {
      error = "The update staging folder contains an unsafe path (" + reason + ").";
      return false;
    }
    if (IsProtectedRelativePath(path)) {
      error = "The update staging folder contains a protected path: " + path + ".";
      return false;
    }
    const std::uintmax_t size = it->file_size(ec);
    if (ec) {
      break;
    }
    constexpr std::uint64_t kMaxStagedBytes = 1ull << 30;
    if (size > kMaxStagedBytes || total > kMaxStagedBytes - size) {
      error = "The update staging folder is too large.";
      return false;
    }
    total += size;
    ++count;
  }
  if (ec) {
    error = "Cannot read the update staging folder.";
    return false;
  }
  if (count == 0) {
    error = "The update archive is empty.";
    return false;
  }
  for (const std::string& required : required_files) {
    std::string normalized;
    if (!NormalizeRelativePath(required, normalized)) {
      error = "The updater requires an invalid file: " + required + ".";
      return false;
    }
    const std::filesystem::path target = staging / PathFromUtf8(normalized);
    if (!PathIsWithin(target, staging) || !IsRegularFile(target)) {
      error = "The update is missing " + normalized + ".";
      return false;
    }
  }
  return true;
}

bool ResolveStagingRoot(const std::filesystem::path& staging, const std::vector<std::string>& required_files,
                        std::filesystem::path& root, std::string& error) {
  error.clear();
  std::string missing;
  const auto has_required = [&](const std::filesystem::path& base) {
    for (const std::string& required : required_files) {
      std::string normalized;
      if (!NormalizeRelativePath(required, normalized) || !IsRegularFile(base / PathFromUtf8(normalized))) {
        missing = required;
        return false;
      }
    }
    return true;
  };

  if (required_files.empty() || has_required(staging)) {
    root = staging;
    return true;
  }

  std::error_code ec;
  std::vector<std::filesystem::path> directories;
  size_t files = 0;
  for (std::filesystem::directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::file_status status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (std::filesystem::is_directory(status)) {
      directories.push_back(it->path());
    } else {
      ++files;
    }
  }
  if (ec || files != 0 || directories.size() != 1 || !has_required(directories.front())) {
    error = "The update does not contain " + missing + ".";
    return false;
  }
  root = directories.front();
  return true;
}

std::vector<std::string> ListStagingFiles(const std::filesystem::path& staging, std::string& error) {
  if (!ValidateStaging(staging, {}, error)) {
    return {};
  }
  std::vector<std::string> files;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::file_status status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (!std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status)) {
      continue;
    }
    std::string path;
    if (!NormalizeRelativePath(Utf8Path(it->path().lexically_relative(staging)), path) || IsProtectedRelativePath(path)) {
      error = "The update staging folder contains an unsafe path.";
      return {};
    }
    files.push_back(path);
  }
  if (ec) {
    error = "Cannot read the update staging folder.";
    return {};
  }
  std::sort(files.begin(), files.end());
  return files;
}

}  // namespace trg::update
