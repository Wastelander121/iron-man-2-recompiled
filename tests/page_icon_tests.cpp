#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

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

}  // namespace

int main() {
  TestMapping();
  TestRaster();
  TestRejects();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
