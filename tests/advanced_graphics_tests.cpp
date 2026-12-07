// Spatial upscaling (FSR 1, CAS, NIS), the temporal and HDR gates, MSAA and the render target path, internal and output
// sizes, configuration and the patches 0201 to 0204, checked without a graphics device, a window or a game. Shader
// bytecode is validated from the sources; the NIS compute shader is also compiled offline when fxc is installed.
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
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

#include "diagnostics.h"
#include "graphics_adapters.h"
#include "hdr_capability.h"
#include "internal_render_scale.h"
#include "multisampling.h"
#include "test_isolation.h"
#include "upscaling.h"
#include "window_settings.h"

namespace {

using namespace iron_man_2;
namespace fs = std::filesystem;
namespace isolation = iron_man_2::test_isolation;

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* expr, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, expr);
  }
}
#define EXPECT(...) Expect(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __LINE__)

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  std::string value = text.str();
  value.erase(std::remove(value.begin(), value.end(), '\r'), value.end());
  return value;
}

bool Has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

size_t Count(const std::string& text, const std::string& part) {
  size_t count = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) {
    ++count;
  }
  return count;
}

std::vector<std::string> Lines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream stream(text);
  for (std::string line; std::getline(stream, line);) lines.push_back(line);
  return lines;
}

std::string NewFileFromPatch(const std::string& patch, const std::string& path) {
  const std::string marker = "+++ b/" + path + "\n";
  size_t at = patch.find(marker);
  if (at == std::string::npos) return {};
  at = patch.find('\n', patch.find("@@", at)) + 1;
  const size_t end = patch.find("\ndiff --git", at);
  std::string out;
  for (const std::string& line : Lines(patch.substr(at, end == std::string::npos ? std::string::npos : end - at + 1))) {
    if (!line.empty() && line[0] == '+') out += line.substr(1) + "\n";
  }
  return out;
}

constexpr std::string_view kStockEffects[] = {"bilinear"};
constexpr std::string_view kVulkanEffects[] = {"bilinear", "cas", "fsr"};
constexpr std::string_view kD3D12Effects[] = {"bilinear", "cas", "fsr", "nis"};

UpscalerMask Available(GraphicsBackend backend, std::span<const std::string_view> effects) {
  return AvailableUpscalers(backend, effects);
}

void TestUpscalerSelection() {
  const UpscalerMask off = UpscalerBit(Upscaler::kOff);
  EXPECT(Available(GraphicsBackend::kDirect3D12, kStockEffects) == off);
  EXPECT(Available(GraphicsBackend::kVulkan, kStockEffects) == off);
  EXPECT(Available(GraphicsBackend::kDirect3D12, {}) == off);

  const UpscalerMask d3d12 = Available(GraphicsBackend::kDirect3D12, kD3D12Effects);
  EXPECT(d3d12 == (off | UpscalerBit(Upscaler::kFsr1) | UpscalerBit(Upscaler::kCas) | UpscalerBit(Upscaler::kNis)));
  const UpscalerMask vulkan = Available(GraphicsBackend::kVulkan, kVulkanEffects);
  EXPECT(vulkan == (off | UpscalerBit(Upscaler::kFsr1) | UpscalerBit(Upscaler::kCas)));
  // NIS is a Direct3D 12 compute path: a Vulkan runtime that listed it still could not run it.
  EXPECT(Available(GraphicsBackend::kVulkan, kD3D12Effects) == vulkan);

  // The default is the current behavior: no upscaler and the presenter's bilinear pass.
  for (const UpscalerMask mask : {off, d3d12, vulkan}) {
    for (const char* saved : {"off", ""}) {
      const UpscalerChoice choice = ResolveUpscaler(saved, mask);
      EXPECT(choice.requested == Upscaler::kOff && choice.effective == Upscaler::kOff);
      EXPECT(choice.fallback == UpscalerFallback::kNone);
    }
  }
  EXPECT(std::string(UpscalerInfoFor(Upscaler::kOff).present_effect) == "bilinear");

  for (const UpscalerInfo& info : kUpscalers) {
    const UpscalerChoice choice = ResolveUpscaler(info.key, d3d12);
    EXPECT(choice.requested == info.upscaler && choice.effective == info.upscaler);
    EXPECT(choice.fallback == UpscalerFallback::kNone);
  }

  // A method the backend or runtime lacks falls back to Off and says why; the request is kept.
  const UpscalerChoice nis_on_vulkan = ResolveUpscaler("nis", vulkan);
  EXPECT(nis_on_vulkan.requested == Upscaler::kNis && nis_on_vulkan.effective == Upscaler::kOff);
  EXPECT(nis_on_vulkan.fallback == UpscalerFallback::kUnavailable);
  const UpscalerChoice fsr_on_stock = ResolveUpscaler("fsr", off);
  EXPECT(fsr_on_stock.requested == Upscaler::kFsr1 && fsr_on_stock.effective == Upscaler::kOff);
  EXPECT(fsr_on_stock.fallback == UpscalerFallback::kUnavailable);

  // The same saved value is used again once the method is available, and resolving never changes it.
  const std::string saved = "nis";
  EXPECT(ResolveUpscaler(saved, vulkan).effective == Upscaler::kOff);
  EXPECT(ResolveUpscaler(saved, d3d12).effective == Upscaler::kNis);
  EXPECT(saved == "nis");

  // Temporal names and unknown names map to Off with a distinct reason and never to a spatial method.
  for (const char* temporal : {"dlss", "fsr2", "fsr3"}) {
    const UpscalerChoice choice = ResolveUpscaler(temporal, d3d12);
    EXPECT(choice.effective == Upscaler::kOff && choice.fallback == UpscalerFallback::kTemporalNotSupported);
  }
  for (const char* unknown : {"FSR", "xess", "fsr 1", "nis ", "bilinear", "1"}) {
    const UpscalerChoice choice = ResolveUpscaler(unknown, d3d12);
    EXPECT(choice.effective == Upscaler::kOff && choice.fallback == UpscalerFallback::kUnrecognizedValue);
  }

  // Requested and effective stay distinguishable in the text the log and the Bug Report carry.
  EXPECT(UpscalingText(ResolveUpscaler("nis", vulkan)).find("requested NVIDIA NIS") != std::string::npos);
  EXPECT(UpscalingText(ResolveUpscaler("fsr", d3d12)) == "AMD FSR 1");
  EXPECT(UpscalingText(ResolveUpscaler("dlss", d3d12)).find("saved value") != std::string::npos);
}

