#include "build_diagnostics.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>

#include "game_manifest.h"
#include "install_source.h"
#include "sha256.h"
#include "stfs.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace iron_man_2 {
namespace {

namespace fs = std::filesystem;
using namespace install_source;
using content_fs::PathToUtf8;

constexpr size_t kMaxLineBytes = 400;
constexpr size_t kReservedLines = 48;
constexpr size_t kReservedBytes = 6 * 1024;
constexpr size_t kChunkBytes = 1 << 20;
constexpr const char* kPhaseChecking = "Checking the selected game files";

std::string Hex8(uint32_t value) {
  char text[16];
  std::snprintf(text, sizeof(text), "%08X", value);
  return text;
}

std::string Hex32(uint32_t value) {
  return "0x" + Hex8(value);
}

std::string Lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
  return text;
}

bool EndsWith(const std::string& text, std::string_view suffix) {
  return text.size() >= suffix.size() && Lower(text.substr(text.size() - suffix.size())) == suffix;
}

const char* HostPlatform() {
#if defined(_WIN32)
  return "Windows x86-64";
#elif defined(__linux__) && (defined(__x86_64__) || defined(_M_X64))
  return "Linux x86-64";
#elif defined(__linux__)
  return "Linux";
#else
  return "unknown";
#endif
}

const char* InstallStatusName(InstallStatus status) {
  switch (status) {
    case InstallStatus::kOk: return "OK";
    case InstallStatus::kCancelled: return "CANCELLED";
    case InstallStatus::kNoSource: return "NO_SOURCE";
    case InstallStatus::kNotAnInstallSource: return "NOT_AN_INSTALL_SOURCE";
    case InstallStatus::kWrongVersion: return "WRONG_VERSION";
    case InstallStatus::kWrongTitle: return "WRONG_TITLE";
    case InstallStatus::kWrongMedia: return "WRONG_MEDIA";
    case InstallStatus::kIncomplete: return "INCOMPLETE";
    case InstallStatus::kNoSpace: return "NO_SPACE";
    case InstallStatus::kNoGameFolder: return "NO_GAME_FOLDER";
    case InstallStatus::kForeignFolder: return "FOREIGN_FOLDER";
    case InstallStatus::kUnsafeTarget: return "UNSAFE_TARGET";
    case InstallStatus::kBusy: return "BUSY";
    case InstallStatus::kIoError: return "IO_ERROR";
    case InstallStatus::kUnsupportedBuild: return "UNSUPPORTED_BUILD";
    case InstallStatus::kUnsupportedContent: return "UNSUPPORTED_CONTENT";
  }
  return "UNKNOWN";
}

// Bounded, and never holds the absolute paths it was told to hide.
class Report {
 public:
  Report(std::vector<std::string>& out, std::vector<std::pair<std::string, std::string>> hidden)
      : out_(out), hidden_(std::move(hidden)) {
    out_.clear();
    Add(kDiagnosticsBegin, true);
  }

  void Section(const char* name) { Add(std::string("[") + name + "]"); }

  void Add(std::string line, bool essential = false) {
    for (const auto& [text, replacement] : hidden_) {
      for (size_t at = line.find(text); at != std::string::npos; at = line.find(text, at + replacement.size())) {
        line.replace(at, text.size(), replacement);
      }
    }
    if (line.size() > kMaxLineBytes) {
      size_t cut = kMaxLineBytes - 3;
      while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) {
        --cut;
      }
      line.resize(cut);
      line += "...";
    }
    const size_t most_lines = kMaxReportLines - 2 - (essential ? 0 : kReservedLines);
    const size_t most_bytes = kMaxReportBytes - 256 - (essential ? 0 : kReservedBytes);
    if (out_.size() >= most_lines || bytes_ + line.size() + 1 > most_bytes) {
      ++omitted_;
      return;
    }
    bytes_ += line.size() + 1;
    out_.push_back(std::move(line));
  }

  void Finish() {
    if (omitted_ > 0) {
      out_.push_back("report limit reached: " + std::to_string(omitted_) + " line(s) omitted");
    }
    out_.push_back(kDiagnosticsEnd);
  }

 private:
  std::vector<std::string>& out_;
  std::vector<std::pair<std::string, std::string>> hidden_;
  size_t bytes_ = 0;
  size_t omitted_ = 0;
};

fs::path EnvironmentPath(const char* name) {
#if defined(_WIN32)
  wchar_t value[1024];
  const std::wstring wide(name, name + std::strlen(name));
  const DWORD length = GetEnvironmentVariableW(wide.c_str(), value, DWORD(std::size(value)));
  return length > 0 && length < std::size(value) ? fs::path(std::wstring(value, length)) : fs::path();
#else
  const char* value = std::getenv(name);
  return value ? fs::path(value) : fs::path();
#endif
}

std::vector<std::pair<std::string, std::string>> HiddenPaths(const fs::path& source) {
  std::vector<std::pair<std::string, std::string>> hidden;
  const auto hide = [&](const fs::path& path, const char* replacement) {
    std::string generic = PathToUtf8(path);
    std::replace(generic.begin(), generic.end(), '\\', '/');
    for (const std::string& text : {PathToUtf8(path), generic}) {
      if (text.size() >= 3 && std::none_of(hidden.begin(), hidden.end(), [&](auto& h) { return h.first == text; })) {
        hidden.emplace_back(text, replacement);
      }
    }
  };
  std::error_code ec;
  const fs::path absolute = source.empty() ? fs::path() : fs::absolute(source, ec);
  if (!absolute.empty()) {
    hide(absolute, "<source>");
    hide(source, "<source>");
    hide(absolute.parent_path(), "<source folder>");
  }
  for (const char* name : {"USERPROFILE", "HOME", "APPDATA", "LOCALAPPDATA", "XDG_DATA_HOME"}) {
    if (const fs::path value = EnvironmentPath(name); !value.empty()) {
      hide(value, "<home>");
    }
  }
  // Longest first, so a path is never half replaced by one of its parents.
  std::stable_sort(hidden.begin(), hidden.end(), [](auto& a, auto& b) { return a.first.size() > b.first.size(); });
  return hidden;
}

