#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace iron_man_2 {

// The next free <name>_NNN.log in `folder`, which is created. Empty when it cannot be created.
std::filesystem::path NextLogFile(const std::filesystem::path& folder, std::string_view name);

// "YYYYMMDD-HHMMSS-p<pid>-<nonce>", identifying one run across its log, dump and relaunches.
std::string GenerateSessionId();

// The folder holding the logs users send: the active log's folder, or <port folder>/logs with the
// AppImage fallback to <user data>/logs.
std::filesystem::path LogsFolder(const std::filesystem::path& port_folder,
                                 const std::filesystem::path& user_data_root,
                                 const std::filesystem::path& active_log, bool appimage);

}  // namespace iron_man_2