void TestSharpness() {
  EXPECT(ParseSharpness("0") == 0 && ParseSharpness("100") == 100 && ParseSharpness("37") == 37);
  for (const char* bad : {"", "-1", "101", "abc", "5x", " 5", "1e2", "999999999999"}) {
    EXPECT(ParseSharpness(bad) == kSharpnessUnset);
  }
  EXPECT(DefaultSharpnessPercent(Upscaler::kFsr1) == 90);
  EXPECT(DefaultSharpnessPercent(Upscaler::kCas) == 0);
  EXPECT(DefaultSharpnessPercent(Upscaler::kNis) == 50);
  EXPECT(SharpnessPercentFor(Upscaler::kNis, kSharpnessUnset) == 50);
  EXPECT(SharpnessPercentFor(Upscaler::kNis, 80) == 80);
  EXPECT(SharpnessPercentFor(Upscaler::kNis, 101) == 50);

  // The unset slider reproduces the presenter's own defaults: FSR reduction 0.2, CAS 0, NIS 0.5.
  EXPECT(std::fabs(PresentSharpnessFor(Upscaler::kFsr1, kSharpnessUnset).fsr_reduction_stops - 0.2) < 1e-9);
  EXPECT(std::fabs(PresentSharpnessFor(Upscaler::kCas, kSharpnessUnset).cas_additional) < 1e-9);
  EXPECT(std::fabs(PresentSharpnessFor(Upscaler::kNis, kSharpnessUnset).nis - 0.5) < 1e-9);
  // A sharper slider means less FSR reduction, and every value stays inside the cvar ranges.
  for (int percent = 0; percent <= 100; ++percent) {
    const PresentSharpness values = PresentSharpnessFor(Upscaler::kFsr1, percent);
    EXPECT(values.fsr_reduction_stops >= 0.0 && values.fsr_reduction_stops <= 2.0);
    EXPECT(values.cas_additional >= 0.0 && values.cas_additional <= 1.0);
    EXPECT(values.nis >= 0.0 && values.nis <= 1.0);
    if (percent) EXPECT(values.fsr_reduction_stops < PresentSharpnessFor(Upscaler::kFsr1, percent - 1).fsr_reduction_stops);
  }
  EXPECT(PresentSharpnessFor(Upscaler::kFsr1, 0).fsr_reduction_stops == 2.0);
  EXPECT(PresentSharpnessFor(Upscaler::kFsr1, 100).fsr_reduction_stops == 0.0);
}

void TestSizesAndDoubleScaling() {
  const GraphicsSizes native = ComputeGraphicsSizes(1, 100, Upscaler::kOff, {1920, 1080});
  EXPECT(native.valid && native.guest == PixelSize{1280, 720} && native.render == PixelSize{1280, 720});
  EXPECT(native.host_internal == native.render && native.upscaler_output == PixelSize{1920, 1080});

  // The Internal render resolution alone draws smaller inside the render resolution.
  const GraphicsSizes reduced = ComputeGraphicsSizes(2, 75, Upscaler::kOff, {2560, 1440});
  EXPECT(reduced.render == PixelSize{2560, 1440} && reduced.host_internal == PixelSize{1920, 1080});
  EXPECT(!reduced.upscaled_twice);

  // With an upscaler the internal reduction is not used, so the picture is scaled once.
  for (int scale = 1; scale <= kMaxResolutionScale; ++scale) {
    for (const int percent : {100, 75, 50, 80, 0, -5, 1000}) {
      for (const UpscalerInfo& info : kUpscalers) {
        const GraphicsSizes sizes = ComputeGraphicsSizes(scale, percent, info.upscaler, {3840, 2160});
        EXPECT(sizes.render == PixelSize{uint32_t(1280 * scale), uint32_t(720 * scale)});
        if (info.upscaler != Upscaler::kOff) {
          EXPECT(sizes.host_internal == sizes.render);
          EXPECT(!sizes.upscaled_twice);
        } else {
          EXPECT(sizes.host_internal.width <= sizes.render.width && sizes.host_internal.height <= sizes.render.height);
          EXPECT(sizes.host_internal.width > 0 && sizes.host_internal.height > 0);
        }
        EXPECT(sizes.render.width <= kMaxPresenterDimension && sizes.render.height <= kMaxPresenterDimension);
      }
    }
  }
  EXPECT(EffectiveInternalRenderScale(Upscaler::kFsr1, 50) == 100);
  EXPECT(EffectiveInternalRenderScale(Upscaler::kOff, 50) == 50);
  EXPECT(EffectiveInternalRenderScale(Upscaler::kOff, 80) == 100);

  // The output rectangle: zero, absurd and ordinary windows.
  EXPECT(!ComputeGraphicsSizes(1, 100, Upscaler::kFsr1, {}).valid);
  EXPECT(!ComputeGraphicsSizes(1, 100, Upscaler::kFsr1, {0, 1080}).valid);
  EXPECT(!ComputeGraphicsSizes(1, 100, Upscaler::kFsr1, {kMaxPresenterDimension + 1, 1080}).valid);
  EXPECT(ComputeGraphicsSizes(1, 100, Upscaler::kFsr1, {kMaxPresenterDimension, kMaxPresenterDimension}).valid);

  // The guest picture keeps 16:9 in any window; the bars are not scaled.
  EXPECT(FitGuestOutputSize({1920, 1080}) == PixelSize({1920, 1080}));
  EXPECT(FitGuestOutputSize({2560, 1080}) == PixelSize({1920, 1080}));
  EXPECT(FitGuestOutputSize({1080, 1920}) == PixelSize({1080, 607}));
  EXPECT(FitGuestOutputSize({1000, 1000}) == PixelSize({1000, 562}));
  EXPECT(FitGuestOutputSize({0, 1080}) == PixelSize({}));
  EXPECT(FitGuestOutputSize({1080, 0}) == PixelSize({}));
  for (const PixelSize window : {PixelSize{853, 480}, PixelSize{1366, 768}, PixelSize{3440, 1440}, PixelSize{5120, 1440},
                                 PixelSize{16384, 16384}, PixelSize{7, 3}, PixelSize{1, 1}}) {
    const PixelSize fit = FitGuestOutputSize(window);
    EXPECT(fit.width <= window.width && fit.height <= window.height);
    EXPECT(fit.width == window.width || fit.height == window.height);
    // 16:9 within the rounding of one pixel on the shorter side.
    EXPECT(std::abs(int64_t(fit.width) * 9 - int64_t(fit.height) * 16) <= 16);
  }
}