struct XexFacts {
  std::string label;  // where in the source, relative
  uint64_t size = 0;
  bool hashed = false;
  Sha256Digest sha256{};
  xex::Header header;
  xex::Image image;
  xex::Pe pe;
  std::vector<xex::ImportRecord> records;
  size_t unreadable_records = 0;
  std::string ordinals_sha256;
  std::vector<std::pair<const xex::Section*, std::string>> section_hashes;
  xex::TitleStrings strings;
  std::optional<locators::Scan> scan;
};

struct Module {
  std::string path;
  uint64_t size = 0;
  std::string sha256;  // empty when not hashed
};

class Diagnoser {
 public:
  Diagnoser(const fs::path& source, const DiagnosticsContext& context, const GameDescriptor& game)
      : source_(source), context_(context), game_(game) {}

  BuildDiagnosis Run() {
    try {
      Examine();
    } catch (const std::exception& error) {
      Block(BuildClass::kInvalidMedia, InstallStatus::kIoError, std::string("unexpected error: ") + error.what());
    }
    if (Stopped()) {
      d_.cancelled = true;
      d_.install_allowed = false;
      d_.status = InstallStatus::kCancelled;
      d_.detail = "cancelled while checking the source";
    }
    Write();
    return std::move(d_);
  }

 private:
  bool Stopped() const { return context_.cancelled && context_.cancelled(); }

  void Block(BuildClass build, InstallStatus status, std::string detail) {
    d_.build = build;
    d_.status = status;
    d_.install_allowed = false;
    d_.detail = std::move(detail);
  }

