// Stand-in for the restarted launcher: records its arguments and the update test variables, opens no window.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

std::string Utf8(const wchar_t* text) {
  const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (length <= 1) {
    return {};
  }
  std::string result(size_t(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
  result.resize(size_t(length - 1));
  return result;
}

bool Present(const wchar_t* name) {
  return GetEnvironmentVariableW(name, nullptr, 0) > 0;
}

}  // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  int count = 0;
  wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
  if (!arguments) {
    return 2;
  }
  const bool hold = count >= 4 && std::wstring_view(arguments[1]) == L"--hold";
  const int output_index = hold ? 3 : 1;
  if (count <= output_index) {
    LocalFree(arguments);
    return 2;
  }
  {
    std::ofstream out(std::filesystem::path(arguments[output_index]), std::ios::binary | std::ios::trunc);
    if (!out) {
      LocalFree(arguments);
      return 3;
    }
    out << "argc=" << count << '\n';
    for (int i = 1; i < count; ++i) {
      out << "arg" << i << '=' << Utf8(arguments[i]) << '\n';
    }
    wchar_t directory[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, directory);
    out << "cwd=" << Utf8(directory) << '\n';
    for (const wchar_t* name : {L"IM2_UPDATE_TEST", L"IM2_UPDATE_TEST_CURRENT_VERSION",
                                L"IM2_UPDATE_TEST_RELEASE_JSON", L"IM2_UPDATE_TEST_ASSET_SHA256"}) {
      out << "env_" << Utf8(name) << '=' << (Present(name) ? "present" : "absent") << '\n';
    }
    out << "done=1\n";
  }
  if (hold) {
    Sleep(static_cast<DWORD>(std::wcstoul(arguments[2], nullptr, 10)));
  }
  LocalFree(arguments);
  return 0;
}
