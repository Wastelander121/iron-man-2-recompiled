// Headless presentation, frame profile and shutdown order tests. The image checks run the presenter's bilinear shader
// on the Direct3D 12 software adapter; no window or swap chain is created.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#endif

#include <gpu/xenos/pipeline/shader/guest_pixel_grid.h>
#include <gpu/xenos/host/present_policy.h>
#include <rex/hash.h>
#include <rex/xenos/texture.h>

#include "log_policy.h"

namespace {

int checks = 0;
int failures = 0;

#define CHECK(cond)                                        \
  do {                                                     \
    ++checks;                                              \
    if (!(cond)) {                                         \
      std::printf("FAIL line %d: %s\n", __LINE__, #cond);  \
      ++failures;                                          \
    }                                                      \
  } while (0)

using Size = std::pair<uint32_t, uint32_t>;

// The passes of the presenter's bilinear path.
std::vector<Size> Passes(Size input, Size output) {
  std::vector<Size> passes;
  Size size = input;
  for (;;) {
    const Size next(rex::gpu::NextDownsampleSize(size.first, output.first),
                    rex::gpu::NextDownsampleSize(size.second, output.second));
    if (next == size) {
      break;
    }
    size = next;
    passes.push_back(size);
  }
  passes.push_back(output);
  return passes;
}

std::string ReadSource(const char* relative) {
  std::ifstream file(std::string(IM2_SDK_SOURCE_DIR) + "/" + relative, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

std::string ReadRepoFile(const char* relative) {
  std::ifstream file(std::string(IM2_REPO_ROOT) + "/" + relative, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

void TestDownsamplePasses() {
  const Size output(1280, 720);
  CHECK((Passes({1280, 720}, output) == std::vector<Size>{output}));
  CHECK((Passes({2560, 1440}, output) == std::vector<Size>{output}));
  CHECK((Passes({640, 360}, output) == std::vector<Size>{output}));
  CHECK((Passes({3840, 2160}, output) == std::vector<Size>{{1920, 1080}, output}));
  CHECK((Passes({5120, 2880}, output) == std::vector<Size>{{2560, 1440}, output}));
  CHECK((Passes({5120, 2880}, {640, 360}) == std::vector<Size>{{2560, 1440}, {1280, 720}, {640, 360}}));
  CHECK((Passes({5120, 720}, output) == std::vector<Size>{{2560, 720}, output}));
  CHECK((Passes({5120, 2880}, {2560, 1440}) == std::vector<Size>{{2560, 1440}}));
  CHECK((Passes({5120, 2880}, {3840, 2160}) == std::vector<Size>{{3840, 2160}}));

  const std::string presenter = ReadSource("src/gpu/xenos/host/presenter.cpp");
  CHECK(presenter.find("NextDownsampleSize(size.first, output_width)") != std::string::npos);
  CHECK(presenter.find("if (!flow.effect_count) {") != std::string::npos);
}

// The title's threads stop before the GPU detaches.
void TestShutdownOrder() {
  const std::string source = ReadSource("src/kernel/title_state.cpp");
  const size_t shutdown = source.find("void TitleState::Shutdown() {");
  CHECK(shutdown != std::string::npos);
  if (shutdown == std::string::npos) {
    return;
  }
  const size_t stop = source.find("  StopThreads();", shutdown);
  const size_t detach = source.find("  DetachSystems();", shutdown);
  const size_t destroy = source.find("  DestroySubsystems();", shutdown);
  CHECK(stop != std::string::npos && detach != std::string::npos && destroy != std::string::npos);
  CHECK(stop < detach && detach < destroy);

  const std::string processor = ReadSource("src/gpu/xenos/command_processor.cpp");
  CHECK(processor.find("packet \"\n          \"{:08X}, type {}, opcode {:02X}, command processor {})") !=
        std::string::npos);
  // A wait the stop ends names what it waited for, and still ends the packet.
  const size_t wait_stop = processor.find("\"WAIT_REG_MEM stopped with the command processor after {} ms: {} {:08X}, value");
  CHECK(wait_stop != std::string::npos);
  CHECK(wait_stop != std::string::npos && processor.find("return false;", wait_stop) != std::string::npos);
}

void TestTextureMipLayoutAndIndexBufferMemo() {
  // Separate base_page is preserved when mip_min_level != 0 and base_page != mip_page.
  rex::xenos::TextureFetch fetch = {};
  fetch.dimension = rex::xenos::DataDimension::k2DOrStacked;
  fetch.size_2d.width = 255;
  fetch.size_2d.height = 255;
  fetch.base_address = 0x100;
  fetch.mip_address = 0x200;
  fetch.mip_min_level = 1;
  fetch.mip_max_level = 4;
  uint32_t base_page = 0, mip_page = 0, mip_min = 0, mip_max = 0;
  rex::xenos::GetSubresourcesFromFetchConstant(fetch, nullptr, nullptr, nullptr, &base_page, &mip_page, &mip_min,
                                               &mip_max);
  CHECK(base_page == 0x100);
  CHECK(mip_page == 0x200);
  CHECK(mip_min == 1 && mip_max == 4);

  // Packed level 0 keeps the whole mip tail at base_address.
  rex::xenos::TextureFetch packed = {};
  packed.dimension = rex::xenos::DataDimension::k2DOrStacked;
  packed.size_2d.width = 15;
  packed.size_2d.height = 15;
  packed.packed_mips = 1;
  packed.base_address = 0x300;
  packed.mip_address = 0x400;
  packed.mip_min_level = 0;
  packed.mip_max_level = 3;
  rex::xenos::GetSubresourcesFromFetchConstant(packed, nullptr, nullptr, nullptr, &base_page, &mip_page, &mip_min,
                                               &mip_max);
  CHECK(base_page == 0x300);
  CHECK(mip_page == 0x300);

  // 2x1 packs along X.
  uint32_t x_blocks = 0, y_blocks = 0, z_blocks = 0;
  CHECK(rex::xenos::GetPackedMipOffset(2, 1, 1, rex::xenos::TextureFormat::k_8_8_8_8, 0, x_blocks, y_blocks, z_blocks));
  CHECK(x_blocks == 16 && y_blocks == 0 && z_blocks == 0);

  // D3D12 and Vulkan both sample level 0 for kBaseMap when base_page != 0.
  const std::string d3d12_tc = ReadSource("src/gpu/xenos/d3d12/texture_cache.cpp");
  const std::string vk_tc = ReadSource("src/gpu/xenos/vulkan/texture_cache.cpp");
  CHECK(d3d12_tc.find("if (mip_base_map && base_page != 0) {\n    mip_min_level = 0;") != std::string::npos);
  CHECK(vk_tc.find("if (parameters.mip_base_map && base_page != 0) {\n    mip_min_level = 0;") != std::string::npos);

  // D3D12 index buffer view memoization matches Vulkan 0195.
  const std::string d3d12_cp = ReadSource("src/gpu/xenos/d3d12/command_processor.cpp");
  CHECK(d3d12_cp.find("current_index_buffer_view_") != std::string::npos);
  CHECK(d3d12_cp.find("start_index = guest_index_base >> index_size_log2;") != std::string::npos);
}

// Microcode of the title's screen swizzle pixel shaders, as the shader storage keeps it.
constexpr uint32_t kScreenSwizzleDepth[] = {
    0x02600000u, 0x00120830u, 0x14000012u, 0x00000000u, 0x00C40B20u, 0x00000022u,
    0x00000CC8u, 0x00C6AC00u, 0x00FF81A1u, 0x00000CC8u, 0x0000DB00u, 0x000080E8u,
    0x010003C8u, 0x00B11A00u, 0x00FF00A1u, 0x00000CC8u, 0x001B7100u, 0x00FF01A0u,
    0x01000CC8u, 0x006C7100u, 0x00FF01A5u, 0x00000CC8u, 0x06710600u, 0x000101ECu,
    0x010003C8u, 0xB0B01A00u, 0x003900ABu, 0x21000810u, 0x88F61F1Fu, 0x00400000u,
    0x21101810u, 0xF8FF1F1Fu, 0x00400000u, 0x3D801016u, 0x6C000000u, 0x010000E2u,
    0x00800FC8u, 0x00000000u, 0x000000E2u, 0x00004A4Eu, 0x8A211D9Bu, 0x949E0D89u,
};
constexpr uint32_t kScreenSwizzleColor[] = {
    0x02600000u, 0x00120820u, 0x04000012u, 0x00000000u, 0x00C40A10u, 0x00000022u,
    0x00000CC8u, 0x00C6AC00u, 0x00FF81A1u, 0x00000CC8u, 0x0000DB00u, 0x000080E8u,
    0x010003C8u, 0x00B11A00u, 0x00FF00A1u, 0x00000CC8u, 0x001B7100u, 0x00FF01A0u,
    0x01000CC8u, 0x006C7100u, 0x00FF01A5u, 0x00000CC8u, 0x06710600u, 0x000101ECu,
    0x000003C8u, 0xB0B01A00u, 0x003900ABu, 0x01000810u, 0x88F61F1Fu, 0x00400000u,
    0x00800FC8u, 0x00000000u, 0x000000E2u, 0x00004A4Eu, 0xC70F0EFBu, 0x79F04F68u,
};

uint64_t UcodeHash(std::span<const uint32_t> dwords) {
  return rex::HashXXH3(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(dwords.data()), dwords.size_bytes()));
}

// The swizzle shaders take frac(PsParamGen / 4) as the phase in a group of four pixels and shift phases
// above 1.5 by -3, reordering each group as [0,2,1,3] for the console's interleaved 4x samples. The
// translators give PsParamGen as floor(SV_Position) * 4 / host_scale_quarters.
int SwizzleSourcePixel(uint64_t ucode_hash, int host_pixel, int scale) {
  float guest_position = float(host_pixel) * (4.0f / float(scale * 4));
  if (rex::gpu::IsSampleSwizzleShader(ucode_hash)) {
    guest_position = std::floor(guest_position * 0.25f) * 4.0f;
  }
  const float quarter = guest_position * 0.25f;
  const float phase = (quarter - std::floor(quarter)) * 4.0f;
  const float shift = phase > 1.5f ? phase - 3.0f : phase;
  return int(std::floor(float(host_pixel) + 0.5f + shift * float(scale)));
}

void TestGuestPixelGrid() {
  const uint64_t depth = UcodeHash(kScreenSwizzleDepth);
  const uint64_t color = UcodeHash(kScreenSwizzleColor);
  CHECK(depth == 0xACA3348285D1DF4Dull);
  CHECK(color == 0xA457483E8AABADCAull);
  CHECK(rex::gpu::IsSampleSwizzleShader(depth));
  CHECK(rex::gpu::IsSampleSwizzleShader(color));
  CHECK(!rex::gpu::IsSampleSwizzleShader(0x7FDAE3B5BF4C2841ull));

  // Host render targets keep a pixel's samples adjacent, so every host pixel reads itself at every scale.
  for (const uint64_t hash : {depth, color}) {
    for (int scale = 1; scale <= 4; ++scale) {
      int mismatches = 0;
      for (int host = 0; host < 16 * scale; ++host) {
        mismatches += SwizzleSourcePixel(hash, host, scale) != host;
      }
      CHECK(mismatches == 0);
    }
  }
  // Unsnapped, 1x applies the console reorder to the host layout and 2x also reads across groups.
  static constexpr int kSourceInGroup[] = {0, 2, 1, 3};
  for (int host = 0; host < 16; ++host) {
    CHECK(SwizzleSourcePixel(0, host, 1) == (host & ~3) + kSourceInGroup[host & 3]);
  }
  int unsnapped_mismatches = 0;
  for (int host = 0; host < 32; ++host) {
    unsnapped_mismatches += SwizzleSourcePixel(0, host, 2) != host;
  }
  CHECK(unsnapped_mismatches > 0);

  using rex::xenos::MSAASamples;
  for (const MSAASamples samples : {MSAASamples::k1X, MSAASamples::k2X, MSAASamples::k4X}) {
    CHECK(!rex::gpu::ShadesEveryHostSample(false, samples));
    CHECK(rex::gpu::ShadesEveryHostSample(true, samples) == (samples == MSAASamples::k4X));
  }

  const std::string dxbc = ReadSource("src/gpu/xenos/pipeline/shader/dxbc_translator.cpp");
  const std::string spirv = ReadSource("src/gpu/xenos/pipeline/shader/spirv_translator.cpp");
  CHECK(dxbc.find("if (IsSampleSwizzleShader(GetCurrentShader().GetUcodeDataHash())) {\n"
                  "      a_.OpMul(dxbc::Dest::R(param_gen_temp, 0b0011), dxbc::Src::R(param_gen_temp),\n"
                  "               dxbc::Src::LF(0.25f));\n"
                  "      a_.OpRoundNI(") != std::string::npos);
  CHECK(dxbc.find("NeedsIntegerGuestPixelPosition") == std::string::npos);
  CHECK(dxbc.find("shader_modification.pixel.sample_rate\n"
                  "              ? dxbc::InterpolationMode::kLinearSample") != std::string::npos);
  CHECK(dxbc.find("? dxbc::InterpolationMode::kLinearNoPerspectiveSample") != std::string::npos);
  CHECK(spirv.find("IsSampleSwizzleShader(GetCurrentShader().GetUcodeDataHash())") != std::string::npos);
  CHECK(spirv.find("param_gen_x = snap_to_sample_swizzle_group(param_gen_x);") != std::string::npos);
  CHECK(spirv.find("param_gen_y = snap_to_sample_swizzle_group(param_gen_y);") != std::string::npos);
  CHECK(spirv.find("builder_->addDecoration(interpolator, spv::DecorationSample);") != std::string::npos);
  CHECK(ReadSource("src/gpu/xenos/pipeline/shader/spirv_translator.h")
            .find("GetSPIRVShaderModification().pixel.sample_rate;") != std::string::npos);
  CHECK(ReadSource("src/gpu/xenos/pipeline/shader/dxbc_translator.h")
            .find("GetDXBCShaderModification().pixel.sample_rate;") != std::string::npos);
  const std::string vulkan = ReadSource("src/gpu/xenos/vulkan/pipeline_cache.cpp");
  CHECK(vulkan.find("GetProperties().sampleRateShading &&\n"
                    "        ShadesEveryHostSample(render_target_cache_.IsDrawResolutionScaled(),") != std::string::npos);
  CHECK(vulkan.find("pixel_shader_modification.pixel.sample_rate ||") != std::string::npos);
#if defined(_WIN32)
  CHECK(ReadSource("src/gpu/xenos/d3d12/pipeline_cache.cpp")
            .find("modification.pixel.sample_rate = static_cast<u32>(\n"
                  "        ShadesEveryHostSample(render_target_cache_.IsDrawResolutionScaled(),") != std::string::npos);
#endif
}

// The heat haze shaders round the displaced pixel position down to a whole pixel before reading the scene again.
constexpr uint32_t kHazeFloorThenScale[] = {
    0xC8030000u, 0x00B0B000u, 0xE0008200u,  // add r0.xy, r0.xy, r2.xy
    0xC8030000u, 0x00B00000u, 0xEA000000u,  // floor r0.xy, r0.xy
    0xC8030001u, 0x00B0B000u, 0xA1003900u,  // mul r1.xy, r0.xy, c57.xy
};

void TestHazeHostPixelGrid() {
  using rex::gpu::RoundsScenePositionToPixel;
  const std::span<const uint32_t> haze(kHazeFloorThenScale);
  CHECK(RoundsScenePositionToPixel(haze));
  CHECK(RoundsScenePositionToPixel(haze.subspan(3)));
  CHECK(!RoundsScenePositionToPixel(haze.first(6)));
  CHECK(!RoundsScenePositionToPixel(haze.subspan(6)));
  CHECK(!RoundsScenePositionToPixel({}));

  // Without displacement every host pixel reads the corner the full screen passes read, where the bilinear filter
  // averages the two pixel transparency pattern away; the guest rounding read one corner per guest pixel.
  for (int scale = 2; scale <= 4; ++scale) {
    const float host_scale = float(scale);
    const float corner = rex::gpu::GetHazeHostPixelCorner(host_scale);
    CHECK(corner == std::floor(corner));
    CHECK(std::fabs(corner - (0.5f - 0.5f * host_scale)) <= 0.5f);
    int mismatches = 0;
    int guest_repeats = 0;
    for (int host = 0; host < 1280 * scale; ++host) {
      const float guest_position = float(host) * (4.0f / float(scale * 4));
      const float rounded =
          std::nearbyint((guest_position * host_scale - float(host)) * (1.0f / rex::gpu::kDitherPeriodHostPixels)) *
              rex::gpu::kDitherPeriodHostPixels +
          float(host) + corner;
      mismatches += int(rounded) != host + int(corner);
      guest_repeats += int(std::floor(guest_position) == std::floor(float(host + 1) * (4.0f / float(scale * 4))));
    }
    CHECK(mismatches == 0);
    CHECK(guest_repeats > 0);
  }
  // A displaced read lands on the same cell of the two pixel transparency pattern.
  int swapped_cells = 0;
  for (int step = -4000; step <= 4000; ++step) {
    const float displacement = float(step) * 0.01f;
    const float rounded =
        std::nearbyint(displacement * (1.0f / rex::gpu::kDitherPeriodHostPixels)) * rex::gpu::kDitherPeriodHostPixels;
    swapped_cells += int(rounded) & 1;
    CHECK(std::fabs(rounded - displacement) <= 1.001f);
  }
  CHECK(swapped_cells == 0);

  for (const char* path : {"src/gpu/xenos/pipeline/shader/dxbc_translator_alu.cpp",
                           "src/gpu/xenos/pipeline/shader/spirv_translator_alu.cpp"}) {
    CHECK(ReadSource(path).find("RoundsScenePositionToPixel(GetCurrentShader().GetUcodeData())") != std::string::npos);
  }
}

// Glass, hair and shadow jitter take their phase from frac(PsParamGen.xy * 0.5), which must count host pixels.
void TestDitherHostPixelGrid() {
  using rex::gpu::kDitherPhaseBias;
  using rex::gpu::kDitherPhaseTolerance;
  for (int scale = 2; scale <= 4; ++scale) {
    int wrong_cells = 0;
    int missed = 0;
    for (int host = 0; host < 1280 * scale; ++host) {
      const float guest_half = float(host) * (4.0f / float(scale * 4)) * 0.5f;
      const float half_guest_position = float(host) * (2.0f / float(scale * 4));
      missed += !(std::fabs(guest_half - half_guest_position) < kDitherPhaseTolerance);
      const float phase = float(host) * 0.5f + kDitherPhaseBias;
      wrong_cells += int(std::floor((phase - std::floor(phase)) * 2.0f)) != (host & 1);
    }
    CHECK(missed == 0);
    CHECK(wrong_cells == 0);
    // Neighboring host pixels never match each other's position.
    CHECK(0.5f / float(scale) > 2.0f * kDitherPhaseTolerance);
  }
  for (const char* path : {"src/gpu/xenos/pipeline/shader/dxbc_translator_alu.cpp",
                           "src/gpu/xenos/pipeline/shader/spirv_translator_alu.cpp"}) {
    CHECK(ReadSource(path).find("DitherPhaseToHostPixels(") != std::string::npos);
  }
}

// The development-only frame profile, frame capture and automatic diagnostics are gone from the runtime and the host;
// render target diagnostics stay an opt-in support setting.
void TestTemporaryDiagnosticsRemoved() {
  const std::string settings = ReadSource("src/gpu/xenos/xenos_settings.h");
  CHECK(!settings.empty());
  CHECK(settings.find("frame_profile") == std::string::npos);
  CHECK(settings.find("frame_capture_directory") == std::string::npos);
  CHECK(settings.find("render_target_diagnostics") != std::string::npos);
  CHECK(ReadSource("src/gpu/xenos/frame_profile.h").empty());
  CHECK(ReadSource("src/gpu/xenos/frame_capture.h").empty());
  CHECK(ReadSource("src/gpu/xenos/pipeline/texture/invalid_fetch.h").empty());
  CHECK(ReadSource("CMakeLists.txt").find("REX_DEV_DIAGNOSTICS") == std::string::npos);
  CHECK(ReadSource("src/gpu/xenos/command_processor.cpp").find("FrameProfile") == std::string::npos);

  CHECK(ReadRepoFile("cmake/Launcher.cmake").find("IM2_DEV_") == std::string::npos);
  CHECK(ReadRepoFile("CMakeLists.txt").find("IM2_DEV_GPU_DIAGNOSTICS") == std::string::npos);
  CHECK(ReadRepoFile("CMakeLists.txt").find("IM2_DEV_QOL_DIAGNOSTICS") == std::string::npos);
  const std::string host = ReadRepoFile("src/launcher_host.cpp");
  CHECK(!host.empty() && host.find("ApplyDevGpu") == std::string::npos);
  CHECK(ReadRepoFile("src/dev_gpu_diagnostics.h").empty());

  CHECK(!iron_man_2::KeepWithoutDetailedLogging(iron_man_2::LogSeverity::kInfo, "Frame profile: 60.0 fps"));
  CHECK(iron_man_2::KeepWithoutDetailedLogging(iron_man_2::LogSeverity::kInfo,
                                               "Render target diagnostics: created 1280x720"));
  CHECK(iron_man_2::KeepWithoutDetailedLogging(iron_man_2::LogSeverity::kInfo, "GPU pass timing: frame 120"));
}

#ifdef _WIN32

using Microsoft::WRL::ComPtr;

#include "gpu/xenos/host/shaders/bytecode/d3d12_5_1/guest_output_bilinear_ps.h"
#include "gpu/xenos/host/shaders/bytecode/d3d12_5_1/guest_output_triangle_strip_rect_vs.h"

constexpr DXGI_FORMAT kImageFormat = DXGI_FORMAT_R10G10B10A2_UNORM;

uint32_t InputGray(uint32_t x, uint32_t y) { return (x * 187 + y * 233 + (x ^ y) * 29) % 1024; }

struct Device {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> signature;
  ComPtr<ID3D12PipelineState> pipeline;
};

bool CreateDevice(Device& out) {
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> warp;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
      FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&out.device)))) {
    return false;
  }
  D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
  D3D12_ROOT_PARAMETER parameters[3] = {};
  parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[0].DescriptorTable = {1, &range};
  parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[1].Constants = {0, 0, 4};
  parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
  parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[2].Constants = {0, 0, 4};
  parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  D3D12_STATIC_SAMPLER_DESC sampler = {};
  sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  sampler.MaxAnisotropy = 1;
  sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
  sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  D3D12_ROOT_SIGNATURE_DESC signature_desc = {3, parameters, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob;
  if (FAILED(D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) ||
      FAILED(out.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                             IID_PPV_ARGS(&out.signature)))) {
    return false;
  }
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = out.signature.Get();
  desc.VS = {kGuestOutputTriangleStripRectVS, sizeof(kGuestOutputTriangleStripRectVS)};
  desc.PS = {kGuestOutputBilinearPS, sizeof(kGuestOutputBilinearPS)};
  desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  desc.SampleMask = UINT_MAX;
  desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  desc.RasterizerState.DepthClipEnable = TRUE;
  desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  desc.NumRenderTargets = 1;
  desc.RTVFormats[0] = kImageFormat;
  desc.SampleDesc.Count = 1;
  return SUCCEEDED(out.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&out.pipeline)));
}