  void Examine() {
    if (source_.empty()) {
      d_.format = SourceFormat::kNone;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNoSource, "no source was chosen");
    }
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(source_, ec);
    if (status.type() == fs::file_type::not_found) {
      d_.format = SourceFormat::kNone;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNoSource, "the source does not exist");
    }
    if (ec || fs::is_symlink(status) || content_fs::IsLink(source_)) {
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource,
                   ec ? "cannot examine the source: " + ec.message() : "the source is a link");
    }
    if (fs::is_directory(status)) {
      d_.format = SourceFormat::kExtractedFolder;
      auto folder = std::make_unique<FolderSource>(source_);
      return ExamineDisc(std::move(folder));
    }
    if (!fs::is_regular_file(status)) {
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource, "neither a file nor a folder");
    }
    source_size_ = fs::file_size(source_, ec);
    char magic[4] = {};
    {
      std::ifstream in(source_, std::ios::binary);
      if (!in) {
        return Block(BuildClass::kInvalidMedia, InstallStatus::kIoError, "cannot open the source");
      }
      in.read(magic, sizeof(magic));
    }
    const std::string_view head(magic, sizeof(magic));
    if (head == "XEX2") {
      return ExamineLoneXex();
    }
    if (head == "CON " || head == "LIVE" || head == "PIRS") {
      d_.format = head == "CON " ? SourceFormat::kStfsCon : head == "LIVE" ? SourceFormat::kStfsLive
                                                                          : SourceFormat::kStfsPirs;
      return ExaminePackage();
    }
    auto image = std::make_unique<ImageSource>();
    const xdvdfs::Result opened = image->Open(source_);
    switch (opened.status) {
      case xdvdfs::Status::kOk:
        d_.format = SourceFormat::kXdvdfsImage;
        return ExamineDisc(std::move(image));
      case xdvdfs::Status::kNotAnImage:
        d_.format = SourceFormat::kUnknown;
        d_.format_class = FormatClass::kUnrecognized;
        return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource,
                     "not an Xbox 360 disc image, package or executable: " + opened.detail);
      case xdvdfs::Status::kIoError:
        d_.format = SourceFormat::kUnknown;
        return Block(BuildClass::kInvalidMedia, InstallStatus::kIoError, opened.detail);
      case xdvdfs::Status::kTruncated:
        d_.format = SourceFormat::kXdvdfsImage;
        d_.format_class = FormatClass::kInvalidPackage;
        return Block(BuildClass::kInvalidMedia, InstallStatus::kIncomplete, "truncated disc image: " + opened.detail);
      case xdvdfs::Status::kCorrupt:
      case xdvdfs::Status::kUnsafeName:
        d_.format = SourceFormat::kXdvdfsImage;
        d_.format_class = FormatClass::kInvalidPackage;
        return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource,
                     "invalid disc image: " + opened.detail);
    }
  }

  void ExamineDisc(std::unique_ptr<Source> source) {
    d_.format_class = FormatClass::kSupportedInstall;
    Inventory(*source);
    if (Stopped()) {
      return;
    }
    std::optional<SourceFile> xex = source->Find(game_.xex_name);
    if (!xex) {
      if (const std::string ambiguous = source->Ambiguous(); !ambiguous.empty()) {
        d_.format_class = FormatClass::kInvalidPackage;
        return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource,
                     "names differ only in letter case: " + ambiguous);
      }
      if (std::optional<SourceFile> patch = source->Find("default.xexp"); patch && patch->complete) {
        d_.format_class = FormatClass::kUnsupportedInstall;
        AnalyzeXex(*source, *patch);
        return ClassifyExecutable(true);
      }
      d_.format_class = FormatClass::kUnrecognized;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource, "the source has no " + game_.xex_name);
    }
    if (!xex->complete) {
      d_.format_class = FormatClass::kInvalidPackage;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kIncomplete, game_.xex_name + " is cut short");
    }
    AnalyzeXex(*source, *xex);
    if (Stopped()) {
      return;
    }
    CheckRequiredFiles(*source);
    ClassifyExecutable(false);
    if (d_.build != BuildClass::kSupportedBuild) {
      return;
    }
    if (!ambiguous_.empty()) {
      d_.format_class = FormatClass::kInvalidPackage;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource,
                   "names differ only in letter case: " + ambiguous_);
    }
    if (!missing_.empty()) {
      return Block(BuildClass::kMissingRequiredModule, InstallStatus::kIncomplete, missing_.front());
    }
    d_.install_allowed = true;
    d_.status = InstallStatus::kOk;
    d_.detail = "the supported build, with every required file";
  }

  void ExamineLoneXex() {
    std::ifstream in(source_, std::ios::binary);
    const uint64_t size = source_size_;
    const xex::Reader read = [&](uint64_t offset, void* out, size_t length) {
      if (offset > size || length > size - offset) {
        return false;
      }
      in.clear();
      in.seekg(std::streamoff(offset));
      in.read(static_cast<char*>(out), std::streamsize(length));
      return in.gcount() == std::streamsize(length);
    };
    xex_.emplace();
    AnalyzeXexWith(PathToUtf8(source_.filename()), size, read);
    d_.format = xex_->header.IsPatch() ? SourceFormat::kXexpFile : SourceFormat::kXexFile;
    d_.format_class = FormatClass::kUnsupportedInstall;
    ClassifyExecutable(xex_->header.IsPatch());
    if (d_.build == BuildClass::kWrongTitle || d_.build == BuildClass::kInvalidMedia ||
        d_.build == BuildClass::kIncompatibleTitleUpdate) {
      return;
    }
    executable_build_ = d_.build;
    Block(BuildClass::kUnsupportedContent, InstallStatus::kUnsupportedContent,
          "a lone executable, without the disc's data files");
  }

  void ExaminePackage() {
    const stfs::Result opened = package_.Open(source_);
    if (!opened.ok()) {
      d_.format_class = FormatClass::kInvalidPackage;
      return Block(BuildClass::kInvalidMedia,
                   opened.status == stfs::Status::kTruncated ? InstallStatus::kIncomplete
                                                             : InstallStatus::kNotAnInstallSource,
                   "invalid package: " + opened.detail);
    }
    package_open_ = true;
    d_.format_class = FormatClass::kUnsupportedInstall;
    const stfs::Metadata& m = package_.metadata();
    const bool title_update = m.content_type == stfs::kContentTitleUpdate;
    d_.title_update_present = title_update;
    const stfs::Result files = package_.LoadFiles();
    if (!files.ok()) {
      package_problem_ = files.detail;
      if (files.status == stfs::Status::kCorrupt || files.status == stfs::Status::kUnsafePath ||
          files.status == stfs::Status::kTruncated) {
        d_.format_class = FormatClass::kInvalidPackage;
      }
    }
    for (const stfs::Entry& entry : package_.entries()) {
      if (!entry.directory && (EndsWith(entry.path, ".xex") || EndsWith(entry.path, ".xexp") ||
                               EndsWith(entry.path, ".dll"))) {
        if (modules_.size() < kMaxListedFiles) {
          modules_.push_back({entry.path, entry.size, {}});
        }
        if (EndsWith(entry.path, ".xexp")) {
          d_.title_update_present = true;
        }
      }
    }
    const stfs::Entry* executable = package_.Find("default.xexp");
    if (!executable) {
      executable = package_.Find("default.xex");
    }
    if (executable && files.ok()) {
      stfs::Package& package = package_;
      const stfs::Entry entry = *executable;
      xex_.emplace();
      AnalyzeXexWith(entry.path, entry.size, [&package, entry](uint64_t offset, void* out, size_t length) {
        return offset <= entry.size && length <= entry.size - offset && package.ReadFile(entry, offset, out, length);
      });
    }
    d_.identity = IdentityText(m.title_id, m.media_id, m.version, xex_ && xex_->hashed ? ToHex(xex_->sha256) : "");
    if (m.title_id != game_.title_id) {
      return Block(BuildClass::kWrongTitle, InstallStatus::kWrongTitle,
                   "a package for title " + Hex8(m.title_id) + ", not " + Hex8(game_.title_id));
    }
    if (d_.title_update_present) {
      return Block(BuildClass::kIncompatibleTitleUpdate, InstallStatus::kUnsupportedContent,
                   "a Title Update package; this port supports no Title Update");
    }
    if (!package_problem_.empty() && d_.format_class == FormatClass::kInvalidPackage) {
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource, "invalid package: " + package_problem_);
    }
    Block(BuildClass::kUnsupportedContent, InstallStatus::kUnsupportedContent,
          std::string(m.content_type == stfs::kContentMarketplace ? "downloadable content"
                                                                   : "a " + stfs::ContentTypeName(m.content_type)) +
              " package, which is not an install source");
  }

  void Inventory(Source& source) {
    std::vector<SourceFile> files = source.List(kMaxSourceFiles, listing_truncated_);
    file_count_ = files.size();
    for (const SourceFile& file : files) {
      const std::string& path = file.path;
      if (!EndsWith(path, ".xex") && !EndsWith(path, ".xexp") && !EndsWith(path, ".dll")) {
        continue;
      }
      if (EndsWith(path, ".xexp")) {
        d_.title_update_present = true;
      }
      if (modules_.size() >= kMaxListedFiles) {
        ++modules_omitted_;
        continue;
      }
      Module module{path, file.size, {}};
      Sha256Digest digest;
      if (hashed_modules_ < kMaxHashedModules && file.size <= kMaxHashedModuleBytes && file.complete &&
          source.Hash(file, digest, context_.cancelled)) {
        module.sha256 = ToHex(digest);
        ++hashed_modules_;
      }
      modules_.push_back(std::move(module));
      if (Stopped()) {
        return;
      }
    }
  }

  void CheckRequiredFiles(Source& source) {
    for (const GameDescriptor::File& required : game_.required_files) {
      const std::optional<SourceFile> found = source.Find(required.path);
      if (!found) {
        if (const std::string ambiguous = source.Ambiguous(); !ambiguous.empty() && ambiguous_.empty()) {
          ambiguous_ = ambiguous;
        }
        missing_.push_back("missing " + required.path);
      } else if (found->size != required.size) {
        missing_.push_back(required.path + " is " + std::to_string(found->size) + " bytes, expected " +
                           std::to_string(required.size));
      } else if (!found->complete) {
        missing_.push_back(required.path + " is cut short");
      } else {
        ++required_present_;
      }
    }
  }

  void AnalyzeXex(Source& source, const SourceFile& file) {
    xex_.emplace();
    AnalyzeXexWith(file.path, file.size, [&source, file](uint64_t offset, void* out, size_t length) {
      return source.Read(file, offset, out, length);
    });
  }

  void AnalyzeXexWith(const std::string& label, uint64_t size, const xex::Reader& read) {
    XexFacts& x = *xex_;
    x.label = label;
    x.size = size;
    if (size > kMaxExecutableBytes) {
      errors_.push_back(label + " is larger than the diagnostics read");
      return;
    }
    Sha256 hash;
    std::vector<uint8_t> buffer(kChunkBytes);
    x.hashed = true;
    for (uint64_t at = 0; at < size;) {
      const size_t want = size_t(std::min<uint64_t>(buffer.size(), size - at));
      if (Stopped() || !read(at, buffer.data(), want)) {
        x.hashed = false;
        break;
      }
      hash.Update(buffer.data(), want);
      at += want;
    }
    if (x.hashed) {
      x.sha256 = hash.Finish();
      d_.xex_sha256 = ToHex(x.sha256);
    } else if (!Stopped()) {
      errors_.push_back("cannot read " + label + " to hash it");
    }
    x.header = xex::ParseHeader(size, read);
    if (!x.header.valid) {
      return;
    }
    d_.execution = x.header.execution;
    if (Stopped()) {
      return;
    }
    if (x.header.IsPatch()) {
      return;  // a delta image is not a program; there is nothing to decode or locate
    }
    x.image = xex::DecodeImage(x.header, read, context_.cancelled, context_.lzx);
    if (!x.image.ok) {
      return;
    }
    x.pe = xex::ParsePe(x.image);
    x.records = xex::ReadImportRecords(x.header, x.image, x.unreadable_records);
    x.ordinals_sha256 = OrdinalsDigest(x);
    x.strings = xex::ReadTitleStrings(x.header, x.image);
    if (x.pe.valid) {
      for (const xex::Section& section : x.pe.sections) {
        if (!section.Executable()) {
          continue;
        }
        const uint64_t end = uint64_t(section.virtual_address) + section.virtual_size;
        if (end <= x.image.bytes.size()) {
          Sha256 digest;
          digest.Update(x.image.bytes.data() + section.virtual_address, section.virtual_size);
          x.section_hashes.emplace_back(&section, ToHex(digest.Finish()));
        } else {
          x.section_hashes.emplace_back(&section, "");
        }
      }
    }
    if (Stopped() || !x.header.execution || x.header.execution->title_id != game_.title_id) {
      return;
    }
    const std::vector<locators::Range> ranges = locators::ExecutableRanges(x.header, x.pe, x.image.base);
    const std::vector<locators::Spec>& specs = locators::ProductionSpecs();
    x.scan = locators::Locate(x.image, ranges, specs, x.pe.functions, context_.limits, context_.cancelled);
    d_.locators = x.scan->results;
  }

  static std::string OrdinalsDigest(const XexFacts& x) {
    std::map<uint8_t, std::set<uint16_t>> by_library;
    for (const xex::ImportRecord& record : x.records) {
      by_library[record.library].insert(record.ordinal);
    }
    std::string text;
    for (size_t i = 0; i < x.header.imports.size(); ++i) {
      text += (i ? ";" : "") + Lower(x.header.imports[i].name) + ":";
      bool first = true;
      for (const uint16_t ordinal : by_library[uint8_t(i)]) {
        char hex[8];
        std::snprintf(hex, sizeof(hex), "%04X", ordinal);
        text += (first ? "" : ",") + std::string(hex);
        first = false;
      }
    }
    Sha256 hash;
    hash.Update(text.data(), text.size());
    return ToHex(hash.Finish());
  }

  static std::string IdentityText(uint32_t title, uint32_t media, uint32_t version, const std::string& sha256) {
    std::string text = "Title ID " + Hex8(title) + " | Media ID " + Hex8(media) + " | Version " +
                       xex::VersionText(version);
    if (!sha256.empty()) {
      text += " | SHA-256 " + sha256;
    }
    return text;
  }

  // The executable alone decides the build; `patch_expected` is a Title Update found where a disc was expected.
  void ClassifyExecutable(bool patch_expected) {
    const XexFacts& x = *xex_;
    if (!x.header.valid) {
      d_.format_class = FormatClass::kInvalidPackage;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource,
                   x.label + " is not a valid XEX2 executable: " + x.header.error);
    }
    if (!x.header.execution) {
      d_.format_class = FormatClass::kInvalidPackage;
      return Block(BuildClass::kInvalidMedia, InstallStatus::kNotAnInstallSource, x.label + " has no execution ID");
    }
    const xex::ExecutionInfo& e = *x.header.execution;
    d_.identity = IdentityText(e.title_id, e.media_id, e.version, x.hashed ? ToHex(x.sha256) : "");
    if (e.title_id != game_.title_id) {
      return Block(BuildClass::kWrongTitle, InstallStatus::kWrongTitle,
                   x.label + " belongs to title " + Hex8(e.title_id) + ", not " + Hex8(game_.title_id));
    }
    if (patch_expected || x.header.IsPatch()) {
      d_.title_update_present = true;
      return Block(BuildClass::kIncompatibleTitleUpdate, InstallStatus::kUnsupportedContent,
                   x.label + " is a Title Update; this port supports no Title Update");
    }
    if (x.hashed && x.size == game_.xex_size && x.sha256 == game_.xex_sha256) {
      d_.build = BuildClass::kSupportedBuild;
      return;
    }
    if (!x.hashed) {
      return Block(BuildClass::kInvalidMedia, InstallStatus::kIoError, "cannot read " + x.label);
    }
    if (e.media_id != game_.media_id) {
      return Block(BuildClass::kKnownTitleDifferentMedia, InstallStatus::kUnsupportedBuild,
                   "Media ID " + Hex8(e.media_id) + ", the supported disc is " + Hex8(game_.media_id));
    }
    Block(BuildClass::kUnknownBuildSameTitle, InstallStatus::kUnsupportedBuild,
          "same title and disc, but " + x.label + " has SHA-256 " + ToHex(x.sha256));
  }

  // ---- The report ----

  void Write() {
    Report r(d_.lines, HiddenPaths(source_));
    r.Section("REPORT SCHEMA");
    r.Add(std::string("schema: ") + kDiagnosticsSchema, true);
    r.Section("PORT VERSION");
    r.Add("port: " + (context_.port_version.empty() ? std::string("unknown") : context_.port_version), true);
    r.Section("HOST PLATFORM");
    r.Add("host: " + (context_.host_platform.empty() ? std::string(HostPlatform()) : context_.host_platform), true);
    WriteSource(r);
    WriteIdentity(r);
    WritePackage(r);
    WriteXex(r);
    WritePe(r);
    WriteImports(r);
    WriteModules(r);
    WriteRequired(r);
    WriteContent(r);
    WriteTitleUpdate(r);
    WriteFingerprints(r);
    WriteLocators(r);
    WriteFeatures(r);
    WriteDecision(r);
    WriteErrors(r);
    r.Finish();
  }

  void WriteSource(Report& r) {
    r.Section("SOURCE FORMAT");
    r.Add(std::string("format: ") + SourceFormatName(d_.format), true);
    r.Add(std::string("format class: ") + FormatClassName(d_.format_class), true);
    if (!source_.empty()) {
      r.Add("name: " + PathToUtf8(source_.filename()));
    }
    if (source_size_ > 0) {
      r.Add("size: " + std::to_string(source_size_) + " bytes");
    }
    if (file_count_ > 0 || listing_truncated_) {
      r.Add("files: " + std::to_string(file_count_) + (listing_truncated_ ? " (listing limit reached)" : ""));
    }
  }

  void WriteIdentity(Report& r) {
    r.Section("TITLE IDENTITY");
    r.Add("identity: " + (d_.identity.empty() ? std::string("unknown") : d_.identity), true);
    r.Add("supported: Title ID " + Hex8(game_.title_id) + " | Media ID " + Hex8(game_.media_id) + " | SHA-256 " +
          ToHex(game_.xex_sha256));
    if (xex_ && xex_->strings.found) {
      r.Add("title name: " + xex_->strings.title);
      std::string languages;
      for (const uint32_t language : xex_->strings.languages) {
        languages += (languages.empty() ? "" : ", ") + std::string(xex::LanguageName(language));
      }
      r.Add("languages: " + languages + "; default " + xex::LanguageName(xex_->strings.default_language));
    } else if (xex_ && !xex_->strings.error.empty()) {
      r.Add("title strings: " + xex_->strings.error);
    }
    r.Section("EXECUTION ID");
    if (!d_.execution) {
      r.Add("none read");
      return;
    }
    const xex::ExecutionInfo& e = *d_.execution;
    r.Add("title id: " + Hex8(e.title_id) + "; media id: " + Hex8(e.media_id), true);
    r.Add("version: " + xex::VersionText(e.version) + "; base version: " + xex::VersionText(e.base_version), true);
    r.Add("platform: " + std::to_string(e.platform) + "; executable type: " + std::to_string(e.executable_type) +
          "; disc " + std::to_string(e.disc_number) + " of " + std::to_string(e.disc_count) + "; savegame id: " +
          Hex8(e.savegame_id));
  }

  void WritePackage(Report& r) {
    r.Section("PACKAGE METADATA");
    if (!package_open_) {
      r.Add("none");
      return;
    }
    const stfs::Metadata& m = package_.metadata();
    r.Add("magic: " + m.magic + "; content type: " + stfs::ContentTypeName(m.content_type) + " (" +
              Hex32(m.content_type) + ")",
          true);
    r.Add("title id: " + Hex8(m.title_id) + "; media id: " + Hex8(m.media_id) + "; version: " +
          xex::VersionText(m.version) + "; base version: " + xex::VersionText(m.base_version));
    r.Add("content id: " + stfs::HexBytes(m.content_id.data(), m.content_id.size()) + "; content size: " +
          std::to_string(m.content_size) + "; metadata version: " + std::to_string(m.metadata_version));
    if (!m.display_name.empty()) {
      r.Add("display name: " + m.display_name);
    }
    r.Add("entries: " + std::to_string(package_.entries().size()) +
          (package_problem_.empty() ? std::string() : "; file table: " + package_problem_));
  }

  void WriteXex(Report& r) {
    r.Section("XEX METADATA");
    if (!xex_) {
      r.Add("none");
      return;
    }
    const XexFacts& x = *xex_;
    const xex::Header& h = x.header;
    r.Add("file: " + x.label + "; size: " + std::to_string(x.size), true);
    r.Add("sha256: " + (x.hashed ? ToHex(x.sha256) : std::string("not read")), true);
    if (!h.valid) {
      r.Add("header: invalid: " + h.error, true);
      return;
    }
    r.Add("module flags: " + Hex32(h.module_flags) + "; header size: " + Hex32(h.header_size) + "; optional headers: " +
          std::to_string(h.header_count));
    std::string keys;
    for (const auto& [key, value] : h.optional) {
      keys += (keys.empty() ? "" : ", ") + std::string(xex::HeaderKeyName(key));
    }
    r.Add("optional: " + keys);
    r.Add(std::string("encryption: ") + xex::EncryptionName(h.encryption) + "; compression: " +
          xex::CompressionName(h.compression) + "; key: " + (x.image.ok ? x.image.key : "not decoded"));
    r.Add("image size: " + Hex32(h.image_size) + "; image flags: " + Hex32(h.image_flags) + "; region: " +
          Hex32(h.region) + "; allowed media: " + Hex32(h.allowed_media));
    r.Add("load address: " + Hex32(h.load_address) + "; entry point: " +
          (h.entry_point ? Hex32(*h.entry_point) : std::string("none")) + "; page size: " + Hex32(h.PageSize()) +
          "; page runs: " + std::to_string(h.pages.size()));
    if (h.stack_size || h.heap_size || h.tls) {
      r.Add("stack: " + (h.stack_size ? Hex32(*h.stack_size) : std::string("default")) + "; heap: " +
            (h.heap_size ? Hex32(*h.heap_size) : std::string("default")) + "; tls slots: " +
            (h.tls ? std::to_string(h.tls->slot_count) : std::string("none")));
    }
    if (!h.original_pe_name.empty()) {
      r.Add("original name: " + h.original_pe_name);
    }
    for (size_t i = 0; i < h.static_libraries.size() && i < xex::kMaxListedItems; ++i) {
      const xex::StaticLibrary& lib = h.static_libraries[i];
      r.Add("static library: " + lib.name + " " + std::to_string(lib.major) + "." + std::to_string(lib.minor) + "." +
            std::to_string(lib.build) + "." + std::to_string(lib.qfe));
    }
    for (const xex::Resource& resource : h.resources) {
      r.Add("resource: " + resource.name + " at " + Hex32(resource.address) + ", " + std::to_string(resource.size) +
            " bytes");
    }
    if (h.delta) {
      r.Add("delta patch: target " + xex::VersionText(h.delta->target_version) + ", source " +
            xex::VersionText(h.delta->source_version) + ", " + std::to_string(h.delta->size) + " bytes");
    }
    if (!x.image.ok && !h.IsPatch()) {
      r.Add("image: not decoded: " + x.image.error, true);
    }
  }

  void WritePe(Report& r) {
    r.Section("PE SECTIONS");
    if (!xex_ || !xex_->image.ok) {
      r.Add("not available");
      return;
    }
    const xex::Pe& pe = xex_->pe;
    if (!pe.valid) {
      r.Add("invalid: " + pe.error, true);
      return;
    }
    r.Add("machine: " + Hex32(pe.machine) + "; timestamp: " + Hex32(pe.timestamp) + "; size of image: " +
          Hex32(pe.size_of_image) + "; entry: " + Hex32(pe.entry_rva));
    for (const xex::Section& s : pe.sections) {
      r.Add(s.name + ": va " + Hex32(s.virtual_address) + ", size " + Hex32(s.virtual_size) + ", flags " +
            Hex32(s.characteristics));
    }
    r.Add("pdata functions: " + std::to_string(pe.functions.size()) +
          (pe.functions_error.empty() ? std::string() : "; " + pe.functions_error));
  }

  void WriteImports(Report& r) {
    r.Section("IMPORT LIBRARIES");
    if (!xex_ || !xex_->header.valid) {
      r.Add("not available");
      r.Section("IMPORT ORDINALS");
      r.Add("not available");
      return;
    }
    const XexFacts& x = *xex_;
    for (const xex::ImportLibrary& lib : x.header.imports) {
      r.Add(lib.name + ": version " + xex::VersionText(lib.version) + ", min " + xex::VersionText(lib.min_version) +
            ", " + std::to_string(lib.records.size()) + " records");
    }
    r.Section("IMPORT ORDINALS");
    if (!x.image.ok) {
      r.Add("not available: the image was not decoded");
      return;
    }
    std::map<uint8_t, std::set<uint16_t>> by_library;
    for (const xex::ImportRecord& record : x.records) {
      by_library[record.library].insert(record.ordinal);
    }
    for (size_t i = 0; i < x.header.imports.size(); ++i) {
      r.Add(x.header.imports[i].name + ": " + std::to_string(by_library[uint8_t(i)].size()) + " distinct ordinals");
    }
    if (x.unreadable_records > 0) {
      r.Add("records outside the image: " + std::to_string(x.unreadable_records));
    }
    r.Add("ordinals sha256: " + x.ordinals_sha256, true);
  }

  void WriteModules(Report& r) {
    r.Section("MODULE INVENTORY");
    if (modules_.empty()) {
      r.Add("no executables or libraries listed");
      return;
    }
    for (const Module& m : modules_) {
      r.Add(m.path + ": " + std::to_string(m.size) + " bytes" + (m.sha256.empty() ? "" : ", sha256 " + m.sha256));
    }
    if (modules_omitted_ > 0) {
      r.Add(std::to_string(modules_omitted_) + " more not listed");
    }
  }

  void WriteRequired(Report& r) {
    r.Section("REQUIRED FILES");
    if (d_.format != SourceFormat::kXdvdfsImage && d_.format != SourceFormat::kExtractedFolder) {
      r.Add("not checked: not a disc source");
      return;
    }
    if (required_present_ == 0 && missing_.empty()) {
      r.Add("not checked");
      return;
    }
    r.Add("present: " + std::to_string(required_present_) + " of " + std::to_string(game_.required_files.size()), true);
    for (size_t i = 0; i < missing_.size() && i < kMaxListedFiles; ++i) {
      r.Add(missing_[i]);
    }
    if (missing_.size() > kMaxListedFiles) {
      r.Add(std::to_string(missing_.size() - kMaxListedFiles) + " more problems not listed");
    }
  }

  void WriteContent(Report& r) {
    r.Section("CONTENT CLASSIFICATION");
    r.Add(std::string("build: ") + BuildClassName(d_.build), true);
    if (executable_build_) {
      r.Add(std::string("executable alone: ") + BuildClassName(*executable_build_));
    }
    r.Add(std::string("title update present: ") + (d_.title_update_present ? "yes" : "no"));
    r.Add("content is diagnosed only: no Title Update or DLC is applied, and saves are never read or changed");
  }

  void WriteTitleUpdate(Report& r) {
    r.Section("TITLE UPDATE COMPATIBILITY");
    if (!d_.title_update_present) {
      r.Add("none present");
      return;
    }
    std::optional<uint32_t> title, media, base;
    if (xex_ && xex_->header.execution) {
      title = xex_->header.execution->title_id;
      media = xex_->header.execution->media_id;
      base = xex_->header.execution->base_version;
    } else if (package_open_) {
      title = package_.metadata().title_id;
      media = package_.metadata().media_id;
      base = package_.metadata().base_version;
    }
    if (xex_ && xex_->header.delta) {
      base = xex_->header.delta->source_version;
    }
    if (!title) {
      r.Add("the update's executable could not be read");
    } else {
      const bool same_title = *title == game_.title_id;
      const bool same_media = *media == game_.media_id;
      const bool same_base = *base == manifest::kVersion;
      r.Add("title: " + std::string(same_title ? "matches" : "differs") + "; media: " +
            (same_media ? "matches" : "differs") + "; base version " + xex::VersionText(*base) + ", supported " +
            xex::VersionText(manifest::kVersion));
      r.Add(std::string("targets the supported build: ") + (same_title && same_media && same_base ? "yes" : "no"),
            true);
    }
    r.Add("decision: not applied; this port supports no Title Update", true);
  }

  void WriteFingerprints(Report& r) {
    r.Section("BUILD FINGERPRINTS");
    if (!xex_ || !xex_->hashed) {
      r.Add("not available");
      return;
    }
    const XexFacts& x = *xex_;
    const auto same = [](bool equal) { return equal ? "same" : "differs"; };
    r.Add(std::string("xex sha256: ") + same(x.sha256 == game_.xex_sha256 && x.size == game_.xex_size), true);
    if (!x.header.valid) {
      return;
    }
    r.Add(std::string("image size: ") + same(x.header.image_size == manifest::kImageSize));
    if (x.pe.valid) {
      r.Add(std::string("pe timestamp: ") + same(x.pe.timestamp == manifest::kPeTimestamp));
    }
    const auto& imports = x.header.imports;
    bool libraries = imports.size() == std::size(manifest::kImportLibraries);
    for (size_t i = 0; libraries && i < imports.size(); ++i) {
      const manifest::ImportLibrary& known = manifest::kImportLibraries[i];
      libraries = Lower(imports[i].name) == known.name && imports[i].version == known.version &&
                  imports[i].min_version == known.min_version && imports[i].records.size() == known.records;
    }
    r.Add(std::string("import libraries: ") + same(libraries));
    if (!x.ordinals_sha256.empty()) {
      r.Add(std::string("import ordinals: ") + same(x.ordinals_sha256 == manifest::kImportOrdinalsSha256));
    }
    for (const auto& [section, sha] : x.section_hashes) {
      const auto known = std::find_if(std::begin(manifest::kCodeSections), std::end(manifest::kCodeSections),
                                      [&](const manifest::CodeSection& c) { return section->name == c.name; });
      const uint32_t address = x.image.base + section->virtual_address;
      const bool match = known != std::end(manifest::kCodeSections) && known->address == address &&
                         known->size == section->virtual_size && sha == known->sha256;
      r.Add("code " + section->name + " sha256 " + (sha.empty() ? std::string("outside the image") : sha) + ": " +
            (known == std::end(manifest::kCodeSections) ? "no counterpart" : same(match)));
    }
  }

  void WriteLocators(Report& r) {
    r.Section("LOCATOR RESULTS");
    if (!xex_ || !xex_->scan) {
      r.Add("not run: " + std::string(!xex_ || !xex_->header.valid ? "no readable executable"
                                       : xex_->header.IsPatch()      ? "a delta patch has no code to search"
                                       : !xex_->image.ok             ? "the image was not decoded"
                                                                     : "a different title"));
      return;
    }
    const locators::Scan& scan = *xex_->scan;
    r.Add("bytes scanned: " + std::to_string(scan.bytes_scanned) + (scan.cancelled ? "; cancelled" : "") +
          (scan.limited ? "; limit reached" : ""));
    for (const locators::Result& result : scan.results) {
      std::string line = result.spec->name + ": " + locators::StatusName(result.status) + "; " + result.reason;
      for (const locators::Candidate& c : result.candidates) {
        line += "; " + Hex32(c.address) + (c.extent ? "/" + std::to_string(c.extent) : "");
      }
      r.Add(line, true);
    }
  }

  void WriteFeatures(Report& r) {
    r.Section("FEATURE COMPATIBILITY");
    std::vector<std::string> features;
    for (const locators::Spec& spec : locators::ProductionSpecs()) {
      if (std::find(features.begin(), features.end(), spec.feature) == features.end()) {
        features.push_back(spec.feature);
      }
    }
    for (const std::string& feature : features) {
      std::string evidence;
      for (const locators::Result& result : d_.locators) {
        if (result.spec->feature == feature) {
          evidence += (evidence.empty() ? "" : ", ") + result.spec->name + " " + locators::StatusName(result.status);
        }
      }
      const std::string verdict = d_.build == BuildClass::kSupportedBuild ? "available on the approved build"
                                                                          : "blocked: only the approved build runs";
      r.Add(feature + ": " + verdict + (evidence.empty() ? "" : "; " + evidence));
    }
  }

  void WriteDecision(Report& r) {
    r.Section("INSTALL DECISION");
    r.Add(std::string("decision: ") + (d_.install_allowed ? "INSTALL" : "BLOCKED"), true);
    r.Add(std::string("status: ") + InstallStatusName(d_.status), true);
    r.Add("reason: " + d_.detail, true);
    r.Add("the source was only read; the installed game, saves and settings were not changed by this check", true);
  }

  void WriteErrors(Report& r) {
    r.Section("ERRORS AND LIMITATIONS");
    for (const std::string& error : errors_) {
      r.Add("error: " + error, true);
    }
    if (xex_) {
      for (const std::string& problem : xex_->header.problems) {
        r.Add("header: " + problem);
      }
    }
    r.Add(context_.lzx ? "limitation: delta images are not decoded; their code is not searched"
                       : "limitation: LZX-compressed and delta images are not decoded; their code is not searched");
    r.Add("limitation: locators compare instruction words only; guest code is never executed");
    r.Add("this report is written to the local launcher log only and is never sent automatically");
  }

  const fs::path& source_;
  const DiagnosticsContext& context_;
  const GameDescriptor& game_;
  BuildDiagnosis d_;
  uint64_t source_size_ = 0;
  std::optional<XexFacts> xex_;
  std::optional<BuildClass> executable_build_;
  stfs::Package package_;
  bool package_open_ = false;
  std::string package_problem_;
  std::vector<Module> modules_;
  size_t modules_omitted_ = 0;
  size_t hashed_modules_ = 0;
  size_t file_count_ = 0;
  bool listing_truncated_ = false;
  std::vector<std::string> missing_;
  size_t required_present_ = 0;
  std::string ambiguous_;
  std::vector<std::string> errors_;
};

}  // namespace