bool ChainSane(const PassChain& chain, PixelSize input, PixelSize output) {
  if (!chain.valid || chain.count == 0 || chain.count > kMaxChainPasses) return false;
  PixelSize previous = input;
  for (size_t i = 0; i < chain.count; ++i) {
    const PixelSize size = chain.passes[i].size;
    if (!size.width || !size.height || size.width > kMaxPresenterDimension || size.height > kMaxPresenterDimension) {
      return false;
    }
    if (size.width < previous.width || size.height < previous.height) {
      return false;
    }
    previous = size;
  }
  return chain.passes[chain.count - 1].size == output;
}

void TestPassChains() {
  const PixelSize input{1280, 720};
  EXPECT(!PlanPassChain(Upscaler::kFsr1, {}, {1920, 1080}).valid);
  EXPECT(!PlanPassChain(Upscaler::kFsr1, input, {}).valid);
  EXPECT(!PlanPassChain(Upscaler::kNis, input, {0, 1080}).valid);

  // 1x to 2x: one EASU then RCAS at the output size, no extra stretch.
  PassChain chain = PlanPassChain(Upscaler::kFsr1, input, {1920, 1080});
  EXPECT(chain.count == 2 && chain.passes[0].kind == PassKind::kFsrEasu && chain.passes[1].kind == PassKind::kFsrRcas);
  EXPECT(chain.passes[0].size == PixelSize({1920, 1080}) && ChainSane(chain, input, {1920, 1080}));
  // 4x along both axes: two doubling EASU passes.
  chain = PlanPassChain(Upscaler::kFsr1, input, {5120, 2880});
  EXPECT(chain.count == 3 && chain.passes[0].size == PixelSize({2560, 1440}) &&
         chain.passes[1].size == PixelSize({5120, 2880}) && chain.passes[2].kind == PassKind::kFsrRcas);
  // The chain is bounded for any output, with a stretch pass only when the doubling stops short.
  for (const PixelSize output : {PixelSize{1, 1}, PixelSize{1281, 721}, PixelSize{4096, 4096}, PixelSize{16384, 16384},
                                 PixelSize{40000, 40000}, PixelSize{1280, 40000}}) {
    for (const Upscaler upscaler : {Upscaler::kFsr1, Upscaler::kCas, Upscaler::kNis, Upscaler::kOff}) {
      chain = PlanPassChain(upscaler, input, output);
      const PixelSize clamped{std::min(output.width, kMaxPresenterDimension), std::min(output.height, kMaxPresenterDimension)};
      EXPECT(chain.valid && chain.count >= 1 && chain.count <= kMaxChainPasses);
      EXPECT(chain.passes[chain.count - 1].size == output || chain.passes[chain.count - 1].size == clamped);
      for (size_t i = 0; i < chain.count; ++i) {
        EXPECT(chain.passes[i].size.width <= kMaxPresenterDimension || chain.passes[i].size == output);
      }
    }
  }
  EXPECT(PlanPassChain(Upscaler::kFsr1, input, {40000, 40000}).count == kMaxChainPasses);

  // Off is the current behavior: the one bilinear pass to the output.
  chain = PlanPassChain(Upscaler::kOff, input, {1920, 1080});
  EXPECT(chain.count == 1 && chain.passes[0].kind == PassKind::kBilinear && chain.passes[0].size == PixelSize({1920, 1080}));
  // CAS sharpens at the input size when there is nothing to scale, and resamples to the output otherwise.
  chain = PlanPassChain(Upscaler::kCas, input, input);
  EXPECT(chain.count == 1 && chain.passes[0].kind == PassKind::kCasSharpen);
  chain = PlanPassChain(Upscaler::kCas, input, {1920, 1080});
  EXPECT(chain.passes[0].kind == PassKind::kCasResample && chain.passes[chain.count - 1].size == PixelSize({1920, 1080}));
  // FSR with nothing to upscale falls to the CAS pass the presenter uses.
  chain = PlanPassChain(Upscaler::kFsr1, input, input);
  EXPECT(chain.count == 1 && chain.passes[0].kind == PassKind::kCasSharpen);

  // NIS: NVScaler doubles up to four times, NVSharpen keeps the size, and a bilinear pass fits the output.
  chain = PlanPassChain(Upscaler::kNis, input, {1920, 1080});
  EXPECT(chain.count == 2 && chain.passes[0].kind == PassKind::kNisScale && chain.passes[1].kind == PassKind::kBilinear);
  chain = PlanPassChain(Upscaler::kNis, input, input);
  EXPECT(chain.count == 2 && chain.passes[0].kind == PassKind::kNisSharpen && chain.passes[1].kind == PassKind::kBilinear);
  chain = PlanPassChain(Upscaler::kNis, input, {40000, 40000});
  EXPECT(chain.count == kMaxFsrPasses + 1 && chain.passes[kMaxFsrPasses - 1].kind == PassKind::kNisScale);

  for (const PixelSize output : {PixelSize{1920, 1080}, PixelSize{2560, 1440}, PixelSize{3840, 2160}, PixelSize{1280, 720}}) {
    EXPECT(ChainSane(PlanPassChain(Upscaler::kFsr1, input, output), input, output));
    EXPECT(ChainSane(PlanPassChain(Upscaler::kNis, input, output), input, output));
  }
  EXPECT(std::string(PassKindText(PassKind::kNisSharpen)) == "nis sharpen");
}

void TestTemporalGate() {
  static_assert(!TemporalUpscalerAvailable(), "temporal upscaling needs validated game inputs");
  EXPECT(!TemporalUpscalerAvailable());
  std::set<std::string> names;
  for (const TemporalInput& input : kTemporalInputs) {
    EXPECT(!input.validated);
    EXPECT(std::string(input.evidence).size() > 8);
    EXPECT(names.insert(input.name).second);
  }
  for (const char* required : {"scene color without HUD", "motion vectors", "depth", "jitter", "exposure",
                               "history reset signals"}) {
    EXPECT(names.count(required) == 1);
  }
  // No temporal method is ever offered or applied.
  for (const UpscalerInfo& info : kUpscalers) {
    EXPECT(!IsTemporalUpscalerKey(info.key));
    EXPECT(std::string(info.present_effect).find("fsr2") == std::string::npos);
    EXPECT(std::string(info.present_effect).find("fsr3") == std::string::npos);
  }
  EXPECT(IsTemporalUpscalerKey("dlss") && IsTemporalUpscalerKey("fsr2") && IsTemporalUpscalerKey("fsr3"));
}

