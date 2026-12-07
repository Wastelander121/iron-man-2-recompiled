#include "controller_db.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <system_error>

#include <rex/string/path.h>
#include <rex/string/text.h>
#include <rex/logging/log_category.h>

#include "runtime_sdl.h"
#include "sdl_pads.h"
#include "setting_access.h"

namespace iron_man_2 {
namespace {

namespace fs = std::filesystem;

std::mutex g_db_mutex;
fs::path g_configured_path;
fs::path g_loaded_path;

bool SameFile(const fs::path& a, const fs::path& b) {
  if (a == b) {
    return true;
  }
  std::error_code ec;
  return fs::exists(a, ec) && fs::exists(b, ec) && fs::equivalent(a, b, ec) && !ec;
}

}  // namespace

const char* ControllerDbSourceName(ControllerDbSource source) {
  switch (source) {
    case ControllerDbSource::kCustom:
      return "custom hid_mappings_file";
    case ControllerDbSource::kUserData:
      return "user data folder";
    case ControllerDbSource::kPortFolder:
      return "port folder";
    case ControllerDbSource::kNone:
    default:
      return "none";
  }
}

std::vector<fs::path> ResolveControllerDbCandidates(const fs::path& user_data_root, const fs::path& port_folder) {
  std::vector<fs::path> candidates;
  for (const fs::path* dir : {&user_data_root, &port_folder}) {
    if (dir->empty()) {
      continue;
    }
    const fs::path file = (*dir / kControllerDbFilename).lexically_normal();
    if (std::none_of(candidates.begin(), candidates.end(),
                     [&file](const fs::path& existing) { return SameFile(existing, file); })) {
      candidates.push_back(file);
    }
  }
  return candidates;
}

std::optional<fs::path> FindFirstExistingControllerDb(const std::vector<fs::path>& candidates) {
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (fs::is_regular_file(candidate, ec) && !ec) {
      return candidate;
    }
  }
  return std::nullopt;
}

std::string SanitizeDeviceName(std::string_view name) {
  constexpr size_t kMaxName = 95;
  std::string clean;
  clean.reserve(std::min(name.size(), kMaxName));
  for (char c : name) {
    if (clean.size() >= kMaxName) {
      break;
    }
    const auto uc = static_cast<unsigned char>(c);
    clean.push_back(uc < 0x20 || uc == 0x7f ? ' ' : c);
  }
  return clean;
}

std::string FormatUnmappedJoystickDiagnostic(std::string_view name, std::string_view guid, uint16_t vendor,
                                             uint16_t product, std::string_view backend, std::string_view reason) {
  const std::string clean = SanitizeDeviceName(name);
  std::string line = "Controller: unrecognised device";
  line += clean.empty() ? std::string(" (unnamed)") : ": " + clean;
  line += " (guid ";
  line += guid.empty() ? std::string_view("unknown") : guid;
  if (vendor != 0 || product != 0) {
    char ids[24];
    std::snprintf(ids, sizeof(ids), ", vid:pid %04x:%04x", unsigned(vendor), unsigned(product));
    line += ids;
  }
  line += ", backend ";
  line += backend;
  line += ", reason: ";
  line += reason;
  line += "); add its SDL mapping to gamecontrollerdb.txt in the user data folder and restart";
  return line;
}


ControllerDbChoice ConfigureHidMappingsFile(const fs::path& user_data_root, const fs::path& port_folder) {
  ControllerDbChoice choice;
  const auto apply_mappings = [](std::string_view value) {
    if (FindSetting(kHidMappingsFileSetting)) {
      SetSettingText(kHidMappingsFileSetting, value);
    } else {
      QueueSettingText(kHidMappingsFileSetting, value, rex::SettingLayer::kTitle);
    }
  };
  const std::string configured = SettingText(kHidMappingsFileSetting);
  if (!configured.empty()) {
    choice = {ControllerDbSource::kCustom, rex::string::to_path(configured)};
  } else {
    const auto candidates = ResolveControllerDbCandidates(user_data_root, port_folder);
    if (const auto found = FindFirstExistingControllerDb(candidates)) {
      const bool user = !user_data_root.empty() && *found == candidates.front();
      choice = {user ? ControllerDbSource::kUserData : ControllerDbSource::kPortFolder, *found};
      apply_mappings(rex::string::PathToUTF8(*found));
    } else {
      apply_mappings("");
    }
  }
  {
    std::lock_guard lock(g_db_mutex);
    g_configured_path = choice.path;
    g_loaded_path.clear();
  }
  if (choice.source == ControllerDbSource::kNone) {
    REXLOG_INFO("Controller database: none, SDL built-in mappings only");
  } else {
    REXLOG_INFO("Controller database: {}", ControllerDbSourceName(choice.source));
  }
  return choice;
}

ControllerDbLoadResult LoadControllerDatabaseIntoSdl(const RuntimeSdl& sdl, const fs::path& path) {
  ControllerDbLoadResult result;
  std::error_code ec;
  if (path.empty() || !fs::is_regular_file(path, ec) || ec) {
    return result;
  }
  result.attempted = true;
  const int added = LoadGamepadMappings(sdl, rex::string::PathToUTF8(path).c_str(), &result.error);
  if (added < 0) {
    REXLOG_WARN("Controller database: not loaded ({}); SDL built-in mappings still apply", result.error);
    return result;
  }
  result.succeeded = true;
  result.mappings_added = added;
  REXLOG_INFO("Controller database: loaded {} mapping(s)", added);
  return result;
}

ControllerDbLoadResult LoadConfiguredControllerDatabaseIntoSdlOnce() {
  const RuntimeSdl* sdl = GetRuntimeSdl();
  fs::path path;
  {
    std::lock_guard lock(g_db_mutex);
    if (!sdl || g_configured_path.empty() || g_loaded_path == g_configured_path) {
      return {};
    }
    path = g_loaded_path = g_configured_path;
  }
  return LoadControllerDatabaseIntoSdl(*sdl, path);
}

void LogUnmappedSdlJoysticks(const RuntimeSdl& sdl, UnmappedJoystickTracker& tracker) {
  for (const UnmappedJoystick& joystick : ListUnmappedJoysticks(sdl)) {
    if (tracker.FirstSight(joystick.guid)) {
      REXLOG_INFO("{}", FormatUnmappedJoystickDiagnostic(joystick.name, joystick.guid, joystick.vendor,
                                                         joystick.product, "sdl3", "no gamepad mapping"));
    }
  }
}

void LogLauncherControllerBackend(std::string_view backend) {
  REXLOG_INFO("Launcher controllers: {}", backend);
}

}  // namespace iron_man_2