const char* SourceFormatName(SourceFormat format) {
  switch (format) {
    case SourceFormat::kNone: return "NONE";
    case SourceFormat::kXdvdfsImage: return "XDVDFS_IMAGE";
    case SourceFormat::kExtractedFolder: return "EXTRACTED_FOLDER";
    case SourceFormat::kXexFile: return "XEX";
    case SourceFormat::kXexpFile: return "XEXP";
    case SourceFormat::kStfsCon: return "STFS_CON";
    case SourceFormat::kStfsLive: return "STFS_LIVE";
    case SourceFormat::kStfsPirs: return "STFS_PIRS";
    case SourceFormat::kUnknown: return "UNKNOWN";
  }
  return "UNKNOWN";
}

const char* FormatClassName(FormatClass format_class) {
  switch (format_class) {
    case FormatClass::kSupportedInstall: return "SUPPORTED_INSTALL_FORMAT";
    case FormatClass::kUnsupportedInstall: return "UNSUPPORTED_INSTALL_FORMAT";
    case FormatClass::kInvalidPackage: return "INVALID_PACKAGE";
    case FormatClass::kUnrecognized: return "UNRECOGNIZED_FORMAT";
  }
  return "UNRECOGNIZED_FORMAT";
}

const char* BuildClassName(BuildClass build) {
  switch (build) {
    case BuildClass::kSupportedBuild: return "SUPPORTED_BUILD";
    case BuildClass::kUnknownBuildSameTitle: return "UNKNOWN_BUILD_SAME_TITLE";
    case BuildClass::kKnownTitleDifferentMedia: return "KNOWN_TITLE_DIFFERENT_MEDIA";
    case BuildClass::kIncompatibleTitleUpdate: return "INCOMPATIBLE_TITLE_UPDATE";
    case BuildClass::kMissingRequiredModule: return "MISSING_REQUIRED_MODULE";
    case BuildClass::kUnsupportedContent: return "UNSUPPORTED_CONTENT";
    case BuildClass::kWrongTitle: return "WRONG_TITLE";
    case BuildClass::kInvalidMedia: return "INVALID_MEDIA";
  }
  return "INVALID_MEDIA";
}

