#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "embedded_file.h"
#include "page_icons.h"

namespace iron_man_2 {
extern const EmbeddedFile kPageIconFiles[];
}

using namespace iron_man_2;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

constexpr std::array<LauncherPage, 8> kPages = {
    LauncherPage::kPlay,         LauncherPage::kDisplay,  LauncherPage::kGraphics, LauncherPage::kGameplay,
    LauncherPage::kAchievements, LauncherPage::kControls, LauncherPage::kBugReport, LauncherPage::kAbout};

// 100%, 125%, 150%, 175%, 200% and 225% of the 24 px sidebar icon, plus the sizes in between.
constexpr std::array<int, 9> kPixelSizes = {16, 24, 30, 36, 42, 48, 54, 64, 96};

const EmbeddedFile* FindEmbedded(const char* name) {
  for (const EmbeddedFile* file = kPageIconFiles; file->name; ++file) {
    if (std::strcmp(file->name, name) == 0) return file;
  }
  return nullptr;
}

void TestMapping() {
  std::set<std::string> files;
  std::set<LauncherPage> pages;
  for (const PageIconAsset& asset : PageIconAssets()) {
    Check(pages.insert(asset.page).second, std::string("page mapped once: ") + asset.file);
    Check(files.insert(asset.file).second, std::string("file used once: ") + asset.file);
    Check(FindEmbedded(asset.file) != nullptr, std::string("icon embedded: ") + asset.file);
    Check(asset.optical_scale > 0.5f && asset.optical_scale <= 1.0f, std::string("optical scale: ") + asset.file);
  }
  for (LauncherPage page : kPages) {
    Check(FindPageIcon(page) != nullptr, "every page has an icon");
  }
  Check(PageIconAssets().size() == kPages.size(), "no icon without a page");
  size_t embedded = 0;
  for (const EmbeddedFile* file = kPageIconFiles; file->name; ++file) {
    ++embedded;
    Check(files.count(file->name) == 1, std::string("embedded icon belongs to a page: ") + file->name);
  }
  Check(embedded == kPages.size(), "icon folder holds exactly the page icons");
}

void TestRaster() {
  for (const PageIconAsset& asset : PageIconAssets()) {
    for (int pixels : kPixelSizes) {
      const std::string label = std::string(asset.file) + " at " + std::to_string(pixels);
      const std::vector<uint8_t> rgba = RenderPageIcon(asset.page, pixels);
      Check(rgba.size() == size_t(pixels) * size_t(pixels) * 4, label + ": size");
      if (rgba.empty()) continue;
      int min_x = pixels, min_y = pixels, max_x = -1, max_y = -1;
      bool white = true;
      for (int y = 0; y < pixels; ++y) {
        for (int x = 0; x < pixels; ++x) {
          const uint8_t* texel = &rgba[(size_t(y) * size_t(pixels) + size_t(x)) * 4];
          white = white && texel[0] == 255 && texel[1] == 255 && texel[2] == 255;
          if (texel[3] > 8) {
            min_x = std::min(min_x, x);
            max_x = std::max(max_x, x);
            min_y = std::min(min_y, y);
            max_y = std::max(max_y, y);
          }
        }
      }
      Check(white, label + ": white with alpha only");
      Check(max_x >= min_x && max_y >= min_y, label + ": has artwork");
      if (max_x < min_x) continue;
      const int longest = std::max(max_x - min_x, max_y - min_y) + 1;
      Check(longest >= int(float(pixels) * asset.optical_scale) - 2, label + ": fills its optical share");
      Check(longest <= pixels, label + ": inside the box");
      const int slack_x = min_x - (pixels - 1 - max_x);
      const int slack_y = min_y - (pixels - 1 - max_y);
      Check(std::abs(slack_x) <= 2 && std::abs(slack_y) <= 2, label + ": centered");
    }
  }
}

void TestRejects() {
  const char* garbage = "not an svg";
  Check(RasterizeIcon(nullptr, 0, 0.9f, 24).empty(), "null data");
  Check(RasterizeIcon(reinterpret_cast<const uint8_t*>(garbage), std::strlen(garbage), 0.9f, 24).empty(), "garbage");
  const EmbeddedFile* file = FindEmbedded("play.svg");
  Check(file != nullptr, "play.svg embedded");
  if (file) {
    Check(RasterizeIcon(file->data, file->size, 0.9f, 0).empty(), "zero pixels");
    Check(RasterizeIcon(file->data, file->size, 0.9f, 4096).empty(), "oversized request");
  }
}