void TestHdrGate() {
  for (const bool hdr_output : {false, true}) {
    for (const bool float_targets : {false, true}) {
      for (const bool requested : {false, true}) {
        const HdrDecision decision = DecideHdr({hdr_output, float_targets}, requested);
        EXPECT(!decision.enabled);
        EXPECT(decision.blocker == HdrBlocker::kNoGameEvidence);
      }
    }
  }
  static_assert(!kGameHdrEvidence && !kRuntimeHdrPath, "HDR needs evidence from the game's render targets");
  const std::string text = HdrLogText(DecideHdr({true, true}, true));
  EXPECT(text.rfind("SDR sRGB", 0) == 0);
  EXPECT(std::string(HdrBlockerText(HdrBlocker::kNone)).empty());

  // The port never reads or changes the system's HDR or color settings.
  const fs::path source(IM2_REPO_ROOT);
  size_t checked = 0;
  for (const auto& entry : fs::recursive_directory_iterator(source / "src")) {
    if (!entry.is_regular_file()) continue;
    const std::string extension = entry.path().extension().string();
    if (extension != ".cpp" && extension != ".h") continue;
    const std::string text_of_file = ReadText(entry.path());
    ++checked;
    for (const char* call : {"DisplayConfigSetDeviceInfo", "SetAdvancedColorState", "SetColorSpace1",
                             "DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020", "VK_COLOR_SPACE_HDR10_ST2084_EXT",
                             "ChangeDisplaySettings"}) {
      EXPECT(!Has(text_of_file, call));
    }
  }
  EXPECT(checked > 50);
}

void TestMsaaAndRenderTargetPath() {
  EXPECT(HostMsaaSamples(1, true, true) == 1 && HostMsaaSamples(4, true, true) == 4 && HostMsaaSamples(4, false, false) == 4);
  EXPECT(HostMsaaSamples(2, true, true) == 2);
  EXPECT(HostMsaaSamples(2, false, true) == 4);
  EXPECT(HostMsaaSamples(2, true, false) == 4);

  const auto d3d12 = [](std::string_view configured, bool supported, bool intel) {
    return EffectiveRenderTargetPath(GraphicsBackend::kDirect3D12, configured, supported, intel);
  };
  const auto vulkan = [](std::string_view configured, bool supported) {
    return EffectiveRenderTargetPath(GraphicsBackend::kVulkan, configured, supported, false);
  };
  EXPECT(d3d12("", true, false) == "rtv" && d3d12("", false, false) == "rtv");
  EXPECT(d3d12("", true, true) == "rov");
  EXPECT(d3d12("", false, true) == "rtv");
  EXPECT(d3d12("rov", true, false) == "rov" && d3d12("rov", false, false) == "rtv");
  EXPECT(d3d12("rtv", true, true) == "rtv");
  EXPECT(d3d12("unknown", true, false) == "rtv" && d3d12("fsi", true, false) == "rtv");
  EXPECT(vulkan("", true) == "rtv" && vulkan("fsi", true) == "fsi" && vulkan("fsi", false) == "rtv");
  EXPECT(vulkan("rov", true) == "rtv" && vulkan("rtv", true) == "rtv");

  EXPECT(HostRenderTargetsUsed("rtv") && !HostRenderTargetsUsed("rov") && !HostRenderTargetsUsed("fsi"));
  EXPECT(MsaaLauncherText("rtv", true) == "2x native" && MsaaLauncherText("rtv", false) == "4x compatibility");
  EXPECT(MsaaLauncherText("rov", true) == "rov (fixed)" && MsaaLauncherText("fsi", false) == "fsi (fixed)");
  EXPECT(MsaaRuntimeText("rtv", true).find("host 2x") != std::string::npos);
  EXPECT(MsaaRuntimeText("rtv", false).find("compatibility") != std::string::npos);
  EXPECT(MsaaRuntimeText("fsi", true).find("fixed") != std::string::npos);

  // Only the card the renderer selects decides.
  const std::vector<GraphicsAdapter> adapters = {
      {0, "Card A", 0x10DE, 1, 0, "", kMaxResolutionScale, false},
      {1, "Card B", 0x8086, 2, 0, "", kMaxResolutionScale, true},
  };
  EXPECT(!PixelShaderEdramSupported(adapters, -1) && !PixelShaderEdramSupported(adapters, 0));
  EXPECT(PixelShaderEdramSupported(adapters, 1));
  EXPECT(!PixelShaderEdramSupported(adapters, 2) && !PixelShaderEdramSupported({}, -1));

  // The SDK paths this mirrors, from the source the runtime is built from.
  const fs::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string d3d12_cache = ReadText(sdk / "src/gpu/xenos/d3d12/render_target_cache.cpp");
  const std::string vulkan_cache = ReadText(sdk / "src/gpu/xenos/vulkan/render_target_cache.cpp");
  EXPECT(!d3d12_cache.empty() && !vulkan_cache.empty());
  EXPECT(Has(d3d12_cache, "GetD3D12Settings().render_target_path.Get() == \"rtv\""));
  EXPECT(Has(d3d12_cache, "GetD3D12Settings().render_target_path.Get() == \"rov\""));
  EXPECT(Has(d3d12_cache, "provider.GetAdapterVendorID() == gpu::GraphicsProvider::GPUVendorID::kIntel"));
  EXPECT(Has(d3d12_cache, "path_ == Path::kPixelShaderInterlock && !provider.IsRasterizerOrderedViewSupported()"));
  EXPECT(Has(vulkan_cache, "GetVulkanSettings().render_target_path.Get() == \"fsi\""));
  EXPECT(Has(vulkan_cache, "shared_memory_binding_count < device_properties.maxPerStageDescriptorStorageBuffers"));

  // The host reads the capability through the same conditions without creating a device in a test.
  const std::string adapters_source = ReadText(fs::path(IM2_REPO_ROOT) / "src/graphics_adapters.cpp");
  EXPECT(Has(adapters_source, "options.ROVsSupported != FALSE"));
  EXPECT(Has(adapters_source, "limits.standardSampleLocations && shared_memory_bindings < limits.maxPerStageDescriptorStorageBuffers"));
  EXPECT(Has(adapters_source, "VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME"));
}