BuildDiagnosis DiagnoseSource(const fs::path& source, const DiagnosticsContext& context, const GameDescriptor& game) {
  return Diagnoser(source, context, game).Run();
}

InstallResult ImportGame(const fs::path& source, const fs::path& game_dir, const InstallHooks& hooks,
                         const DiagnosticsContext& context, const GameDescriptor& game, const FileOps& ops) {
  bool stop = false;
  DiagnosticsContext checked = context;
  checked.cancelled = [&]() {
    if (!stop && hooks.progress && !hooks.progress({kPhaseChecking, 0, 0})) {
      stop = true;
    }
    return stop || (context.cancelled && context.cancelled());
  };
  if (checked.cancelled()) {
    return {InstallStatus::kCancelled, "cancelled before the source was checked"};
  }
  BuildDiagnosis diagnosis = DiagnoseSource(source, checked, game);
  InstallResult result;
  if (diagnosis.install_allowed && !diagnosis.cancelled) {
    result = InstallGame(source, game_dir, hooks, game, ops);
  } else {
    result.status = diagnosis.status;
    result.detail = diagnosis.detail;
  }
  result.diagnostics = std::move(diagnosis.lines);
  result.identity = std::move(diagnosis.identity);
  return result;
}

}  // namespace iron_man_2
