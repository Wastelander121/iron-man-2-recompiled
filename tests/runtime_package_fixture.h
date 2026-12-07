#pragma once

// Synthetic Windows release packages of the modular runtime, laid out as tools/package-release.ps1 stages them.

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "runtime_package.h"
#include "updater/sha256.h"

namespace runtime_package_fixture {

using Files = std::vector<std::pair<std::string, std::string>>;

inline const std::string kFingerprint = "5f0c2a9e41b7d3386a1e0f9c72d4b8e6a3c5f1d0e9b8a7c6d5e4f3a2b1c0d9e8";
inline const std::string kOtherFingerprint = "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90";

inline std::string ModuleBytes(const std::string& name, const std::string& build = "patched") {
  return "MZ synthetic " + build + " build of " + name;
}

inline const std::string* Find(const Files& files, const std::string& path) {
  const auto it = std::find_if(files.begin(), files.end(), [&](const auto& file) { return file.first == path; });
  return it == files.end() ? nullptr : &it->second;
}

// The stamp records each Release module and its RelWithDebInfo twin, as tools/rexruntime-patch.ps1 writes it.
inline std::string Stamp(const Files& files, const std::vector<std::string>& modules, const std::string& fingerprint) {
  std::string text = "sdk_version=0.13.1\nsdk_commit=0834472ee354e10b90555019c89a921dc14369f0\ninputs_sha256=" +
                     fingerprint + "\ncompiler=synthetic\npatches=0001-synthetic.patch\n";
  for (const std::string& module : modules) {
    const std::string* content = Find(files, module);
    const std::string stem = module.substr(0, module.size() - 4);
    text += trg::update::Sha256Hex(content ? *content : std::string()) + "  bin/" + module + "\n";
    text += trg::update::Sha256Hex(ModuleBytes(stem + "rd.dll")) + "  bin/" + stem + "rd.dll\n";
  }
  return text;
}

inline Files Package(const std::vector<std::string>& modules, const std::string& fingerprint = kFingerprint) {
  Files files = {{std::string(iron_man_2::kProgramName), "MZ program built against " + fingerprint},
                 {"trg-updater.exe", "MZ update helper"},
                 {"README.txt", "Iron Man 2 Recompiled"},
                 {"licenses/ReXGlue-LICENSE.txt", "license"}};
  for (const std::string& module : modules) {
    files.emplace_back(module, ModuleBytes(module));
  }
  files.emplace_back(std::string(iron_man_2::kRuntimeStampName), Stamp(files, modules, fingerprint));
  return files;
}

inline Files Without(Files files, const std::string& path) {
  files.erase(std::remove_if(files.begin(), files.end(), [&](const auto& file) { return file.first == path; }),
              files.end());
  return files;
}

inline Files With(Files files, const std::string& path, const std::string& content) {
  files = Without(std::move(files), path);
  files.emplace_back(path, content);
  return files;
}

// The v0.10 release layout: one runtime library and one GPU plugin, no stamp.
inline Files MonolithicPackage() {
  return {{std::string(iron_man_2::kProgramName), "MZ v0.10 program"},
          {"trg-updater.exe", "MZ update helper"},
          {"rexruntime.dll", "MZ v0.10 runtime"},
          {"rexgpu-xenos.dll", "MZ v0.10 GPU plugin"},
          {"README.txt", "Iron Man 2 Recompiled"}};
}

// The files tools/package-release.ps1 required before the modular runtime, which an installed v0.10 launcher demands.
inline std::vector<std::string> MonolithicRequiredFiles() {
  return {std::string(iron_man_2::kProgramName), "rexruntime.dll", "rexgpu-xenos.dll"};
}

}  // namespace runtime_package_fixture
