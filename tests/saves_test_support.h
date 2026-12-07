#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>


#include "test_isolation.h"

namespace saves_test {

namespace fs = std::filesystem;
namespace test_isolation = iron_man_2::test_isolation;

inline int g_failures = 0;
inline int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++saves_test::g_checks;                                         \
    if (!(cond)) {                                                  \
      ++saves_test::g_failures;                                     \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

inline void Section(const char* name) {
  std::printf("%s\n", name);
}

constexpr uint32_t kTitleId = 0x53450836;
constexpr uint32_t kOtherTitleId = 0x4D5307E6;

inline test_isolation::TestSandbox g_sandbox;

inline std::string ReadText(const fs::path& file) {
  return test_isolation::ReadText(file);
}

inline bool Write(const fs::path& file, const std::string& text) {
  return g_sandbox.Write(file, text);
}

inline std::map<fs::path, std::string> Snapshot(const fs::path& root) {
  std::map<fs::path, std::string> entries;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
    entries[entry.path().lexically_relative(root)] = entry.is_directory() ? "<folder>" : ReadText(entry.path());
  }
  return entries;
}

// Every file or folder below `root` whose name ends in `suffix`.
inline std::vector<fs::path> FilesEndingWith(const fs::path& root, std::string_view suffix) {
  std::vector<fs::path> found;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
    if (test_isolation::Utf8(entry.path().filename()).ends_with(suffix)) {
      found.push_back(entry.path());
    }
  }
  return found;
}

}  // namespace saves_test
