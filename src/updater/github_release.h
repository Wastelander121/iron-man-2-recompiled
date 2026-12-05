#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "updater/version.h"

namespace trg::update {

struct ReleaseAsset {
  std::string name;
  std::string download_url;
  std::string digest;
  std::uint64_t size = 0;

  std::optional<std::string> sha256() const;
};

struct Release {
  std::string tag;
  SemanticVersion version;
  bool draft = false;
  bool prerelease = false;
  std::string html_url;
  std::string notes;
  std::vector<ReleaseAsset> assets;
};

inline constexpr size_t kMaxReleaseNotesBytes = 4096;

std::optional<Release> ParseRelease(std::string_view json, std::string* error = nullptr);
bool IsInstallableRelease(const Release& release);
// The one asset with exactly this name; null when it is missing or published more than once.
const ReleaseAsset* FindAsset(const Release& release, std::string_view name);
size_t CountAssets(const Release& release, std::string_view name);
std::optional<std::string> ParseSha256Digest(std::string_view digest);
// The hash a sha256sum-style file gives for exactly `asset_name`. Bare hashes, other names, malformed lines and
// more than one line for the name are refused.
std::optional<std::string> ParseSha256File(std::string_view content, std::string_view asset_name);

}  // namespace trg::update
