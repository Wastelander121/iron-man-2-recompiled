#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace trg::update {

unsigned long CurrentProcessId();
std::vector<std::string> CurrentProcessArguments();
std::filesystem::path CurrentExecutablePath();

bool HasOriginalAppImage(std::filesystem::path& path);
// Only trg-updater (IM2_UPDATER_HELPER_BUILD) clears the update test variables for the program it restarts.
#if defined(_WIN32) && !defined(IM2_UPDATER_HELPER_BUILD)
bool LaunchApplication(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       const std::filesystem::path& working_directory, std::string& error);
#else
bool LaunchApplication(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       const std::filesystem::path& working_directory, std::string& error,
                       bool clear_update_test_environment = false);
#endif
bool LaunchUpdateHelper(const std::filesystem::path& helper, const std::filesystem::path& job_file,
                        std::string& error, bool recover = false);
// `expected_sha256` is checked again here, so a file changed after the download was verified is refused.
bool ApplyAppImageUpdate(const std::filesystem::path& downloaded, const std::filesystem::path& appimage,
                         const std::vector<std::string>& arguments, const std::string& expected_sha256,
                         std::string& error);
bool WaitForProcess(unsigned long pid, int timeout_ms, std::string& error);

}  // namespace trg::update
