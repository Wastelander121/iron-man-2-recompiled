// Identifies what the player selected before anything is installed, and writes everything needed to support an
// unknown build into one bounded report for the launcher log. Read-only: nothing is extracted, patched, registered or
// executed, and a result never makes a build supported; only the approved XEX fingerprint does.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "build_locators.h"
#include "game_files.h"
#include "xex_info.h"

namespace iron_man_2 {

inline constexpr char kDiagnosticsSchema[] = "im2-build-diagnostics/1";
inline constexpr char kDiagnosticsBegin[] = "=== IM2 BUILD DIAGNOSTICS BEGIN ===";
inline constexpr char kDiagnosticsEnd[] = "=== IM2 BUILD DIAGNOSTICS END ===";
inline constexpr size_t kMaxReportLines = 400;
inline constexpr size_t kMaxReportBytes = 32 * 1024;
inline constexpr size_t kMaxSourceFiles = 20000;
inline constexpr size_t kMaxListedFiles = 24;
inline constexpr size_t kMaxHashedModules = 8;
inline constexpr uint64_t kMaxHashedModuleBytes = 64ull << 20;
inline constexpr uint64_t kMaxExecutableBytes = 128ull << 20;

enum class SourceFormat { kNone, kXdvdfsImage, kExtractedFolder, kXexFile, kXexpFile, kStfsCon, kStfsLive, kStfsPirs, kUnknown };
enum class FormatClass { kSupportedInstall, kUnsupportedInstall, kInvalidPackage, kUnrecognized };
enum class BuildClass {
  kSupportedBuild,
  kUnknownBuildSameTitle,
  kKnownTitleDifferentMedia,
  kIncompatibleTitleUpdate,
  kMissingRequiredModule,
  kUnsupportedContent,
  kWrongTitle,
  kInvalidMedia,
};

const char* SourceFormatName(SourceFormat format);
const char* FormatClassName(FormatClass format_class);
const char* BuildClassName(BuildClass build);

struct DiagnosticsContext {
  std::string port_version;
  std::string host_platform;  // empty: this build's platform
  xex::Cancelled cancelled;
  locators::Limits limits;
  xex::LzxDecompress lzx = nullptr;
};

struct BuildDiagnosis {
  SourceFormat format = SourceFormat::kUnknown;
  FormatClass format_class = FormatClass::kUnrecognized;
  BuildClass build = BuildClass::kInvalidMedia;
  bool install_allowed = false;
  bool cancelled = false;
  InstallStatus status = InstallStatus::kNotAnInstallSource;  // the import's result when it is not allowed
  std::string detail;
  std::string identity;
  std::vector<std::string> lines;  // the report, kDiagnosticsBegin to kDiagnosticsEnd
  std::optional<xex::ExecutionInfo> execution;
  std::string xex_sha256;  // the base executable's, upper-case hex
  bool title_update_present = false;
  std::vector<locators::Result> locators;
};

BuildDiagnosis DiagnoseSource(const std::filesystem::path& source, const DiagnosticsContext& context,
                              const GameDescriptor& game = IronMan2Game());

// The diagnosis runs first, on the source alone; only an approved build in an installable format reaches
// InstallGame. The report is returned either way, for the log.
InstallResult ImportGame(const std::filesystem::path& source, const std::filesystem::path& game_dir,
                         const InstallHooks& hooks, const DiagnosticsContext& context,
                         const GameDescriptor& game = IronMan2Game(), const FileOps& ops = {});

}  // namespace iron_man_2
