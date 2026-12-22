// The Graphics page and its settings, the removed graphics options, MSAA and the render target path, and the presenter
// patches 0201 to 0204 the runtime still carries, checked without a graphics device, a window or a game. Shader bytecode
// is validated from the sources; the NIS compute shader is also compiled offline when fxc is installed.
#include <algorithm>
#include <array>
#include <cctype>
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
#include "render_resolution.h"
#include "multisampling.h"
#include "setting_migration.h"
#include "test_isolation.h"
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

void TestNoSystemColorChanges() {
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
  const std::string settings = ReadText(repo / "src/settings.cpp");
  const std::string pages = ReadText(repo / "src/launcher_pages.cpp");
  const std::string pt = ReadText(repo / "src/localization/pt_br_ui_text.cpp");
  EXPECT(!settings.empty() && !pages.empty() && !pt.empty());

  // The Graphics page holds exactly six rows, in this order.
  const size_t begin = pages.find("void DrawGraphicsPage(");
  const size_t end = pages.find("void DrawGameplayPage(");
  EXPECT(begin != std::string::npos && end != std::string::npos && begin < end);
  const std::string page = pages.substr(begin, end - begin);
  size_t previous = 0;
  for (const char* row : {"GraphicsCardRow(ui", "RenderResolutionRow(ui", "ui.Choice(\"Anti-aliasing\"",
                          "ui.Row(\"Multisampling\"", "ui.Choice(\"Texture filtering\"",
                          "ui.Choice(\"Shadow resolution\""}) {
    const size_t at = page.find(row);
    EXPECT(at != std::string::npos && at > previous);
    previous = at;
  }
  EXPECT(Count(page, "ui.Choice(") == 3 && Count(page, "ui.Row(") == 1 && Count(page, "ui.Info(") == 1);
  EXPECT(Has(page, "!HostRenderTargetsUsed(render_target_path)"));
  EXPECT(Has(page, "ui.Info(\"Multisampling\", \"Fixed: the pixel shader render target path sets the samples\");"));
  for (const char* widget : {"ui.Combo(", "ui.Toggle(", "ui.Section(", "ImGui::"}) {
    EXPECT(!Has(page, widget));
  }
  EXPECT(Has(page, "{{\"none\", \"Off\"}, {\"fxaa\", \"FXAA\"}, {\"fxaa_extreme\", \"FXAA Extreme\"}}"));
  EXPECT(Has(page, "ui.settings().GetBool(\"native_2x_msaa\", true)"));
  EXPECT(Has(page, "{\"2\\xC3\\x97 MSAA\", \"4\\xC3\\x97 MSAA (Compatibility)\"}, native_2x ? 0 : 1)"));
  EXPECT(Has(page, "ui.settings().SetBool(\"native_2x_msaa\", i == 0);"));
  EXPECT(Has(page, "\"anisotropic_override\", \"3\","));
  EXPECT(Has(ReadText(fs::path(IM2_SDK_SOURCE_DIR) / "include/rex/gpu/graphics_system.h"),
             "REX_SETTING(i32, anisotropic_override, 3,"));
  previous = 0;
  for (const char* option : {"{\"-1\", \"Game\"}", "{\"0\", \"Off\"}", "{\"2\", \"2\\xC3\\x97\"}",
                             "{\"3\", \"4\\xC3\\x97\"}", "{\"4\", \"8\\xC3\\x97\"}", "{\"5\", \"16\\xC3\\x97\"}"}) {
    const size_t at = page.find(option, page.find("\"anisotropic_override\""));
    EXPECT(at != std::string::npos && at > previous);
    previous = at;
  }

  EXPECT(Has(page, "\"shadow_resolution\", \"1\", {{\"1\", \"Original\"}, {\"2\", \"2\\xC3\\x97\"}, {\"4\", \"4\\xC3\\x97\"}}"));

  // Nothing offers, stores, applies or logs a removed option; only the migration still names the old keys.
  for (const char* file : {"src/launcher_pages.cpp", "src/launcher.cpp", "src/launcher_host.cpp", "src/app_settings.h",
                           "src/settings.cpp", "src/settings.h", "src/setting_access.cpp", "src/window_settings.h",
                           "src/diagnostics.cpp", "src/diagnostics.h", "src/localization/pt_br_ui_text.cpp",
                           "config/iron_man_2.toml"}) {
    const std::string text = ReadText(repo / file);
    EXPECT(!text.empty());
    for (const char* token : {"upscaler", "Upscal", "internal_render_scale", "Internal render resolution",
                              "present_effect", "sharpness", "Sharpness", "\"HDR\""}) {
      if (Has(text, token)) std::printf("  %s still names %s\n", file, token);
      EXPECT(!Has(text, token));
    }
  }
  for (const char* header : {"src/upscaling.h", "src/hdr_capability.h", "src/internal_render_scale.h"}) {
    EXPECT(!fs::exists(repo / header));
  }

  // The kept options are saved and applied; only the graphics card needs a new window.
  EXPECT(Has(settings, "\"resolution_scale\",\n      \"swap_post_effect\",\n      \"native_2x_msaa\",\n      "
                       "\"anisotropic_override\",\n      \"shadow_resolution\","));
  EXPECT(Has(settings, "if (key == \"native_2x_msaa\" && !host_render_targets)"));
  const std::vector<std::string> window_keys = WindowSettingKeys();
  EXPECT(IsWindowSetting(window_keys, "iron_man_2_graphics_adapter"));
  for (const char* key : {"resolution_scale", "swap_post_effect", "native_2x_msaa", "anisotropic_override", "shadow_resolution"}) {
    EXPECT(!IsWindowSetting(window_keys, key));
  }
  EXPECT(std::set<std::string>(window_keys.begin(), window_keys.end()).size() == window_keys.size());

  // A saved removed option is dropped, so the renderer's default applies; every other line stays as written.
  const std::string kept =
      "# mine\niron_man_2.resolution_scale = 2\ngpu.xenos.swap_post_effect = \"fxaa\"\n"
      "gpu.xenos.native_2x_msaa = false\ngpu.anisotropic_override = 3\nunknown_key = 1\n";
  std::string old = kept;
  for (const std::string_view key : kRemovedGraphicsSettings) {
    old += std::string(key) + " = 1\n";
    EXPECT(CurrentSettingName(key) == std::optional<std::string>(std::string()));
  }
  EXPECT(MigrateSettingNames(old) == kept);
  EXPECT(MigrateSettingNames(kept) == kept);
  for (const char* key : {"iron_man_2_upscaler", "iron_man_2.upscaler_sharpness", "internal_render_scale",
                          "gpu.xenos.present_effect", "present_fsr_sharpness_reduction"}) {
    EXPECT(std::find(kRemovedGraphicsSettings.begin(), kRemovedGraphicsSettings.end(), key) !=
           kRemovedGraphicsSettings.end());
  }

  // Every row has its Portuguese text.
  for (const char* text : {"Graphics card", "Render resolution", "Anti-aliasing", "Multisampling", "Texture filtering", "Shadow resolution",
                           "2\xC3\x97 MSAA", "4\xC3\x97 MSAA (Compatibility)",
                           "Use 2\xC3\x97 MSAA for best performance. Try 4\xC3\x97 only if you see graphics problems "
                           "with 2\xC3\x97.",
                           " \xE2\x80\x94 Recommended for 1440p",
                           "Fixed: the pixel shader render target path sets the samples"}) {
    EXPECT(Count(pt, std::string("\n") + text + "\t") == 1);
  }

  // The startup log and the Bug Report describe what is left.
  StartupDiagnostics diagnostics;
  diagnostics.graphics.render_width = 2560;
  diagnostics.graphics.render_height = 1440;
  diagnostics.graphics.guest_width = 1280;
  diagnostics.graphics.guest_height = 720;
  diagnostics.graphics.msaa = "2x native";
  diagnostics.graphics.render_target_path = "rtv";
  std::string joined;
  for (const std::string& line : FormatStartupDiagnostics(diagnostics)) joined += line + "\n";
  for (const char* field : {"render=2560x1440", "guest=1280x720", "target=rtv", "msaa=2x native"}) {
    EXPECT(Has(joined, field));
  }
  for (const char* field : {"Upscaling", "upscaler", "Sharpness", "sharpness", "nternal", "hdr=", "color space="}) {
    EXPECT(!Has(joined, field));
  }
  EXPECT(Count(settings, "\"Graphics pipeline: backend=") == 1);

  // The crash report's renderer field holds 160 bytes; the longest realistic text fits.
  const std::string renderer = "render=5120x2880 | msaa=4x compatibility | target=rtv";
  EXPECT(renderer.size() < 160);
}

