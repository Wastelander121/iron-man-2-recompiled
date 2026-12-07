#include "runtime_package.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <system_error>

#include "updater/sha256.h"
#include "updater/update_paths.h"

#ifndef IM2_RELEASE_RUNTIME_DLLS
#error "IM2_RELEASE_RUNTIME_DLLS must list the Release runtime libraries (cmake/Sdk.cmake)"
#endif

namespace iron_man_2 {
namespace {

namespace fs = std::filesystem;

std::string Lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}

struct Stamp {
  std::map<std::string, std::string> values;
  std::map<std::string, std::string> hashes;
};

std::optional<Stamp> ReadStamp(const fs::path& file) {
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(file, ec)) || fs::file_size(file, ec) > (1u << 20) || ec) {
    return std::nullopt;
  }
  std::ifstream in(file, std::ios::binary);
  Stamp stamp;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.size() > 66 && line.compare(64, 2, "  ") == 0 && trg::update::IsValidSha256(line.substr(0, 64))) {
      stamp.hashes[line.substr(66)] = trg::update::NormalizeSha256(line.substr(0, 64));
    } else if (const size_t equals = line.find('='); equals != std::string::npos && equals > 0) {
      stamp.values[line.substr(0, equals)] = line.substr(equals + 1);
    }
  }
  return stamp;
}

bool IsLowerHex(std::string_view text, size_t size) {
  return text.size() == size &&
         std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// The program compares the stamp's fingerprint with the one it was built against, so the text is in its image.
bool FileContains(const fs::path& file, std::string_view needle) {
  std::ifstream in(file, std::ios::binary);
  if (!in || needle.empty()) {
    return false;
  }
  std::string window;
  std::string chunk(1u << 20, '\0');
  while (in) {
    in.read(chunk.data(), std::streamsize(chunk.size()));
    const std::streamsize got = in.gcount();
    if (got <= 0) {
      break;
    }
    window.append(chunk.data(), size_t(got));
    if (window.find(needle) != std::string::npos) {
      return true;
    }
    window.erase(0, window.size() - std::min(window.size(), needle.size() - 1));
  }
  return false;
}

}  // namespace

std::vector<std::string> ReleaseRuntimeModules() {
  std::vector<std::string> modules;
  const std::string_view list = IM2_RELEASE_RUNTIME_DLLS;
  size_t start = 0;
  while (start < list.size()) {
    const size_t comma = std::min(list.find(',', start), list.size());
    if (comma > start) {
      modules.emplace_back(list.substr(start, comma - start));
    }
    start = comma + 1;
  }
  return modules;
}

std::vector<std::string> RetiredRuntimeFiles() {
  return {"rexruntime.dll", "rexgpu-xenos.dll"};
}

std::string RuntimePackageProblem(const fs::path& root, const std::vector<std::string>& modules,
                                  const std::vector<std::string>& retired) {
  if (modules.empty()) {
    return "This build does not know its runtime libraries.";
  }
  const std::optional<Stamp> stamp = ReadStamp(root / std::string(kRuntimeStampName));
  if (!stamp) {
    return "The update has no runtime stamp (" + std::string(kRuntimeStampName) + ").";
  }
  const auto value = [&](const char* key) {
    const auto it = stamp->values.find(key);
    return it == stamp->values.end() ? std::string() : it->second;
  };
  const std::string fingerprint = value("inputs_sha256");
  if (!IsLowerHex(fingerprint, 64) || !IsLowerHex(value("sdk_commit"), 40) || value("sdk_version").empty()) {
    return "The update's runtime stamp is damaged.";
  }

  std::error_code ec;
  std::set<std::string> allowed;
  for (const std::string& module : modules) {
    allowed.insert(Lower(module));
    const fs::path file = root / module;
    if (!fs::is_regular_file(fs::symlink_status(file, ec))) {
      return "The update is missing the runtime library " + module + ".";
    }
    const auto recorded = stamp->hashes.find("bin/" + module);
    if (recorded == stamp->hashes.end()) {
      return "The update's runtime stamp does not record " + module + ".";
    }
    std::string error;
    if (trg::update::Sha256FileHex(file, error) != recorded->second) {
      return module + " in the update is not the library its runtime stamp records (a stale, stock or foreign build).";
    }
  }
  if (!FileContains(root / std::string(kProgramName), fingerprint)) {
    return std::string(kProgramName) + " in the update was not built against the runtime it carries.";
  }

  std::set<std::string> retired_names;
  for (const std::string& name : retired) {
    retired_names.insert(Lower(name));
  }
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::file_status status = it->symlink_status(ec);
    if (ec || !fs::is_regular_file(status)) {
      continue;
    }
    std::string relative = Lower(trg::update::Utf8Path(it->path().lexically_relative(root)));
    std::replace(relative.begin(), relative.end(), '\\', '/');
    if (retired_names.contains(relative)) {
      return "The update mixes the old runtime file " + relative + " with the modular runtime.";
    }
    if (relative.ends_with(".dll") && !allowed.contains(relative)) {
      return "The update contains a runtime library this version does not use: " + relative + ".";
    }
  }
  if (ec) {
    return "Cannot read the update staging folder.";
  }
  return {};
}

}  // namespace iron_man_2
