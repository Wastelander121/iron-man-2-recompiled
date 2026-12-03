#include <filesystem>
#include <iostream>

#include "game_files.h"

namespace fs = std::filesystem;

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
  if (argc != 3) {
    std::cerr << "Usage: iron_man_2_prepare_xex <ISO> <new temporary XEX directory>\n";
    return 2;
  }
  std::error_code ec;
  if (!fs::is_regular_file(argv[1], ec) || fs::exists(argv[2], ec) || ec) {
    std::cerr << "An ISO file and a new destination directory are required.\n";
    return 2;
  }
  auto game = iron_man_2::IronMan2Game();
  game.required_files = {{game.xex_name, game.xex_size}};
  const auto result = iron_man_2::InstallGame(argv[1], argv[2], {}, game);
  if (!result.ok()) {
    std::cerr << iron_man_2::DescribeInstall(result.status).text << '\n' << result.detail << '\n';
    return 1;
  }
  std::cout << "Verified and extracted default.xex\n";
  return 0;
}