uint32_t Little(const std::string& data, size_t at, size_t bytes) {
  uint32_t value = 0;
  for (size_t i = 0; i < bytes && at + i < data.size(); ++i) {
    value |= uint32_t(uint8_t(data[at + i])) << (8 * i);
  }
  return value;
}

std::string ReadRepoFile(const char* name) {
  std::ifstream in(std::filesystem::path(IM2_REPO_ROOT) / name, std::ios::binary);
  std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  data.erase(std::remove(data.begin(), data.end(), '\r'), data.end());
  return data;
}

std::string ReadRepoBinary(const char* name) {
  std::ifstream in(std::filesystem::path(IM2_REPO_ROOT) / name, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string ThemeHex(const std::string& pages, const char* name) {
  const size_t at = pages.find(std::string("ImVec4 ") + name + "(");
  if (at == std::string::npos) return {};
  const char* text = pages.c_str() + pages.find('(', at) + 1;
  std::string hex = "#";
  for (int channel = 0; channel < 3; ++channel) {
    char* end = nullptr;
    const float value = std::strtof(text, &end);
    if (end == text) return {};
    char pair[3];
    std::snprintf(pair, sizeof(pair), "%02X", int(value * 255.0f + 0.5f) & 0xFF);
    hex += pair;
    text = *end == 'f' ? end + 1 : end;
    if (*text == ',') ++text;
  }
  return hex;
}

// The controller of the maintainer's ports (SVG Repo's Game Console Ecommerce) in the PLAY button's colors.
void TestIconIdentity() {
  const std::string svg = ReadRepoFile("packaging/icons/app-icon.svg");
  const std::string pages = ReadRepoFile("src/launcher_pages.cpp");
  const std::string red = ThemeHex(pages, "red");
  const std::string gold = ThemeHex(pages, "gold");
  Check(red == "#A62E33" && gold == "#FAB854", "the PLAY button colors");
  const size_t body = svg.find("style=\"fill:" + red + ";\"");
  const size_t outline = svg.find("style=\"fill:" + gold + ";\"");
  Check(body != std::string::npos && outline != std::string::npos && body < outline,
        "a red body under a gold outline, d-pad and buttons");
  Check(svg.find("viewBox=\"0 0 32 32\"") != std::string::npos &&
            svg.find("matrix(1.02211,0,0,1,-6.99591,1)") != std::string::npos &&
            svg.find("<path d=\"M310.933,342C312.734,342") != std::string::npos &&
            svg.find("<path d=\"M310.812,342C307.001,342") != std::string::npos,
        "the controller shape is unchanged");
  for (const int size : {16, 24, 32, 48, 64, 128, 256, 512}) {
    const std::string png = ReadRepoBinary(("packaging/icons/app-icon-" + std::to_string(size) + ".png").c_str());
    const auto big = [&](size_t at) {
      return png.size() > at + 3 ? (uint32_t(uint8_t(png[at])) << 24) | (uint32_t(uint8_t(png[at + 1])) << 16) |
                                       (uint32_t(uint8_t(png[at + 2])) << 8) | uint32_t(uint8_t(png[at + 3]))
                                 : 0u;
    };
    Check(big(16) == uint32_t(size) && big(20) == uint32_t(size) && png.size() > 25 && png[25] == 6,
          "an RGBA PNG of every size");
  }
  for (const char* file : {"packaging/licenses/THIRD-PARTY-LICENSES.txt", "packaging/licenses/THIRD-PARTY-LICENSES-LINUX.txt"}) {
    Check(ReadRepoFile(file).find("Game Console Ecommerce") != std::string::npos, "the icon is attributed");
  }
  Check(ReadRepoFile("packaging/licenses/THIRD-PARTY-LICENSES.txt")
                .find("https://www.svgrepo.com/svg/425126/game-console-ecommerce") != std::string::npos,
        "with its source");
}

// The 48 pixel entry is an uncompressed bitmap, so its pixels show what the title bar and taskbar draw.
void CheckIconPixels(const std::string& ico, size_t offset) {
  constexpr size_t kSize = 48;
  const size_t pixels = offset + 40;
  Check(pixels + kSize * kSize * 4 <= ico.size() && Little(ico, offset, 4) == 40, "a 32-bit bitmap entry");
  if (pixels + kSize * kSize * 4 > ico.size()) return;
  size_t red = 0;
  size_t gold = 0;
  size_t clear = 0;
  for (size_t i = 0; i < kSize * kSize; ++i) {
    const uint32_t bgra = Little(ico, pixels + i * 4, 4);
    red += bgra == 0xFFA62E33u;
    gold += bgra == 0xFFFAB854u;
    clear += (bgra >> 24) == 0;
  }
  Check(red > kSize * kSize / 8 && gold > kSize * kSize / 10, "the body and outline keep their colors");
  Check(clear > kSize * kSize / 4 && (Little(ico, pixels, 4) >> 24) == 0, "the background stays transparent");
}

// The application icon in the Windows resource, the window icon and the AppImage.
void TestApplicationIcon() {
  const std::string png = ReadRepoBinary("packaging/icons/app-icon-256.png");
  const std::string ico = ReadRepoBinary("packaging/icons/app-icon.ico");
  Check(png.size() > 24 && png.compare(1, 3, "PNG") == 0, "the project icon is a PNG");
  Check(Little(ico, 0, 2) == 0 && Little(ico, 2, 2) == 1, "app-icon.ico is an icon file");
  const uint32_t count = Little(ico, 4, 2);
  std::set<uint32_t> sizes;
  bool art_matches = false;
  for (uint32_t i = 0; i < count; ++i) {
    const size_t entry = 6 + 16 * size_t(i);
    const uint32_t size = Little(ico, entry, 1) ? Little(ico, entry, 1) : 256;
    const uint32_t length = Little(ico, entry + 8, 4);
    const uint32_t offset = Little(ico, entry + 12, 4);
    sizes.insert(size);
    Check(offset + size_t(length) <= ico.size(), "icon image inside the file");
    if (size == 256 && offset + size_t(length) <= ico.size()) {
      art_matches = ico.compare(offset, length, png) == 0;
    }
    if (size == 48) {
      CheckIconPixels(ico, offset);
    }
  }
  Check(sizes == std::set<uint32_t>{16, 24, 32, 48, 64, 128, 256}, "title bar, taskbar, Alt+Tab and Explorer sizes");
  Check(art_matches, "the 256 pixel icon is the packaged PNG");

  Check(ReadRepoFile("packaging/windows/iron_man_2.rc") == "1 ICON \"../icons/app-icon.ico\"\n", "resource 1 is the icon");
  Check(ReadRepoFile("cmake/LauncherHost.cmake").find("target_link_libraries(iron_man_2 PRIVATE iron_man_2_app_icon)") !=
            std::string::npos,
        "the game executable links the icon resource");
  Check(ReadRepoFile("packaging/linux/io.github.saulob.iron-man-2-recompiled.desktop").find("\nIcon=iron_man_2\n") !=
            std::string::npos,
        "the desktop entry names the icon");
  Check(ReadRepoFile("tools/package-linux.sh").find("ICON=\"$ROOT/packaging/icons/app-icon-256.png\"") != std::string::npos,
        "the AppImage takes the project icon");
  const std::string platform = ReadRepoFile("src/platform.cpp");
  Check(platform.find("\"hicolor\" / \"256x256\" / \"apps\" / \"iron_man_2.png\"") != std::string::npos,
        "the Linux window icon is the packaged one");
  Check(ReadRepoFile("src/launcher_host.cpp").find("ApplyWindowIcon();") != std::string::npos, "the window gets its icon");

#if defined(_WIN32)
  const HMODULE module = GetModuleHandleW(nullptr);
  const HRSRC group = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(14));  // RT_GROUP_ICON
  Check(group != nullptr, "icon group 1 is compiled into the executable");
  if (group) {
    const void* data = LockResource(LoadResource(module, group));
    Check(data && static_cast<const uint16_t*>(data)[2] == count, "every image is compiled in");
  }
#endif
}

}  // namespace

int main() {
  TestMapping();
  TestRaster();
  TestRejects();
  TestIconIdentity();
  TestApplicationIcon();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
