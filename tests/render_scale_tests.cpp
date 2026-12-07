// Internal render resolution (100, 75, 50%), resolution scale limits and render target path rules of the port.
// Headless: no device, window or audio.

#include <cstdint>
#include <cstdio>
#include <string>

#include "internal_render_scale.h"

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

void TestRenderResolution() {
  for (int scale = 1; scale <= 4; ++scale) {
    EXPECT(iron_man_2::InternalRenderWidth(scale, 100) == iron_man_2::kPresentedWidth * scale);
    EXPECT(iron_man_2::InternalRenderHeight(scale, 100) == iron_man_2::kPresentedHeight * scale);
    EXPECT(iron_man_2::InternalRenderWidth(scale, 75) < iron_man_2::InternalRenderWidth(scale, 100));
    EXPECT(iron_man_2::InternalRenderWidth(scale, 50) < iron_man_2::InternalRenderWidth(scale, 75));
  }
  EXPECT(iron_man_2::InternalRenderWidth(1, 75) == 960 && iron_man_2::InternalRenderHeight(1, 75) == 540);
  EXPECT(iron_man_2::InternalRenderWidth(4, 50) == 2560 && iron_man_2::InternalRenderHeight(4, 50) == 1440);
}

void TestNormalizationAndLabels() {
  for (const int percent : {0, -1, 25, 60, 99, 101}) {
    EXPECT(iron_man_2::NormalizeInternalRenderScale(percent) == 100);
  }
  EXPECT(iron_man_2::NormalizeInternalRenderScale(75) == 75);
  EXPECT(iron_man_2::NormalizeInternalRenderScale(50) == 50);
  EXPECT(iron_man_2::DescribeInternalRenderResolution(1, 75) == "Internal render resolution: 75% 960x540 -> 1280x720");
  EXPECT(iron_man_2::DescribeInternalRenderResolution(4, 50) ==
         "Internal render resolution: 50% 2560x1440 -> 5120x2880");
  EXPECT(iron_man_2::InternalRenderLabel(0) == "100% Native");
  EXPECT(iron_man_2::RequiredRenderTargetPath(75, "") == "rtv");
  EXPECT(!iron_man_2::RequiredRenderTargetPath(100, ""));
  EXPECT(!iron_man_2::RequiredRenderTargetPath(50, "rov"));
}

void TestResolutionScaleLimits() {
  EXPECT(iron_man_2::SupportedResolutionScale(0) == 1);
  EXPECT(iron_man_2::SupportedResolutionScale(9) == iron_man_2::kMaxResolutionScale);
  EXPECT(iron_man_2::MaxD3D12ResolutionScale(false, 40) == 1);
  EXPECT(iron_man_2::MaxResolutionScaleFor(iron_man_2::kScaledResolveSourceBytes) == 1);
  EXPECT(iron_man_2::MaxResolutionScaleFor(iron_man_2::kScaledResolveSourceBytes * 4) == 2);
  EXPECT(std::string(iron_man_2::kInternalRenderScaleSetting) == "internal_render_scale");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"internal render resolution at 1x-4x and 100/75/50%", TestRenderResolution},
                          {"normalization, labels and render target path", TestNormalizationAndLabels},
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
