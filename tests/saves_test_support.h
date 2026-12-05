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

#include <rex/kernel/init.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/content_device.h>
#include <rex/system/xam/content_manager.h>
#include <rex/system/xam/user_profile.h>
#include <rex/system/xmemory.h>
#include <rex/system/xtypes.h>

#include "test_isolation.h"

namespace saves_test {

namespace fs = std::filesystem;
namespace test_isolation = iron_man_2::test_isolation;
using rex::X_HRESULT;
using rex::X_RESULT;
using rex::X_STATUS;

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

inline rex::system::xam::XCONTENT_AGGREGATE_DATA SaveData(const std::string& name, uint32_t title_id = kTitleId,
                                                          const std::u16string& display = u"Iron Man 2") {
  rex::system::xam::XCONTENT_AGGREGATE_DATA data{};
  data.device_id = static_cast<uint32_t>(rex::system::xam::DummyDeviceId::HDD);
  data.content_type = rex::system::XContentType::kSavedGame;
  data.set_display_name(display);
  data.set_file_name(name);
  data.xuid = 0;
  data.title_id = title_id;
  return data;
}

// A headless runtime whose user data, cache and game folders are all inside one isolated folder.
struct Harness {
  fs::path root;
  fs::path game;
  fs::path user;
  fs::path cache;
  std::unique_ptr<rex::Runtime> runtime;

  bool Start() { return StartIn(g_sandbox.NewDir("im2_spa_runtime")); }

  // A second start on the same folder is what the next launch of the game sees.
  bool StartIn(const fs::path& folder) {
    runtime.reset();
    if (!test_isolation::ValidateIsolatedTestRoot(folder, test_isolation::RepoRoot())) {
      return false;
    }
    root = folder;
    game = root / "game";
    user = root / "user_data";
    cache = root / "cache";
    for (const fs::path& dir : {game, user, cache}) {
      fs::create_directories(dir);
    }
    runtime = std::make_unique<rex::Runtime>(game, user, fs::path{}, cache);
    rex::RuntimeConfig config;
    config.kernel_init = rex::kernel::InitializeKernel;
    config.tool_mode = true;
    return runtime->Setup(std::move(config)) == X_STATUS_SUCCESS && runtime->kernel_state();
  }

  rex::system::KernelState& kernel() const { return *runtime->kernel_state(); }
  rex::memory::Memory& memory() const { return *runtime->memory(); }

  template <typename T>
  rex::MappedPtr<T> Alloc(uint32_t size) const {
    const uint32_t guest = memory().SystemHeapAlloc(size);
    auto* host = memory().TranslateVirtual<T*>(guest);
    std::memset(host, 0, size);
    return rex::MappedPtr<T>(host, guest);
  }
};

}  // namespace saves_test