// FXAA is a GPU driver pass on the guest output; the presenter's effect list never names it.
void TestFxaaProductionPath() {
  const fs::path xenos = fs::path(IM2_SDK_SOURCE_DIR) / "src/gpu/xenos";
  EXPECT(Has(ReadText(xenos / "xenos_settings.h"), "Allowed(\"none\", \"fxaa\", \"fxaa_extreme\"), kRequiresRestart);"));
  const std::string driver = ReadText(xenos / "xenos_graphics_driver_base.cpp");
  EXPECT(Has(driver, "SetDesiredSwapPostEffect(ParseSwapPostEffect(swap_post_effect.Get()));"));
  const std::string d3d12 = ReadText(xenos / "d3d12/command_processor.cpp");
  EXPECT(Has(d3d12, "SwapPostEffect swap_post_effect = GetActualSwapPostEffect();"));
  EXPECT(Has(d3d12, "SetExternalPipeline(swap_post_effect == SwapPostEffect::kFXAAExtreme"));
  const std::string vulkan = ReadText(xenos / "vulkan/command_processor.cpp");
  EXPECT(Has(vulkan, "SwapPostEffect swap_post_effect = GetActualSwapPostEffect();"));
  EXPECT(Has(vulkan, "BindExternalComputePipeline(swap_post_effect == SwapPostEffect::kFXAAExtreme"));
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
  EXPECT(position("0203-vulkan-presenter-spatial-upscalers.patch") < position("0204-d3d12-presenter-nvidia-image-scaling.windows.patch"));
  EXPECT(size_t(position("0204-d3d12-presenter-nvidia-image-scaling.windows.patch")) < last);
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
  std::printf("System color settings\n");
  TestNoSystemColorChanges();
  std::printf("MSAA and render target path\n");
  TestMsaaAndRenderTargetPath();
  std::printf("Configuration, launcher and diagnostics\n");
  TestConfiguration();
  std::printf("Patches 0201 to 0204\n");
  TestFxaaProductionPath();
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