void TestConfiguration() {
  const fs::path repo(IM2_REPO_ROOT);
  const std::string settings = ReadText(repo / "src/settings.cpp") + ReadText(repo / "src/app_settings.h");
  const std::string pages = ReadText(repo / "src/launcher_pages.cpp");
  const std::string host = ReadText(repo / "src/launcher_host.cpp");
  const std::string pt = ReadText(repo / "src/localization/pt_br_ui_text.cpp");
  EXPECT(!settings.empty() && !pages.empty() && !host.empty() && !pt.empty());

  // Defaults: no upscaler, the method's own sharpness.
  EXPECT(Has(settings, "REX_SETTING(std::string, upscaler, \"off\""));
  EXPECT(Has(settings, "REX_SETTING(rex::i32, upscaler_sharpness, -1"));
  EXPECT(std::string(kUpscalerSetting) == "iron_man_2_upscaler");
  EXPECT(std::string(kUpscalerSharpnessSetting) == "iron_man_2_upscaler_sharpness");

  // Both are saved with the other settings and need a new process; Render and Internal resolution do not.
  EXPECT(Has(settings, "kUpscalerSetting,\n      kUpscalerSharpnessSetting,\n      \"swap_post_effect\""));
  const std::vector<std::string> window_keys = WindowSettingKeys();
  EXPECT(IsWindowSetting(window_keys, kUpscalerSetting) && IsWindowSetting(window_keys, kUpscalerSharpnessSetting));
  EXPECT(!IsWindowSetting(window_keys, "resolution_scale") && !IsWindowSetting(window_keys, kInternalRenderScaleSetting));
  EXPECT(!IsWindowSetting(window_keys, "native_2x_msaa"));
  EXPECT(std::set<std::string>(window_keys.begin(), window_keys.end()).size() == window_keys.size());

  // A configuration written before this version has neither key: it reads as no upscaler and the default sharpness.
  EXPECT(ResolveUpscaler("", Available(GraphicsBackend::kDirect3D12, kD3D12Effects)).effective == Upscaler::kOff);
  EXPECT(ParseSharpness("") == kSharpnessUnset);

  // A fallback never writes the preference back, and the upscaler is set before the presenter exists.
  EXPECT(!Has(settings, "file.Set(kUpscalerSetting"));
  EXPECT(!Has(settings, "SetFlagByName(kUpscalerSetting"));
  EXPECT(!Has(settings, "SetFlagByName(kUpscalerSharpnessSetting"));
  EXPECT(Has(host, "ApplyUpscaler();"));
  EXPECT(Has(settings, "SetFlagIfDifferent(\"present_effect\", UpscalerInfoFor(choice.effective).present_effect);"));
  EXPECT(Has(settings, "EffectiveInternalRenderScale(ActiveUpscaler().effective, saved)"));
  EXPECT(Has(settings, "if (key == \"native_2x_msaa\" && !host_render_targets)"));

  // The launcher offers only the methods the runtime accepts and keeps one control per setting.
  EXPECT(Has(pages, "if (available & UpscalerBit(info.upscaler)) {"));
  EXPECT(Count(pages, "kUpscalerSetting, \"off\", options") == 1);
  EXPECT(Count(pages, "ImGui::SliderInt(\"##slider\", &sharpness, 0, 100") == 1);
  EXPECT(Count(pages, "\"Multisampling\"") == 2);
  EXPECT(Count(pages, "ui.Combo(\"Internal render resolution\"") == 1);
  EXPECT(Has(pages, "ui.Info(\"Internal render resolution\", \"Not used while Upscaling is on\");"));
  EXPECT(Has(pages, "ui.Info(\"HDR\", \"Off: the game draws in SDR and no HDR output is available\");"));
  EXPECT(Has(pages, "\"Scales the finished picture to your window using the current frame only."));
  EXPECT(Has(pages, "separate from Render resolution"));

  // Every new launcher text has a Portuguese entry.
  for (const char* text : {"Upscaling", "AMD FSR 1", "AMD CAS", "NVIDIA NIS", "Not available in this runtime",
                           "Upscaling in use", "Sharpness", "Not used while Upscaling is on", "HDR",
                           "Off: the saved method is not available on this graphics API",
                           "Off: DLSS and FSR 3 are not supported", "Off: the saved method is not recognized",
                           "Fixed: the pixel shader render target path sets the samples",
                           "Off: the game draws in SDR and no HDR output is available"}) {
    const std::string entry = std::string("\n") + text + "\t";
    EXPECT(Has(pt, entry));
    EXPECT(Count(pt, entry) == 1);
  }
  const std::string help_start = "Scales the finished picture to your window using the current frame only.";
  EXPECT(Count(pt, "\n" + help_start) == 1);

  // The startup log and the Bug Report carry the whole decision, once, and no path.
  StartupDiagnostics diagnostics;
  diagnostics.launcher_graphics.upscaling =
      UpscalingText(ResolveUpscaler("nis", Available(GraphicsBackend::kVulkan, kVulkanEffects)));
  diagnostics.launcher_graphics.sharpness = "default";
  diagnostics.graphics.render_width = 2560;
  diagnostics.graphics.render_height = 1440;
  diagnostics.graphics.guest_width = 1280;
  diagnostics.graphics.guest_height = 720;
  diagnostics.graphics.internal_width = 2560;
  diagnostics.graphics.internal_height = 1440;
  diagnostics.graphics.upscaler_output_width = 1920;
  diagnostics.graphics.upscaler_output_height = 1080;
  diagnostics.graphics.upscaler_requested = "nis";
  diagnostics.graphics.upscaler_effective = "off";
  diagnostics.graphics.upscaler_fallback = UpscalerFallbackText(UpscalerFallback::kUnavailable);
  diagnostics.graphics.sharpness = "50%";
  diagnostics.graphics.msaa = "2x native";
  diagnostics.graphics.render_target_path = "rtv";
  diagnostics.graphics.hdr = "sdr";
  diagnostics.graphics.color_space = "srgb";
  std::string joined;
  for (const std::string& line : FormatStartupDiagnostics(diagnostics)) joined += line + "\n";
  for (const char* field : {"Upscaling=Off (requested NVIDIA NIS", "Sharpness=default", "render=2560x1440", "guest=1280x720",
                            "internal=2560x1440", "upscaler=off (requested nis) -> 1920x1080",
                            "upscaler fallback=not available on this backend or runtime", "sharpness=50%",
                            "hdr=sdr", "color space=srgb", "target=rtv", "msaa=2x native"}) {
    EXPECT(Has(joined, field));
  }
  EXPECT(Count(joined, "upscaler=") == 1);
  EXPECT(Has(settings, "REXLOG_INFO(\"Graphics pipeline: backend={} | guest {} | render {} | host internal {} | upscaler {} | output {} | \""));
  EXPECT(Count(settings, "\"Graphics pipeline: backend=") == 1);

  // The crash report's renderer field holds 160 bytes; the longest realistic text fits.
  const std::string renderer = "render=" + SizeText({8960, 5040}) + " | internal=" + SizeText({8960, 5040}) +
                               " | msaa=4x compatibility | upscaler=fsr | target=rtv | hdr=sdr";
  EXPECT(renderer.size() < 160);
}

