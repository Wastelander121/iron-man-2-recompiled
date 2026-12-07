#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace iron_man_2 {

inline constexpr std::string_view kRuntimeStampName = "rexruntime-patch.txt";
inline constexpr std::string_view kProgramName = "iron_man_2.exe";

// The Release runtime libraries beside iron_man_2.exe, from the active stack's baseline.env.
std::vector<std::string> ReleaseRuntimeModules();

// Files only the v0.10 monolithic runtime installed. A package never carries them; an update removes them.
std::vector<std::string> RetiredRuntimeFiles();

// Empty when `root` holds every module, each the file its own runtime stamp records, a program built against that
// stamp, and no other runtime library; otherwise the reason it must not be installed.
std::string RuntimePackageProblem(const std::filesystem::path& root, const std::vector<std::string>& modules,
                                  const std::vector<std::string>& retired);

}  // namespace iron_man_2
