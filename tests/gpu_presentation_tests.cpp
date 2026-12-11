// Headless presentation, frame profile and shutdown order tests. The image checks run the presenter's bilinear shader
// on the Direct3D 12 software adapter; no window or swap chain is created.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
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

#include <gpu/xenos/frame_capture.h>
#include <gpu/xenos/frame_profile.h>
#include <gpu/xenos/pipeline/shader/guest_pixel_grid.h>
#include <gpu/xenos/host/present_policy.h>
#include <rex/hash.h>
#include <rex/setting.h>
#include <rex/xenos/texture.h>

#include "dev_gpu_diagnostics.h"
#include "log_policy.h"
#include "test_isolation.h"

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

void TestTimestampRing() {
  using rex::gpu::ProfileSpan;
  using rex::gpu::TimestampRing;
  TimestampRing ring;
  CHECK(ring.Close(ProfileSpan::kSubmission) == TimestampRing::kNone);
  CHECK(ring.Open(ProfileSpan::kSubmission, 1) == 0);
  CHECK(ring.Open(ProfileSpan::kSubmission, 1) == TimestampRing::kNone);
  CHECK(ring.Open(ProfileSpan::kResolve, 1) == 1);
  CHECK(ring.Close(ProfileSpan::kResolve) == 1);
  CHECK(ring.Close(ProfileSpan::kResolve) == TimestampRing::kNone);
  CHECK(ring.Close(ProfileSpan::kSubmission) == 0);
  CHECK(ring.Open(ProfileSpan::kSubmission, 2) == 2);
  CHECK(ring.Close(ProfileSpan::kSubmission) == 2);
  // Every span kind has its own open slot, including the transfer and texture load spans.
  CHECK(ring.Open(ProfileSpan::kTransfer, 2) == 3 && ring.Open(ProfileSpan::kTextureLoad, 2) == 4);
  CHECK(ring.Close(ProfileSpan::kTextureLoad) == 4 && ring.Close(ProfileSpan::kTransfer) == 3);

  std::vector<uint32_t> pairs;
  ring.ForEachOf(2, [&](uint32_t pair) { pairs.push_back(pair); });
  CHECK((pairs == std::vector<uint32_t>{4, 3, 2}));

  pairs.clear();
  const auto retire = [&](uint32_t pair, ProfileSpan) { pairs.push_back(pair); };
  ring.Retire(0, retire);
  CHECK(pairs.empty());
  ring.Retire(1, retire);
  CHECK((pairs == std::vector<uint32_t>{0, 1}));
  pairs.clear();
  ring.Retire(2, retire);
  CHECK((pairs == std::vector<uint32_t>{2, 3, 4}));

  ring.Reset();
  uint32_t opened = 0;
  while (ring.Open(ProfileSpan::kFxaa, 3) != TimestampRing::kNone && opened <= TimestampRing::kPairs) {
    ring.Close(ProfileSpan::kFxaa);
    ++opened;
  }
  CHECK(opened == TimestampRing::kPairs);
  ring.Retire(3, [](uint32_t, ProfileSpan) {});
  CHECK(ring.Open(ProfileSpan::kFxaa, 4) != TimestampRing::kNone);

  // The backend's pattern over many wraps (log 039 had ~150 spans per frame): three submissions in flight, each
  // resolving exactly its own closed pairs, and no pair reused before the submission that wrote it completed.
  ring.Reset();
  constexpr uint64_t kInFlight = 3;
  constexpr ProfileSpan kSpans[] = {ProfileSpan::kResolve, ProfileSpan::kTransfer, ProfileSpan::kTextureLoad};
  std::vector<uint64_t> pair_owner(TimestampRing::kPairs, 0);
  bool reused_early = false, resolved_exactly = true, exhausted = false, recovered = true;
  uint64_t completed = 0;
  for (uint64_t submission = 1; submission <= 200; ++submission) {
    std::vector<uint32_t> opened;
    const auto open = [&](ProfileSpan span) {
      const uint32_t pair = ring.Open(span, submission);
      if (pair == TimestampRing::kNone) {
        exhausted = true;
        return;
      }
      reused_early = reused_early || pair_owner[pair] > completed;
      pair_owner[pair] = submission;
      opened.push_back(pair);
    };
    open(ProfileSpan::kSubmission);
    for (int i = 0; i < 150; ++i) {
      open(kSpans[i % 3]);
      ring.Close(kSpans[i % 3]);
    }
    ring.Close(ProfileSpan::kSubmission);
    std::vector<uint32_t> resolved;
    ring.ForEachOf(submission, [&](uint32_t pair) { resolved.push_back(pair); });
    std::sort(opened.begin(), opened.end());
    std::sort(resolved.begin(), resolved.end());
    resolved_exactly = resolved_exactly && resolved == opened;
    if (submission > kInFlight) {
      completed = submission - kInFlight;
      ring.Retire(completed, [](uint32_t, ProfileSpan) {});
    }
  }
  CHECK(!reused_early && resolved_exactly && !exhausted);
  // With nothing retired the ring runs out, refuses further spans, and takes them again once a submission completes.
  ring.Reset();
  uint32_t taken = 0;
  for (uint64_t submission = 1; submission <= 10; ++submission) {
    for (int i = 0; i < 200; ++i) {
      if (ring.Open(ProfileSpan::kTextureLoad, submission) != TimestampRing::kNone) {
        ++taken;
      }
      ring.Close(ProfileSpan::kTextureLoad);
    }
  }
  CHECK(taken == TimestampRing::kPairs);
  CHECK(ring.Open(ProfileSpan::kTransfer, 11) == TimestampRing::kNone);
  uint32_t retired = 0;
  ring.Retire(1, [&](uint32_t, ProfileSpan) { ++retired; });
  recovered = retired == 200 && ring.Open(ProfileSpan::kTransfer, 11) == 0;
  CHECK(recovered);
}