void TestPatchContents() {
  const fs::path patches(IM2_PATCH_DIR);
  const std::string shared = ReadText(patches / "0201-presenter-spatial-upscalers.patch");
  const std::string d3d12 = ReadText(patches / "0202-d3d12-presenter-spatial-upscalers.windows.patch");
  const std::string vulkan = ReadText(patches / "0203-vulkan-presenter-spatial-upscalers.patch");
  const std::string nis = ReadText(patches / "0204-d3d12-presenter-nvidia-image-scaling.windows.patch");
  EXPECT(!shared.empty() && !d3d12.empty() && !vulkan.empty() && !nis.empty());

  // present_effect accepts the spatial methods only; temporal values stay out of every platform's list.
  EXPECT(Has(shared, "+              Allowed(\"bilinear\", \"cas\", \"fsr\", \"nis\"), kRequiresRestart);"));
  EXPECT(Has(vulkan, "nis is Direct3D 12 only and uses fsr"));
  EXPECT(!Has(vulkan, "NVScaler") && !Has(vulkan, "NVSharpen") && !Has(vulkan, "\"nis\""));
  EXPECT(!Has(shared, "dlss") && !Has(d3d12, "dlss") && !Has(vulkan, "dlss") && !Has(nis, "dlss"));
  EXPECT(Has(shared, "+  static constexpr size_t kMaxGuestOutputPaintEffects =\n+      GuestOutputPaintConfig::kFsrMaxUpscalingPassesMax + 2;"));
  EXPECT(kMaxChainPasses == 6 && kMaxFsrPasses == 4);

  // The pass chain is logged by the shared presenter code, from both renderers and only when its shape changes.
  EXPECT(Has(shared, "+void Presenter::LogGuestOutputPaintFlow("));
  EXPECT(Has(d3d12, "LogGuestOutputPaintFlow(guest_output_flow, paint_context_.swap_chain_width,"));
  EXPECT(Has(vulkan, "LogGuestOutputPaintFlow(guest_output_flow, paint_context_.swapchain_extent.width,"));
  EXPECT(Has(shared, "Presenter: input"));

  // NIS: Direct3D 12 only, a failed root signature or pipeline falls back to FSR, and every dispatch restores the
  // state of its source and covers the whole output.
  EXPECT(Has(nis, "guest_output_paint_config.SetEffect(GuestOutputPaintConfig::Effect::kFsr);"));
  EXPECT(Has(nis, "std::swap(barrier_source.Transition.StateBefore, barrier_source.Transition.StateAfter);"));
  EXPECT(Has(nis, "(nis_output_size.first + kNisBlockWidth - 1) / kNisBlockWidth"));
  EXPECT(Has(nis, "(nis_output_size.second + nis_block_height - 1) / nis_block_height"));
  EXPECT(Has(nis, "kViewCount = kViewIndexGuestOutputIntermediate0UAV + kMaxGuestOutputPaintEffects - 1,"));
  EXPECT(Count(nis, "DiscardResource") == 0 || Has(nis, "+          if (!use_nis) {"));
  EXPECT(Has(nis, "+constexpr u32 kNisBlockWidth = 32;"));
  EXPECT(Has(nis, "+constexpr u32 kNisScaleBlockHeight = 24;"));
  EXPECT(Has(nis, "+constexpr u32 kNisSharpenBlockHeight = 32;"));

  // The presenter's shaders are not guest shaders: nothing here touches the shader or pipeline cache files.
  for (const std::string* patch : {&shared, &d3d12, &vulkan, &nis}) {
    EXPECT(!Has(*patch, "shader_storage") && !Has(*patch, "pipeline_cache") && !Has(*patch, "ShaderStorage"));
  }

  // NIS ships with its license, and the files are the SDK's.
  EXPECT(Has(nis, "+++ b/src/gpu/xenos/host/shaders/nis/LICENSE.txt"));
  EXPECT(Has(nis, "Permission is hereby granted, free of charge"));

  // The series: shared first, then one half per renderer, Windows NIS last.
  std::vector<std::string> names;
  for (const std::string& line : Lines(ReadText(patches / "patches.txt"))) {
    if (!line.empty() && line[0] != '#') names.push_back(line.substr(0, line.find(' ')));
  }
  const auto position = [&](const char* name) { return std::find(names.begin(), names.end(), name) - names.begin(); };
  const auto last = names.size();
  EXPECT(size_t(position("0201-presenter-spatial-upscalers.patch")) < last);
  EXPECT(position("0201-presenter-spatial-upscalers.patch") < position("0202-d3d12-presenter-spatial-upscalers.windows.patch"));
  EXPECT(position("0201-presenter-spatial-upscalers.patch") < position("0203-vulkan-presenter-spatial-upscalers.patch"));
  EXPECT(position("0202-d3d12-presenter-spatial-upscalers.windows.patch") < position("0204-d3d12-presenter-nvidia-image-scaling.windows.patch"));
  EXPECT(names.back() == "0204-d3d12-presenter-nvidia-image-scaling.windows.patch");
}

