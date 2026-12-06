// What the installer and the build diagnostics read a selected game from: a disc image or an extracted folder.
// Strictly read-only.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sha256.h"
#include "xdvdfs.h"

namespace iron_man_2::install_source {

namespace fs = std::filesystem;

std::vector<std::string_view> SplitPath(std::string_view path);
bool IsSafeRelativePath(std::string_view path);
fs::path FromPortable(std::string_view path);
// `relative` is forward-slash separated; every component is matched ignoring case.
std::optional<fs::path> FindFile(const fs::path& root, std::string_view relative);

struct SourceFile {
  std::string path;  // as stored in the source, forward-slash separated
  uint64_t size = 0;
  bool complete = true;  // all of its data is present
  fs::path real_path;    // folder sources
  uint64_t offset = 0;   // image sources, absolute
};

class Source {
 public:
  virtual ~Source() = default;
  virtual std::optional<SourceFile> Find(std::string_view path) = 0;
  virtual bool Read(const SourceFile& file, uint64_t position, void* out, size_t length) = 0;
  // Up to `most` files; `truncated` tells whether there were more.
  virtual std::vector<SourceFile> List(size_t most, bool& truncated) = 0;
  // The path that matched more than one entry when only letter case told them apart; empty otherwise.
  virtual std::string Ambiguous() const { return {}; }

  // `stop` is asked between chunks; true abandons the hash.
  bool Hash(const SourceFile& file, Sha256Digest& digest, const std::function<bool()>& stop = {});
};

class ImageSource final : public Source {
 public:
  xdvdfs::Result Open(const fs::path& file) { return image_.Open(file); }
  const xdvdfs::Image& image() const { return image_; }

  std::optional<SourceFile> Find(std::string_view path) override;
  bool Read(const SourceFile& file, uint64_t position, void* out, size_t length) override;
  std::vector<SourceFile> List(size_t most, bool& truncated) override;

 private:
  xdvdfs::Image image_;
};

class FolderSource final : public Source {
 public:
  explicit FolderSource(fs::path root) : root_(std::move(root)) {}

  std::optional<SourceFile> Find(std::string_view path) override;
  bool Read(const SourceFile& file, uint64_t position, void* out, size_t length) override;
  std::vector<SourceFile> List(size_t most, bool& truncated) override;
  std::string Ambiguous() const override { return ambiguous_; }

 private:
  const std::vector<fs::path>& Listing(const fs::path& dir);

  fs::path root_;
  std::map<fs::path, std::vector<fs::path>> listings_;
  std::ifstream open_;
  fs::path open_path_;
  std::string ambiguous_;
};

}  // namespace iron_man_2::install_source
