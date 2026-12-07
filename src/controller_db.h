#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sdl_pads.h"

namespace iron_man_2 {

inline constexpr std::string_view kControllerDbFilename = "gamecontrollerdb.txt";
inline constexpr std::string_view kHidMappingsFileSetting = "hid.sdl.mappings_file";

enum class ControllerDbSource { kNone, kCustom, kUserData, kPortFolder };

const char* ControllerDbSourceName(ControllerDbSource source);

// The user data folder wins over the port folder; duplicates collapse to one entry.
std::vector<std::filesystem::path> ResolveControllerDbCandidates(const std::filesystem::path& user_data_root,
                                                                 const std::filesystem::path& port_folder);

// Only regular files count, so a folder or a dangling link named like the database is skipped.
std::optional<std::filesystem::path> FindFirstExistingControllerDb(
    const std::vector<std::filesystem::path>& candidates);

std::string SanitizeDeviceName(std::string_view name);

// No serial numbers or paths, so the line is safe to share in a report.
std::string FormatUnmappedJoystickDiagnostic(std::string_view name, std::string_view guid, uint16_t vendor,
                                             uint16_t product, std::string_view backend, std::string_view reason);

struct ControllerDbChoice {
  ControllerDbSource source = ControllerDbSource::kNone;
  std::filesystem::path path;
};

// Leaves an explicit hid_mappings_file untouched; otherwise points it at the first
// gamecontrollerdb.txt found, or clears it so SDL's built-in mappings apply silently.
ControllerDbChoice ConfigureHidMappingsFile(const std::filesystem::path& user_data_root,
                                            const std::filesystem::path& port_folder);

struct ControllerDbLoadResult {
  bool attempted = false;
  bool succeeded = false;
  int mappings_added = 0;
  std::string error;
};

// Never fails startup: a missing or unreadable file only costs its extra mappings.
ControllerDbLoadResult LoadControllerDatabaseIntoSdl(const RuntimeSdl& sdl, const std::filesystem::path& path);

// Loads the configured database into the runtime's SDL once per distinct path, for the launcher's controllers.
ControllerDbLoadResult LoadConfiguredControllerDatabaseIntoSdlOnce();

void LogUnmappedSdlJoysticks(const RuntimeSdl& sdl, UnmappedJoystickTracker& tracker);

void LogLauncherControllerBackend(std::string_view backend);

}  // namespace iron_man_2
