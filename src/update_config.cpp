#include "update_config.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <rex/logging/log_category.h>

#include "platform.h"
#include "port_version.h"
#include "runtime_package.h"
#include "update_restart_arguments.h"
#include "updater/update_platform.h"

namespace iron_man_2 {
namespace {

constexpr const char* kReleasesUrl =
    "https://api.github.com/repos/saulob/iron-man-2-recompiled/releases/latest";
constexpr const char* kDownloadUrlPrefix =
    "https://github.com/saulob/iron-man-2-recompiled/releases/download/";

#if defined(IM2_UPDATE_TEST_OVERRIDES)
std::optional<std::string> Environment(const char* name) {
#if defined(_WIN32)
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || !value) {
    return std::nullopt;
  }
  std::string result(value);
  std::free(value);
  if (result.empty()) {
    return std::nullopt;
  }
  return result;
#else
  const char* value = std::getenv(name);
  if (!value || !*value) {
    return std::nullopt;
  }
  return std::string(value);
#endif
}

bool TestMode() {
  const std::optional<std::string> value = Environment("IM2_UPDATE_TEST");
  return value && *value == "1";
}

std::optional<std::string> TestVariable(const char* name) {
  if (!TestMode()) {
    return std::nullopt;
  }
  return Environment(name);
}
#endif

}  // namespace

trg::update::UpdateConfig MakeUpdateConfig(const std::filesystem::path& install_dir) {
  using trg::update::SemanticVersion;
  using trg::update::UpdatePackageKind;

  trg::update::UpdateConfig config;
  config.current_version = PortVersion();
  config.releases_url = kReleasesUrl;
  config.download_url_prefix = kDownloadUrlPrefix;
  config.user_agent = "IronMan2Recompiled-Updater/" + PortVersion();
  config.install_dir = install_dir;
  config.restart_arguments = UpdateRestartArguments(trg::update::CurrentProcessArguments());

#if defined(_WIN32)
  config.package_kind = UpdatePackageKind::kZip;
  config.asset_name = [](const SemanticVersion& version) {
    return "IronMan2Recompiled-v" + version.CoreString() + "-windows-x64.zip";
  };
  config.checksum_asset_name = [](const SemanticVersion& version) {
    return "IronMan2Recompiled-v" + version.CoreString() + "-windows-x64.zip.sha256";
  };
  config.restart_executable = install_dir / kProgramName;
  config.required_staged_files = {std::string(kProgramName), "trg-updater.exe", std::string(kRuntimeStampName)};
  const std::vector<std::string> modules = ReleaseRuntimeModules();
  config.required_staged_files.insert(config.required_staged_files.end(), modules.begin(), modules.end());
  config.retired_files = RetiredRuntimeFiles();
  config.validate_staging = [modules, retired = config.retired_files](const std::filesystem::path& root) {
    return RuntimePackageProblem(root, modules, retired);
  };
  config.install_supported = std::filesystem::exists(install_dir / "trg-updater.exe");
  if (!config.install_supported) {
    config.install_unsupported_reason =
        "The update helper is missing from this installation. Reinstall this release to enable automatic updates.";
  }
#else
  config.package_kind = UpdatePackageKind::kAppImage;
  config.asset_name = [](const SemanticVersion& version) {
    return "IronMan2Recompiled-v" + version.CoreString() + "-x86_64.AppImage";
  };
  config.checksum_asset_name = [](const SemanticVersion& version) {
    return "IronMan2Recompiled-v" + version.CoreString() + "-x86_64.AppImage.sha256";
  };
  std::filesystem::path appimage;
  if (trg::update::HasOriginalAppImage(appimage)) {
    config.appimage_path = appimage;
    config.restart_executable = appimage;
    config.install_supported = true;
  } else {
    config.install_unsupported_reason = "Automatic installation needs the AppImage with its original file name.";
  }
#endif

  config.log = [](std::string_view text) { REXLOG_INFO("Updater: {}", text); };

#if defined(IM2_UPDATE_TEST_OVERRIDES)
  if (const std::optional<std::string> version = TestVariable("IM2_UPDATE_TEST_CURRENT_VERSION"); version) {
    config.current_version = *version;
    REXLOG_WARN("Updater test mode: reporting version {}", config.current_version);
  }
  if (const std::optional<std::string> json = TestVariable("IM2_UPDATE_TEST_RELEASE_JSON"); json) {
    config.release_json_override = PathFromUtf8(*json);
  }
  if (const std::optional<std::string> hash = TestVariable("IM2_UPDATE_TEST_ASSET_SHA256"); hash) {
    config.sha256_override = *hash;
  }
#endif
  return config;
}

}  // namespace iron_man_2
