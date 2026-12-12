// src/update_config.cpp under hostile updater test variables, built once as Release compiles it and once with
// IM2_UPDATE_TEST_OVERRIDES. Nothing is read from or written to the disk or the network.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "port_version.h"
#include "update_config.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

constexpr const char* kHash = "0000000000000000000000000000000000000000000000000000000000000000";

// update_config.cpp reads the C runtime's environment, which SetEnvironmentVariable does not change on Windows.
void Set(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

trg::update::UpdateConfig Config(const char* test_mode) {
  Set("IM2_UPDATE_TEST", test_mode);
  return iron_man_2::MakeUpdateConfig("im2_update_config_install");
}

void CheckReleaseSource(const trg::update::UpdateConfig& config) {
  CHECK(config.releases_url == "https://api.github.com/repos/saulob/iron-man-2-recompiled/releases/latest");
  CHECK(config.download_url_prefix == "https://github.com/saulob/iron-man-2-recompiled/releases/download/");
  CHECK(config.allowed_hosts == trg::update::GitHubReleaseHosts());
  CHECK(!config.url_filter);
}

void CheckIgnored(const trg::update::UpdateConfig& config) {
  CheckReleaseSource(config);
  CHECK(config.current_version == iron_man_2::PortVersion());
  CHECK(!config.release_json_override);
  CHECK(!config.sha256_override);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Set("IM2_UPDATE_TEST_CURRENT_VERSION", "9.9.9");
  Set("IM2_UPDATE_TEST_RELEASE_JSON", "im2_update_config_release.json");
  Set("IM2_UPDATE_TEST_ASSET_SHA256", kHash);

  CheckIgnored(Config(""));
  CheckIgnored(Config("0"));
#if defined(IM2_UPDATE_TEST_OVERRIDES)
  const trg::update::UpdateConfig config = Config("1");
  CheckReleaseSource(config);
  CHECK(config.current_version == "9.9.9");
  CHECK(config.release_json_override == std::filesystem::path("im2_update_config_release.json"));
  CHECK(config.sha256_override == std::string(kHash));
  const char* mode = "development";
#else
  CheckIgnored(Config("1"));
  const char* mode = "release";
#endif
  std::printf("update config (%s): %d checks, %d failures\n", mode, g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