void TestFrameProfile() {
  using rex::gpu::FrameProfile;
  using rex::gpu::ProfileCount;
  using rex::gpu::ProfileSpan;
  using rex::gpu::ProfileTime;
  using std::chrono::milliseconds;

  FrameProfile& profile = FrameProfile::Get();
  rex::gpu::ProfileFrameState state;
  state.render_width = 5120;
  state.render_height = 2880;
  const FrameProfile::Clock::time_point start = FrameProfile::Clock::now();

  CHECK(!profile.enabled());
  profile.Count(ProfileCount::kDraws, 999);
  CHECK(!profile.EndFrame(start, state));

  profile.SetEnabled(true);
  CHECK(!profile.EndFrame(start, state));
  std::optional<std::pair<std::string, std::string>> report;
  int frames = 0;
  while (!report && frames < 1000) {
    ++frames;
    profile.Count(ProfileCount::kDraws, 100);
    profile.Time(ProfileTime::kGuestWait, milliseconds(5));
    profile.Span(ProfileSpan::kSubmission, 40'000'000);
    report = profile.EndFrame(start + frames * milliseconds(50), state);
  }
  CHECK(frames == 100);
  CHECK(report.has_value());
  if (report) {
    CHECK(report->first.find("20.0 fps, frame 50.00 ms (longest 50.00)") != std::string::npos);
    CHECK(report->first.find("GPU 40.00 ms (resolve n/a, transfers n/a, texture loads n/a, FXAA n/a)") !=
          std::string::npos);
    CHECK(report->first.find("CPU command thread 45.00 ms, game wait 5.00") != std::string::npos);
    CHECK(report->second.find("per frame 100 draws") != std::string::npos);
    CHECK(report->second.find("0.0 EDRAM transfers in 0.0 passes") != std::string::npos);
    CHECK(report->second.find("0 unmeasured GPU spans") != std::string::npos);
    CHECK(report->second.find("render 5120x2880 | video memory n/a") != std::string::npos);
  }

  // Transfers and texture loads reach the backend recorder only while the profile is on; resolve clears are timed
  // with their resolve.
  struct Recorded {
    std::vector<std::pair<ProfileSpan, bool>> calls;
  } recorded;
  profile.SetSpanRecorder(
      [](void* context, ProfileSpan span, bool begin) {
        static_cast<Recorded*>(context)->calls.emplace_back(span, begin);
      },
      &recorded);
  const std::array<std::vector<int>, 3> transfers = {std::vector<int>{1, 2}, std::vector<int>{3},
                                                     std::vector<int>{4, 5, 6}};
  int target = 0;
  const std::array<int*, 3> targets = {&target, nullptr, &target};
  CHECK(rex::gpu::CountProfiledTransfers(3, targets.data(), transfers.data(), false) == 5);
  CHECK(rex::gpu::CountProfiledTransfers(3, targets.data(), transfers.data(), true) == 0);
  {
    const rex::gpu::ProfileTransfersScope none(0);
    const rex::gpu::ProfileTransfersScope five(5);
    const rex::gpu::ProfileSpanScope load(ProfileSpan::kTextureLoad);
  }
  CHECK((recorded.calls == std::vector<std::pair<ProfileSpan, bool>>{{ProfileSpan::kTransfer, true},
                                                                     {ProfileSpan::kTextureLoad, true},
                                                                     {ProfileSpan::kTextureLoad, false},
                                                                     {ProfileSpan::kTransfer, false}}));
  profile.SetEnabled(false);
  recorded.calls.clear();
  CHECK(rex::gpu::CountProfiledTransfers(3, targets.data(), transfers.data(), false) == 0);
  {
    const rex::gpu::ProfileTransfersScope off(5);
  }
  CHECK(recorded.calls.empty());
  profile.SetSpanRecorder(nullptr, nullptr);
  CHECK(!profile.EndFrame(start + milliseconds(60'000), state));

  const std::string settings = ReadSource("src/gpu/xenos/xenos_settings.h");
  CHECK(settings.find("REX_SETTING(bool, frame_profile, false,") != std::string::npos);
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

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

void TestFrameCaptureDds() {
  rex::gpu::CaptureImage image;
  image.dxgi_format = 24;  // DXGI_FORMAT_R10G10B10A2_UNORM
  image.width = 3;
  image.height = 2;
  image.row_bytes = 12;
  image.data.assign(24, 0x5A);
  const std::vector<uint8_t> file = rex::gpu::EncodeCaptureDds(image);
  CHECK(file.size() == 148 + 24);
  uint32_t header[37] = {};
  std::memcpy(header, file.data(), sizeof(header));
  CHECK(header[0] == 0x20534444u && header[1] == 124 && header[3] == 2 && header[4] == 3 && header[5] == 12);
  CHECK(header[19] == 32 && header[20] == 4 && header[21] == 0x30315844u && header[27] == 0x1000);
  CHECK(header[32] == 24 && header[33] == 3 && header[35] == 1);
  CHECK(file[148] == 0x5A && file.back() == 0x5A);
}

// Runs a title frame with the given resolve count through the capture's frame accounting.
void CaptureFrame(rex::gpu::FrameCapture& capture, const std::string& directory, uint32_t resolves) {
  for (uint32_t i = 0; i < resolves; ++i) {
    capture.Resolve(0x10000000u + i * 0x100000u, 0x100000u, "test");
  }
  capture.EndFrame(directory);
}

void TestFrameCaptureSelection() {
  using rex::gpu::FrameCapture;
  {
    FrameCapture capture;
    for (uint32_t frame = 0; frame < FrameCapture::kGameplayFrames + 10; ++frame) {
      CaptureFrame(capture, {}, FrameCapture::kGameplayResolves);
      CHECK(!capture.capturing());
    }
  }

  iron_man_2::test_isolation::IsolatedTempDir temp("im2_frame_capture");
  CHECK(temp.ok());
  if (!temp.ok()) {
    return;
  }
  const std::filesystem::path directory = temp.Child("iron_man_2_001_captures");
  const std::u8string directory_u8 = directory.u8string();
  const std::string directory_text(reinterpret_cast<const char*>(directory_u8.data()), directory_u8.size());
  {
    FrameCapture capture;
    // Menus resolve less; a short drop restarts the gameplay streak.
    for (uint32_t frame = 0; frame < FrameCapture::kGameplayFrames - 1; ++frame) {
      CaptureFrame(capture, directory_text, FrameCapture::kGameplayResolves);
    }
    CaptureFrame(capture, directory_text, FrameCapture::kGameplayResolves - 1);
    for (uint32_t frame = 0; frame < FrameCapture::kGameplayFrames - 1; ++frame) {
      CaptureFrame(capture, directory_text, FrameCapture::kGameplayResolves);
      CHECK(!capture.capturing());
    }
    CaptureFrame(capture, directory_text, FrameCapture::kGameplayResolves);
    CHECK(capture.capturing());
    const uint64_t first_frame = capture.frame();

    // Three band resolves into one 1280x720 texture, then a later resolve elsewhere.
    capture.Draw(0x1111, 0x2222, true);
    capture.Resolve(0x00A00000u, 0x00140000u, "band 0");
    capture.Resolve(0x00B40000u, 0x00140000u, "band 1");
    CHECK(capture.LastResolveOf(0x00A00000u, 0x00384000u) == 2);
    capture.Resolve(0x00C80000u, 0x00104000u, "band 2");
    capture.Resolve(0x01000000u, 0x00040000u, "bloom");
    CHECK(capture.LastResolveOf(0x00A00000u, 0x00384000u) == 3);
    CHECK(capture.LastResolveOf(0x01000000u, 0x1000u) == 4);
    CHECK(capture.LastResolveOf(0x02000000u, 0x1000u) == 0);
    const int texture = 0;
    CHECK(capture.AdmitTexture(&texture, 3));
    CHECK(!capture.AdmitTexture(&texture, 3));
    CHECK(capture.AdmitTexture(&texture, 4));
    CHECK(!capture.AdmitTexture(&texture, 0));
    CHECK(capture.DrawText() == "draw 1 vs 0000000000001111 ps 0000000000002222");

    CHECK(!capture.Reserve("huge", FrameCapture::kMaxImageBytes + 1));
    const auto name = capture.Reserve("swap", 24);
    CHECK(name && *name == "f" + std::to_string(first_frame) + "_001_swap.dds");
    for (uint32_t i = 1; i < FrameCapture::kMaxImagesPerFrame; ++i) {
      CHECK(capture.Reserve("t", 1).has_value());
    }
    CHECK(!capture.Reserve("over", 1));
    if (name) {
      rex::gpu::CaptureImage image;
      image.file_name = *name;
      image.dxgi_format = 28;
      image.width = 2;
      image.height = 3;
      image.row_bytes = 8;
      image.data.assign(24, 0x7F);
      capture.Write("swap metadata", std::move(image));
    }
    capture.RequestPresenterCapture("presented");
    const auto request = capture.TakePresenterRequest();
    CHECK(request && request->first == first_frame && request->second == "presented");
    CHECK(!capture.TakePresenterRequest());
    CaptureFrame(capture, directory_text, FrameCapture::kGameplayResolves);
    CHECK(!capture.capturing());

    // Later captures wait kFramesBetweenCaptures frames and stop after kMaxFrames.
    uint32_t captures = 1;
    for (uint32_t frame = 0; frame < FrameCapture::kFramesBetweenCaptures * 4; ++frame) {
      CaptureFrame(capture, directory_text, FrameCapture::kGameplayResolves);
      if (capture.capturing()) {
        ++captures;
        CHECK(capture.frame() - first_frame >= FrameCapture::kFramesBetweenCaptures);
      }
    }
    CHECK(captures == FrameCapture::kMaxFrames);
    capture.Stop();
  }

  const std::string index = ReadFile(directory / "index.txt");
  CHECK(index.find(" begin: capture 1 of 3, 600 gameplay frames in a row") != std::string::npos);
  CHECK(index.find(" resolve #3 band 2 | after draw 1 vs 0000000000001111 ps 0000000000002222") != std::string::npos);
  CHECK(index.find("_001_swap.dds | swap metadata\n") != std::string::npos);
  CHECK(index.find(" skipped over (0.0 MB): capture limit") != std::string::npos);
  CHECK(index.find(" end: 1 draws (1 per sample), 20 resolves, 64 images") != std::string::npos);
  std::filesystem::path dds;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.path().extension() == ".dds") {
      dds = entry.path();
    }
  }
  const std::string dds_file = ReadFile(dds);
  CHECK(dds_file.size() == 148 + 24 && dds_file.compare(0, 4, "DDS ") == 0);
  CHECK(temp.Cleanup());
}

struct TestXenosSettings : rex::SettingOwner {
  REX_SETTING(bool, frame_profile, false, "test");
  REX_SETTING(bool, render_target_diagnostics, false, "test");
  REX_SETTING(std::string, frame_capture_directory, "", "test");
  TestXenosSettings() : rex::SettingOwner("gpu.xenos") {}
};

void TestAutoDevGpuDiagnostics() {
  // Dev builds enable auto-diagnostics; Release builds do not.
  CHECK(iron_man_2::kAutoDevGpuDiagnostics);
  rex::SettingsRegistry& registry = rex::GetSettingsRegistry();
  {
    CHECK(!iron_man_2::ApplyDevGpuDiagnostics(registry, false));
    TestXenosSettings xenos;
    CHECK(registry.Register(xenos).has_value());
    CHECK(!xenos.frame_profile.Get());
    CHECK(!xenos.render_target_diagnostics.Get());
    registry.Unregister(xenos);
  }
  {
    CHECK(iron_man_2::ApplyDevGpuDiagnostics(registry, true));
    TestXenosSettings xenos;
    CHECK(registry.Register(xenos).has_value());
    CHECK(xenos.frame_profile.Get());
    CHECK(xenos.render_target_diagnostics.Get());
    CHECK(xenos.frame_profile.GetLayer() == rex::SettingLayer::kTitle);
    CHECK(xenos.render_target_diagnostics.GetLayer() == rex::SettingLayer::kTitle);
    registry.Unregister(xenos);
  }

  // Frame captures go next to the session log; nothing is captured without a log.
  const std::filesystem::path log_file = std::filesystem::path("logs") / "iron_man_2_010.log";
  CHECK(iron_man_2::DevGpuCaptureDirectory(log_file) == std::filesystem::path("logs") / "iron_man_2_010_captures");
  CHECK(iron_man_2::DevGpuCaptureDirectory({}).empty());
  CHECK(!iron_man_2::ApplyDevGpuCaptureDirectory(registry, log_file, false));
  CHECK(!iron_man_2::ApplyDevGpuCaptureDirectory(registry, {}, true));
  {
    CHECK(iron_man_2::ApplyDevGpuCaptureDirectory(registry, log_file, true));
    TestXenosSettings xenos;
    CHECK(registry.Register(xenos).has_value());
    CHECK(std::filesystem::path(xenos.frame_capture_directory.Get()) ==
          std::filesystem::path("logs") / "iron_man_2_010_captures");
    CHECK(xenos.frame_capture_directory.GetLayer() == rex::SettingLayer::kTitle);
    registry.Unregister(xenos);
  }

  // Minimal log policy keeps both diagnostic prefixes.
  CHECK(iron_man_2::KeepWithoutDetailedLogging(iron_man_2::LogSeverity::kInfo,
                                               "Frame profile: 60.0 fps, frame 16.67 ms"));
  CHECK(iron_man_2::KeepWithoutDetailedLogging(iron_man_2::LogSeverity::kInfo,
                                               "Render target diagnostics: created 1280x720"));

  // CMake gates the macro off in Release; launcher_host applies it in OnConfigure (initial launch and relaunch).
  const std::string launcher_cmake = ReadRepoFile("cmake/Launcher.cmake");
  CHECK(launcher_cmake.find("$<$<NOT:$<CONFIG:Release>>:IM2_DEV_GPU_DIAGNOSTICS=1>") != std::string::npos);
  const std::string host = ReadRepoFile("src/launcher_host.cpp");
  const size_t on_configure = host.find("OnConfigure(rex::SettingsRegistry& registry)");
  const size_t apply_call = host.find("ApplyDevGpuDiagnostics(registry);", on_configure);
  CHECK(on_configure != std::string::npos && apply_call != std::string::npos);
  const size_t attach_log = host.find("AttachLog(user_root);", on_configure);
  const size_t capture_call = host.find("ApplyDevGpuCaptureDirectory(registry, ActiveLogFile());", on_configure);
  CHECK(attach_log != std::string::npos && capture_call != std::string::npos && attach_log < capture_call);
  // Player settings.cpp never persists these temporary diagnostic keys.
  const std::string settings_cpp = ReadRepoFile("src/settings.cpp");
  CHECK(settings_cpp.find("frame_profile") == std::string::npos);
  CHECK(settings_cpp.find("render_target_diagnostics") == std::string::npos);
  CHECK(settings_cpp.find("frame_capture_directory") == std::string::npos);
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
  TestTimestampRing();
  TestFrameProfile();
  TestShutdownOrder();
  TestTextureMipLayoutAndIndexBufferMemo();
  TestAutoDevGpuDiagnostics();
  TestGuestPixelGrid();
  TestFrameCaptureDds();
  TestFrameCaptureSelection();
#ifdef _WIN32
  TestSyntheticImage();
#endif
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