// The first integers of the array a shader header defines.
std::vector<uint32_t> HeaderPrefix(const std::string& text, size_t count) {
  std::vector<uint32_t> values;
  size_t at = text.find("[] = {");
  if (at == std::string::npos) return values;
  at += 6;
  while (values.size() < count && at < text.size()) {
    while (at < text.size() && !std::isxdigit(static_cast<unsigned char>(text[at]))) ++at;
    if (at >= text.size()) break;
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str() + at, &end, text.compare(at, 2, "0x") == 0 ? 16 : 10);
    if (end == text.c_str() + at) break;
    values.push_back(uint32_t(value));
    at = size_t(end - text.c_str());
  }
  return values;
}

constexpr std::array<uint32_t, 4> kDxbcBytes = {68, 88, 66, 67};

bool IsDxbc(const std::string& header) {
  const std::vector<uint32_t> prefix = HeaderPrefix(header, 4);
  return prefix.size() == 4 && std::equal(prefix.begin(), prefix.end(), kDxbcBytes.begin());
}

bool IsSpirv(const std::string& header) {
  const std::vector<uint32_t> prefix = HeaderPrefix(header, 1);
  return prefix.size() == 1 && prefix[0] == 0x07230203u;
}

void TestShaderBytecode() {
  const fs::path patches(IM2_PATCH_DIR);
  const std::string nis = ReadText(patches / "0204-d3d12-presenter-nvidia-image-scaling.windows.patch");
  for (const char* name : {"guest_output_nis_scale_cs", "guest_output_nis_sharpen_cs"}) {
    const std::string header =
        NewFileFromPatch(nis, std::string("src/gpu/xenos/host/shaders/bytecode/d3d12_5_1/") + name + ".h");
    EXPECT(Has(header, std::string("const BYTE ") + (std::string(name) == "guest_output_nis_scale_cs" ? "kGuestOutputNisScaleCS" : "kGuestOutputNisSharpenCS") + "[] = {"));
    EXPECT(IsDxbc(header));
    EXPECT(header.size() > 2000);
  }

  // FSR 1 and CAS come with the SDK for both renderers; they are what the patched runtime is built from.
  const fs::path shaders = fs::path(IM2_SDK_SOURCE_DIR) / "src/gpu/xenos/host/shaders";
  for (const char* name : {"guest_output_ffx_fsr_easu_ps", "guest_output_ffx_fsr_rcas_ps", "guest_output_ffx_fsr_rcas_dither_ps",
                           "guest_output_ffx_cas_sharpen_ps", "guest_output_ffx_cas_sharpen_dither_ps",
                           "guest_output_ffx_cas_resample_ps", "guest_output_ffx_cas_resample_dither_ps"}) {
    const std::string dxbc = ReadText(shaders / "bytecode/d3d12_5_1" / (std::string(name) + ".h"));
    const std::string spirv = ReadText(shaders / "vulkan_spirv" / (std::string(name) + ".h"));
    EXPECT(IsDxbc(dxbc));
    EXPECT(IsSpirv(spirv));
  }
  // The NIS headers the runtime is built from are the patch's own, and no SPIR-V NIS exists.
  const std::string built = ReadText(shaders / "bytecode/d3d12_5_1/guest_output_nis_scale_cs.h");
  EXPECT(IsDxbc(built));
  EXPECT(!fs::exists(shaders / "vulkan_spirv/guest_output_nis_scale_cs.h"));
}

#if defined(_WIN32)
std::optional<fs::path> FindFxc() {
  std::vector<fs::path> roots;
  for (const char* name : {"WindowsSdkVerBinPath", "WindowsSdkBinPath"}) {
    const std::string value = isolation::GetEnvironment(name);
    if (!value.empty()) roots.emplace_back(value);
  }
  char registered[MAX_PATH] = {};
  DWORD size = sizeof(registered);
  if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots", "KitsRoot10",
                   RRF_RT_REG_SZ, nullptr, registered, &size) == ERROR_SUCCESS) {
    roots.push_back(fs::path(registered) / "bin");
  }
  roots.emplace_back("C:\\Program Files (x86)\\Windows Kits\\10\\bin");
  for (const fs::path& root : roots) {
    std::error_code ec;
    if (fs::is_regular_file(root / "x64" / "fxc.exe", ec)) return root / "x64" / "fxc.exe";
    std::vector<fs::path> versions;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->is_directory(ec) && fs::is_regular_file(it->path() / "x64" / "fxc.exe", ec)) versions.push_back(it->path());
    }
    std::sort(versions.begin(), versions.end());
    if (!versions.empty()) return versions.back() / "x64" / "fxc.exe";
  }
  return std::nullopt;
}

// A tool this test starts and ends: a hard limit, and the child is terminated only through its own handle.
bool RunBounded(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& directory, DWORD timeout_ms,
                DWORD& exit_code) {
  std::wstring command = L"\"" + exe.wstring() + L"\"";
  for (const std::wstring& arg : args) command += L" " + arg;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                      directory.c_str(), &startup, &process)) {
    return false;
  }
  const DWORD waited = WaitForSingleObject(process.hProcess, timeout_ms);
  if (waited == WAIT_TIMEOUT) {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, 5000);
  }
  exit_code = 1;
  GetExitCodeProcess(process.hProcess, &exit_code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return waited == WAIT_OBJECT_0;
}
#endif

