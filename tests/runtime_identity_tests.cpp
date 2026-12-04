// The ReXGlue libraries this process actually loads must be the installed patched ones.

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include <rex/cvar.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "test_isolation.h"
#include "updater/sha256.h"

namespace {

namespace isolation = iron_man_2::test_isolation;

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

std::filesystem::path ModuleFile(HMODULE module) {
  wchar_t path[32768];
  const DWORD length = GetModuleFileNameW(module, path, 32768);
  return length == 0 || length >= 32768 ? std::filesystem::path() : std::filesystem::path(std::wstring(path, length));
}

void CheckLibrary(const std::wstring& name, const std::filesystem::path& here, const std::string& stamp,
                  bool in_stamp) {
  HMODULE module = GetModuleHandleW(name.c_str());
  if (!module) {
    module = LoadLibraryExW((here / name).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  }
  CHECK(module != nullptr);
  if (!module) {
    return;
  }
  const std::filesystem::path loaded = ModuleFile(module);
  std::error_code ec;
  CHECK(std::filesystem::equivalent(loaded.parent_path(), here, ec));
  std::string loaded_error;
  std::string installed_error;
  const std::string hash = trg::update::Sha256FileHex(loaded, loaded_error);
  const std::string installed =
      trg::update::Sha256FileHex(std::filesystem::path(IM2_SDK_BIN_DIR) / name, installed_error);
  std::printf("  %s sha256 %s loaded from %s\n", isolation::Utf8(name).c_str(), hash.c_str(),
              isolation::Utf8(loaded).c_str());
  CHECK(loaded_error.empty() && installed_error.empty());
  CHECK(hash.size() == 64 && hash == installed);
  if (in_stamp) {
    CHECK(stamp.find(hash) != std::string::npos);
  }
}

}  // namespace

int main() {
  (void)rex::cvar::GetFlagByName("log_level");
  const std::filesystem::path here = ModuleFile(nullptr).parent_path();
  const std::string stamp = isolation::ReadText(here / "rexruntime-patch.txt");
  CHECK(!stamp.empty());

  const std::wstring runtime = std::filesystem::path(IM2_RUNTIME_DLL).wstring();
  CHECK(GetModuleHandleW(runtime.c_str()) != nullptr);
  CheckLibrary(runtime, here, stamp, true);

  std::wstring gpu = runtime;
  gpu.replace(0, std::wstring(L"rexruntime").size(), L"rexgpu-xenos");
  CheckLibrary(gpu, here, stamp, true);

  const std::wstring tracy = L"TracyClient" + runtime.substr(std::wstring(L"rexruntime").size());
  if (std::filesystem::exists(std::filesystem::path(IM2_SDK_BIN_DIR) / tracy)) {
    CheckLibrary(tracy, here, stamp, false);
  }

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
