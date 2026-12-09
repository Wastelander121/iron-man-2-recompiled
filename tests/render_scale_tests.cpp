// Render resolution choices, their labels and the limits the renderer and the card impose. Headless: no device, window
// or audio.

#include <cstdint>
#include <cstdio>
#include <string>

#include "render_resolution.h"

namespace {

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* expr, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, expr);
  }
}
#define EXPECT(cond) Expect(static_cast<bool>(cond), #cond, __LINE__)

void TestLabels() {
  const auto label = [](int scale) {
    return iron_man_2::ResolutionScaleLabel(scale, "Original", " \xE2\x80\x94 Recommended for 1440p");
  };
  EXPECT(iron_man_2::kMaxResolutionScale == 4);
  EXPECT(label(1) == "Original \xE2\x80\x94 1280x720");
  EXPECT(label(2) == "2x \xE2\x80\x94 2560x1440 \xE2\x80\x94 Recommended for 1440p");
  EXPECT(label(3) == "3x \xE2\x80\x94 3840x2160");
  EXPECT(label(4) == "4x \xE2\x80\x94 5120x2880");
}

void TestResolutionScaleLimits() {
  for (int scale = 1; scale <= 4; ++scale) {
    EXPECT(iron_man_2::SupportedResolutionScale(scale) == scale);
  }
  for (const int saved : {5, 6, 7, 8, 9}) {
    EXPECT(iron_man_2::SupportedResolutionScale(saved) == 4);
    EXPECT(iron_man_2::SupportedResolutionScale(saved, 2) == 2);
  }
  EXPECT(iron_man_2::SupportedResolutionScale(0) == 1);
  EXPECT(iron_man_2::SupportedResolutionScale(3, 8) == 3);
  EXPECT(iron_man_2::MaxD3D12ResolutionScale(false, 40) == 1);
  EXPECT(iron_man_2::MaxD3D12ResolutionScale(true, 64) == 4);
  EXPECT(iron_man_2::MaxResolutionScaleFor(iron_man_2::kScaledResolveSourceBytes) == 1);
  EXPECT(iron_man_2::MaxResolutionScaleFor(iron_man_2::kScaledResolveSourceBytes * 4) == 2);
  EXPECT(iron_man_2::MaxResolutionScaleFor(~uint64_t(0)) == 4);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"render resolution labels at 1x-4x", TestLabels},
                          {"resolution scale limits", TestResolutionScaleLimits}};
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