void TestOfflineShaderCompile() {
#if defined(_WIN32)
  const std::optional<fs::path> fxc = FindFxc();
  if (!fxc) {
    std::printf("  NIS offline compile: BLOCKED_BY_ENVIRONMENT (fxc.exe is not installed)\n");
    return;
  }
  const std::string patch = ReadText(fs::path(IM2_PATCH_DIR) / "0204-d3d12-presenter-nvidia-image-scaling.windows.patch");
  isolation::IsolatedTempDir temp("im2_advanced_graphics");
  EXPECT(temp.ok());
  if (!temp.ok()) return;
  for (const char* file : {"guest_output_nis.cs.hlsl", "nis/NIS_Config.h", "nis/NIS_Scaler.h", "nis/nis_coefficients.hlsli"}) {
    const std::string text = NewFileFromPatch(patch, std::string("src/gpu/xenos/host/shaders/") + file);
    EXPECT(!text.empty());
    EXPECT(isolation::WriteText(temp, temp.Child(file), text));
  }
  for (const int scaler : {1, 0}) {
    const fs::path output = temp.Child(scaler ? "scale.bin" : "sharpen.bin");
    DWORD exit_code = 1;
    const bool finished = RunBounded(*fxc,
                                     {L"/nologo", L"/T", L"cs_5_1", L"/O1", L"/E", L"main", L"/D",
                                      scaler ? L"NIS_SCALER=1" : L"NIS_SCALER=0", L"/Fo", L"\"" + output.wstring() + L"\"",
                                      L"guest_output_nis.cs.hlsl"},
                                     temp.path(), 90000, exit_code);
    EXPECT(finished && exit_code == 0);
    std::ifstream in(output, std::ios::binary);
    char magic[4] = {};
    in.read(magic, 4);
    EXPECT(in && std::memcmp(magic, "DXBC", 4) == 0);
  }
  std::printf("  NIS offline compile: compiled both variants with %s\n", isolation::Utf8(fxc->filename()).c_str());
#else
  std::printf("  NIS offline compile: BLOCKED_BY_ENVIRONMENT (fxc.exe is Windows only; the Vulkan presenter has no NIS)\n");
#endif
}

void TestPreparedLinuxTree() {
  const std::string root = isolation::GetEnvironment("IM2_LINUX_PREPARED_DIR");
  if (root.empty()) {
    std::printf("  Prepared Linux tree: NOT RUN (IM2_LINUX_PREPARED_DIR is not set)\n");
    ++g_failures;
    return;
  }
  const fs::path tree(root);
  const std::string presenter = ReadText(tree / "src/gpu/xenos/host/presenter.cpp");
  const std::string vulkan = ReadText(tree / "src/gpu/xenos/host/vulkan/vulkan_presenter.cpp");
  const std::string flags = ReadText(tree / "src/gpu/xenos/xenos_settings.h");
  EXPECT(!presenter.empty() && !vulkan.empty() && !flags.empty());
  EXPECT(Has(flags, "Allowed(\"bilinear\", \"cas\", \"fsr\", \"nis\")"));
  EXPECT(!Has(vulkan, "NVScaler") && !Has(vulkan, "NVSharpen") && !Has(vulkan, "guest_output_nis"));
  EXPECT(!fs::exists(tree / "src/gpu/xenos/host/shaders/nis/NIS_Scaler.h"));
  EXPECT(Has(vulkan, "guest_output_ffx_fsr_easu_ps.h"));
  EXPECT(Has(vulkan, "LogGuestOutputPaintFlow(guest_output_flow, paint_context_.swapchain_extent.width,"));
  EXPECT(Count(ReadText(tree / "src/gpu/xenos/xenos_settings.h"), "REX_SETTING(std::string, present_effect") == 1);
  EXPECT(!fs::exists(tree / "src/gpu/xenos/host/shaders/nis"));
}

void TestPreparedWindowsTree() {
  const fs::path tree(IM2_SDK_SOURCE_DIR);
  const std::string presenter = ReadText(tree / "src/gpu/xenos/host/presenter.cpp");
  const std::string d3d12 = ReadText(tree / "src/gpu/xenos/host/d3d12/d3d12_presenter.cpp");
  EXPECT(!presenter.empty() && !d3d12.empty());
  EXPECT(Has(ReadText(tree / "src/gpu/xenos/xenos_settings.h"), "Allowed(\"bilinear\", \"cas\", \"fsr\", \"nis\")"));
  EXPECT(Has(presenter, "void Presenter::LogGuestOutputPaintFlow("));
  EXPECT(Has(d3d12, "guest_output_nis_scale_cs.h"));
  EXPECT(Has(d3d12, "nis_root_signature_"));
  EXPECT(fs::exists(tree / "src/gpu/xenos/host/shaders/nis/NIS_Scaler.h"));
  EXPECT(fs::exists(tree / "src/gpu/xenos/host/shaders/nis/LICENSE.txt"));
  EXPECT(Count(ReadText(tree / "src/gpu/xenos/xenos_settings.h"), "REX_SETTING(std::string, present_effect") == 1);
}

void TestLicenses() {
  const fs::path repo(IM2_REPO_ROOT);
  const std::string windows = ReadText(repo / "packaging/licenses/THIRD-PARTY-LICENSES.txt");
  const std::string linux = ReadText(repo / "packaging/licenses/THIRD-PARTY-LICENSES-LINUX.txt");
  EXPECT(Has(windows, "NVIDIA Image Scaling SDK 1.0.3") && Has(windows, "FidelityFX"));
  EXPECT(Has(linux, "FidelityFX") && !Has(linux, "NVIDIA Image Scaling"));
  EXPECT(Has(windows, "Copyright (c) 2022 NVIDIA CORPORATION & AFFILIATES"));
  // No proprietary upscaler library or SDK ships with the port.
  for (const char* name : {"nvngx_dlss.dll", "sl.interposer.dll", "amd_fidelityfx_dx12.dll", "amd_fidelityfx_vk.dll"}) {
    std::error_code ec;
    EXPECT(!fs::exists(repo / "tools/rexglue/win-amd64/bin" / name, ec));
    EXPECT(!fs::exists(repo / "packaging" / name, ec));
  }
}

}  // namespace

int main() {
  std::printf("Upscaler selection and fallback\n");
  TestUpscalerSelection();
  std::printf("Sharpness\n");
  TestSharpness();
  std::printf("Sizes, aspect ratio and double scaling\n");
  TestSizesAndDoubleScaling();
  std::printf("Presenter pass chains\n");
  TestPassChains();
  std::printf("Temporal upscaler gate\n");
  TestTemporalGate();
  std::printf("HDR gate\n");
  TestHdrGate();
  std::printf("MSAA and render target path\n");
  TestMsaaAndRenderTargetPath();
  std::printf("Configuration, launcher and diagnostics\n");
  TestConfiguration();
  std::printf("Patches 0201 to 0204\n");
  TestPatchContents();
  std::printf("Shader bytecode\n");
  TestShaderBytecode();
  std::printf("Offline shader compile\n");
  TestOfflineShaderCompile();
  std::printf("Prepared Windows tree\n");
  TestPreparedWindowsTree();
  std::printf("Prepared Linux tree\n");
  TestPreparedLinuxTree();
  std::printf("Licenses\n");
  TestLicenses();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