ComPtr<ID3D12Resource> Resource(ID3D12Device* device, D3D12_HEAP_TYPE heap_type, D3D12_RESOURCE_DIMENSION dimension,
                                uint32_t width, uint32_t height, D3D12_RESOURCE_STATES state,
                                D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
  D3D12_HEAP_PROPERTIES heap = {heap_type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = dimension;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  const bool buffer = dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Format = buffer ? DXGI_FORMAT_UNKNOWN : kImageFormat;
  desc.SampleDesc.Count = 1;
  desc.Layout = buffer ? D3D12_TEXTURE_LAYOUT_ROW_MAJOR : D3D12_TEXTURE_LAYOUT_UNKNOWN;
  desc.Flags = flags;
  ComPtr<ID3D12Resource> resource;
  device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource));
  return resource;
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  list->ResourceBarrier(1, &barrier);
}

// Draws the passes over a square synthetic image and returns the 10-bit red channel of the last one.
bool Reduce(const Device& context, uint32_t input_size, const std::vector<Size>& passes, std::vector<uint32_t>& out) {
  constexpr uint32_t kRowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  ID3D12Device* device = context.device.Get();
  std::vector<ComPtr<ID3D12Resource>> images;
  images.push_back(Resource(device, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_DIMENSION_TEXTURE2D, input_size,
                            input_size, D3D12_RESOURCE_STATE_COPY_DEST));
  for (const Size& pass : passes) {
    images.push_back(Resource(device, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_DIMENSION_TEXTURE2D, pass.first,
                              pass.second, D3D12_RESOURCE_STATE_RENDER_TARGET,
                              D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET));
  }
  const auto upload = Resource(device, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_DIMENSION_BUFFER, kRowPitch * input_size,
                               1, D3D12_RESOURCE_STATE_GENERIC_READ);
  const auto readback = Resource(device, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_DIMENSION_BUFFER,
                                 kRowPitch * passes.back().second, 1, D3D12_RESOURCE_STATE_COPY_DEST);

  D3D12_DESCRIPTOR_HEAP_DESC srv_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, UINT(images.size()),
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  D3D12_DESCRIPTOR_HEAP_DESC rtv_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, UINT(images.size()),
                                         D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  ComPtr<ID3D12DescriptorHeap> srvs, rtvs;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  D3D12_COMMAND_QUEUE_DESC queue_desc = {};
  if (FAILED(device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srvs))) ||
      FAILED(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtvs))) ||
      FAILED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))) ||
      FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
      FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), context.pipeline.Get(),
                                       IID_PPV_ARGS(&list))) ||
      FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
    return false;
  }

  void* mapped = nullptr;
  if (FAILED(upload->Map(0, nullptr, &mapped))) {
    return false;
  }
  for (uint32_t y = 0; y < input_size; ++y) {
    auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(mapped) + y * kRowPitch);
    for (uint32_t x = 0; x < input_size; ++x) {
      const uint32_t gray = InputGray(x, y);
      row[x] = gray | (gray << 10) | (gray << 20) | (3u << 30);
    }
  }
  upload->Unmap(0, nullptr);

  D3D12_TEXTURE_COPY_LOCATION source = {};
  source.pResource = upload.Get();
  source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  source.PlacedFootprint.Footprint = {kImageFormat, input_size, input_size, 1, kRowPitch};
  D3D12_TEXTURE_COPY_LOCATION destination = {};
  destination.pResource = images[0].Get();
  list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
  Transition(list.Get(), images[0].Get(), D3D12_RESOURCE_STATE_COPY_DEST,
             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

  const UINT srv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  list->SetGraphicsRootSignature(context.signature.Get());
  ID3D12DescriptorHeap* heaps[] = {srvs.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  for (size_t i = 0; i < passes.size(); ++i) {
    D3D12_CPU_DESCRIPTOR_HANDLE srv = srvs->GetCPUDescriptorHandleForHeapStart();
    srv.ptr += i * srv_step;
    device->CreateShaderResourceView(images[i].Get(), nullptr, srv);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += i * rtv_step;
    device->CreateRenderTargetView(images[i + 1].Get(), nullptr, rtv);
    D3D12_GPU_DESCRIPTOR_HANDLE table = srvs->GetGPUDescriptorHandleForHeapStart();
    table.ptr += i * srv_step;

    const D3D12_VIEWPORT viewport = {0, 0, float(passes[i].first), float(passes[i].second), 0, 1};
    const D3D12_RECT scissor = {0, 0, LONG(passes[i].first), LONG(passes[i].second)};
    const float rectangle[] = {-1.0f, 1.0f, 2.0f, -2.0f};
    struct {
      int32_t output_offset[2];
      float output_size_inv[2];
    } constants = {{0, 0}, {1.0f / passes[i].first, 1.0f / passes[i].second}};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->SetGraphicsRootDescriptorTable(0, table);
    list->SetGraphicsRoot32BitConstants(1, 4, rectangle, 0);
    list->SetGraphicsRoot32BitConstants(2, 4, &constants, 0);
    list->DrawInstanced(4, 1, 0, 0);
    Transition(list.Get(), images[i + 1].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
               i + 1 < passes.size() ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE);
  }

  D3D12_TEXTURE_COPY_LOCATION image = {};
  image.pResource = images.back().Get();
  D3D12_TEXTURE_COPY_LOCATION buffer = source;
  buffer.pResource = readback.Get();
  buffer.PlacedFootprint.Footprint = {kImageFormat, passes.back().first, passes.back().second, 1, kRowPitch};
  list->CopyTextureRegion(&buffer, 0, 0, 0, &image, nullptr);
  if (FAILED(list->Close())) {
    return false;
  }
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const bool completed = done && SUCCEEDED(queue->Signal(fence.Get(), 1)) &&
                         SUCCEEDED(fence->SetEventOnCompletion(1, done)) &&
                         WaitForSingleObject(done, 20'000) == WAIT_OBJECT_0;
  if (done) {
    CloseHandle(done);
  }
  if (!completed || FAILED(readback->Map(0, nullptr, &mapped))) {
    return false;
  }
  out.clear();
  for (uint32_t y = 0; y < passes.back().second; ++y) {
    const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(mapped) + y * kRowPitch);
    for (uint32_t x = 0; x < passes.back().first; ++x) {
      out.push_back(row[x] & 0x3FF);
    }
  }
  readback->Unmap(0, nullptr);
  return true;
}

// The largest difference from the average of the input texels behind each output pixel.
double LargestError(const std::vector<uint32_t>& pixels, uint32_t input_size, uint32_t output_size) {
  const uint32_t ratio = input_size / output_size;
  double largest = 0.0;
  for (uint32_t y = 0; y < output_size; ++y) {
    for (uint32_t x = 0; x < output_size; ++x) {
      double sum = 0.0;
      for (uint32_t sy = y * ratio; sy < (y + 1) * ratio; ++sy) {
        for (uint32_t sx = x * ratio; sx < (x + 1) * ratio; ++sx) {
          sum += InputGray(sx, sy);
        }
      }
      largest = std::max(largest, std::abs(pixels[y * output_size + x] - sum / (ratio * ratio)));
    }
  }
  return largest;
}

void TestSyntheticImage() {
  Device context;
  const bool created = CreateDevice(context);
  CHECK(created);
  if (!created) {
    return;
  }
  std::vector<uint32_t> pixels;
  for (const uint32_t ratio : {2u, 4u, 8u}) {
    const uint32_t input = 8 * ratio;
    const bool reduced = Reduce(context, input, Passes({input, input}, {8, 8}), pixels);
    CHECK(reduced);
    CHECK(reduced && LargestError(pixels, input, 8) <= 1.5);
  }
  // A single pass over a 4 times reduction misses most of the texels.
  const bool single = Reduce(context, 32, {{8, 8}}, pixels);
  CHECK(single);
  CHECK(single && LargestError(pixels, 32, 8) > 50.0);
}

#endif  // _WIN32

}  // namespace

int main() {
  TestDownsamplePasses();
  TestShutdownOrder();
  TestTextureMipLayoutAndIndexBufferMemo();
  TestTemporaryDiagnosticsRemoved();
  TestGuestPixelGrid();
  TestHazeHostPixelGrid();
  TestDitherHostPixelGrid();
#ifdef _WIN32
  TestSyntheticImage();
#endif
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
