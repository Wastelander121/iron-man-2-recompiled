// Render resolution 1x to 4x and the internal render resolution (100, 75, 50%) on the patched SDK's own code: the
// scale split, EDRAM and scaled resolve sizing (rex/graphics/render_scale.h), host viewports with the half-pixel
// offset, scissors and resolves (draw_util, compiled from the SDK source), and guest texture layouts (rexruntime).
// Headless: no device, window or audio.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include <rex/cvar.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/render_scale.h>
#include <rex/graphics/render_target_diagnostics.h>
#include <rex/graphics/shared_memory.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/system/xmemory.h>

#include "internal_render_scale.h"

namespace {

using namespace rex::graphics;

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

constexpr uint32_t kWidth = 1280;
constexpr uint32_t kHeight = 720;
constexpr int kPercents[] = {100, 75, 50};
// D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP: the R32 view of the EDRAM buffer.
constexpr uint64_t kMaxTypedBufferElements = uint64_t(1) << 27;

template <typename T>
void SetRegister(RegisterFile& regs, T value) {
  regs[T::register_index] = value.value;
}

void SetFloat(RegisterFile& regs, uint32_t index, float value) {
  regs[index] = std::bit_cast<uint32_t>(value);
}

void TestInternalSplit() {
  for (uint32_t scale = 1; scale <= 4; ++scale) {
    for (const int percent : kPercents) {
      const InternalRenderScale split = SplitInternalRenderScale(scale, percent);
      // The launcher's description and the SDK's host render targets agree.
      EXPECT(GuestToHostPixels(kWidth, split.host_quarters) ==
             uint32_t(iron_man_2::InternalRenderWidth(int(scale), percent)));
      EXPECT(GuestToHostPixels(kHeight, split.host_quarters) ==
             uint32_t(iron_man_2::InternalRenderHeight(int(scale), percent)));
      // EDRAM, resolves and textures: never above the render resolution, never below the host render targets.
      EXPECT(split.draw_scale >= 1 && split.draw_scale <= scale);
      EXPECT(split.host_quarters <= split.draw_scale * 4 && split.host_quarters > (split.draw_scale - 1) * 4);
      if (percent == 100) {
        EXPECT(split.host_quarters == scale * 4 && split.draw_scale == scale);
      }
    }
  }
  // 1x at 75% and 50% keeps native EDRAM, resolves and textures; only the host render targets shrink.
  EXPECT(SplitInternalRenderScale(1, 75).draw_scale == 1 && SplitInternalRenderScale(1, 75).host_quarters == 3);
  EXPECT(SplitInternalRenderScale(1, 50).draw_scale == 1 && SplitInternalRenderScale(1, 50).host_quarters == 2);
  EXPECT(SplitInternalRenderScale(3, 50).draw_scale == 2 && SplitInternalRenderScale(3, 50).host_quarters == 6);
  EXPECT(SplitInternalRenderScale(4, 75).draw_scale == 3 && SplitInternalRenderScale(4, 75).host_quarters == 12);
  // Unset or unknown values are native, in the SDK and in the launcher alike.
  for (const int percent : {0, -1, 25, 60, 99, 101}) {
    EXPECT(InternalRenderQuartersPerScale(percent) == 4);
    EXPECT(iron_man_2::NormalizeInternalRenderScale(percent) == 100);
  }
  EXPECT(iron_man_2::DescribeInternalRenderResolution(1, 75) == "Internal render resolution: 75% 960x540 -> 1280x720");
  EXPECT(iron_man_2::DescribeInternalRenderResolution(4, 50) ==
         "Internal render resolution: 50% 2560x1440 -> 5120x2880");
  EXPECT(iron_man_2::InternalRenderLabel(0) == "100% Native");
  EXPECT(iron_man_2::RequiredRenderTargetPath(75, "") == "rtv");
  EXPECT(!iron_man_2::RequiredRenderTargetPath(100, ""));
  EXPECT(!iron_man_2::RequiredRenderTargetPath(50, "rov"));
}

void TestEdramAndScaledResolveSizes() {
  for (uint32_t scale = 1; scale <= 4; ++scale) {
    const uint32_t edram = EdramBufferBytes(scale, scale);
    EXPECT(edram == xenos::kEdramTileCount * xenos::kEdramTileWidthSamples * xenos::kEdramTileHeightSamples * 4 *
                        scale * scale);
    EXPECT(edram / 4 <= kMaxTypedBufferElements);
  }
  // The largest scale ReXGlue accepts still fits the typed view and a 32-bit size.
  EXPECT(uint64_t(EdramBufferBytes(7, 7)) / 4 <= kMaxTypedBufferElements);
  // Each scaled resolve buffer spans 2 GB at a 1 GB step: the fewest that cover the guest memory times the scale.
  const size_t counts[] = {0, 1, 4, 7};
  for (uint32_t scale = 2; scale <= 4; ++scale) {
    const uint64_t space = uint64_t(SharedMemory::kBufferSize) * scale * scale;
    const size_t count = ScaledResolveBufferCount(SharedMemory::kBufferSize, scale, scale);
    EXPECT(count == counts[scale - 1]);
    EXPECT(uint64_t(count - 1) * (uint64_t(1) << 30) + (uint64_t(2) << 30) >= space);
    EXPECT(count < 2 || uint64_t(count - 2) * (uint64_t(1) << 30) + (uint64_t(2) << 30) < space);
  }
  EXPECT(ScaledResolveBufferCount(SharedMemory::kBufferSize, 1, 1) == 0);
}

// The game's D3D9 full-screen viewport for a 1280x720 target, pixel centers at .0.
RegisterFile ViewportRegisters() {
  RegisterFile regs;
  reg::PA_CL_VTE_CNTL vte{};
  vte.vport_x_scale_ena = vte.vport_x_offset_ena = vte.vport_y_scale_ena = vte.vport_y_offset_ena = 1;
  vte.vport_z_scale_ena = vte.vport_z_offset_ena = 1;
  SetRegister(regs, vte);
  SetFloat(regs, XE_GPU_REG_PA_CL_VPORT_XSCALE, kWidth * 0.5f);
  SetFloat(regs, XE_GPU_REG_PA_CL_VPORT_XOFFSET, kWidth * 0.5f);
  SetFloat(regs, XE_GPU_REG_PA_CL_VPORT_YSCALE, -(kHeight * 0.5f));
  SetFloat(regs, XE_GPU_REG_PA_CL_VPORT_YOFFSET, kHeight * 0.5f);
  SetFloat(regs, XE_GPU_REG_PA_CL_VPORT_ZSCALE, 1.0f);
  SetFloat(regs, XE_GPU_REG_PA_CL_VPORT_ZOFFSET, 0.0f);
  return regs;
}

draw_util::ViewportInfo Viewport(const RegisterFile& regs, uint32_t quarters) {
  draw_util::ViewportInfo info{};
  draw_util::GetHostViewportInfoAtHostScale(regs, quarters, quarters, false, 32767, 32767, false,
                                            reg::RB_DEPTHCONTROL{}, false, false, false, info);
  return info;
}

// Where a guest NDC x lands, in guest pixels, after the host viewport at this scale.
double GuestPixelX(const draw_util::ViewportInfo& info, uint32_t quarters, double ndc) {
  const double host = info.xy_offset[0] + (ndc * info.ndc_scale[0] + info.ndc_offset[0] + 1.0) * 0.5 * info.xy_extent[0];
  return host * 4.0 / quarters;
}

void TestViewportAndHalfPixel() {
  const RegisterFile regs = ViewportRegisters();
  const uint32_t quarters_list[] = {2, 3, 4, 6, 8, 9, 12, 16};
  for (const bool half_pixel : {false, true}) {
    EXPECT(rex::cvar::SetFlagByName("half_pixel_offset", half_pixel ? "true" : "false"));
    for (const uint32_t quarters : quarters_list) {
      const draw_util::ViewportInfo info = Viewport(regs, quarters);
      EXPECT(info.xy_offset[0] == 0 && info.xy_offset[1] == 0);
      EXPECT(info.xy_extent[0] == GuestToHostPixels(kWidth, quarters));
      EXPECT(info.xy_extent[1] == GuestToHostPixels(kHeight, quarters));
      // The same guest pixel at every scale: the half-pixel offset stays half a guest pixel, not a host one.
      for (const double ndc : {-1.0, -0.5, 0.0, 0.25, 1.0}) {
        const double expected = kWidth * 0.5 * (ndc + 1.0) + (half_pixel ? 0.5 : 0.0);
        EXPECT(std::abs(GuestPixelX(info, quarters, ndc) - expected) < 1e-3);
      }
    }
  }
  rex::cvar::ResetToDefault("half_pixel_offset");
  EXPECT(rex::cvar::GetFlagByName("half_pixel_offset") == "true");
}

void TestScissor() {
  RegisterFile regs;
  reg::PA_SC_WINDOW_SCISSOR_BR window{};
  window.br_x = kWidth;
  window.br_y = kHeight;
  SetRegister(regs, window);
  reg::PA_SC_SCREEN_SCISSOR_BR screen{};
  screen.br_x = 8192;
  screen.br_y = 8192;
  SetRegister(regs, screen);
  reg::RB_SURFACE_INFO surface{};
  surface.surface_pitch = kWidth;
  SetRegister(regs, surface);
  draw_util::Scissor guest;
  draw_util::GetScissor(regs, guest);
  EXPECT(guest.offset[0] == 0 && guest.offset[1] == 0 && guest.extent[0] == kWidth && guest.extent[1] == kHeight);
  for (const uint32_t quarters : {2u, 3u, 4u, 6u, 8u, 9u, 12u, 16u}) {
    draw_util::Scissor host = guest;
    draw_util::ScaleScissorToHost(host, quarters, quarters);
    EXPECT(host.extent[0] == GuestToHostPixels(kWidth, quarters) && host.extent[1] == GuestToHostPixels(kHeight, quarters));
    // A rectangle off the host grid grows outward, never cutting guest pixels.
    draw_util::Scissor odd{{1, 3}, {5, 7}};
    draw_util::ScaleScissorToHost(odd, quarters, quarters);
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t offset = i ? 3 : 1;
      const uint32_t extent = i ? 7 : 5;
      EXPECT(odd.offset[i] * 4 <= offset * quarters);
      EXPECT((odd.offset[i] + odd.extent[i]) * 4 >= (offset + extent) * quarters);
    }
  }
}

struct Resolve {
  bool ok = false;
  draw_util::ResolveInfo info{};
};

Resolve RunResolve(rex::memory::Memory& memory, uint32_t vertices_physical, uint32_t scale) {
  RegisterFile regs;
  reg::RB_COPY_CONTROL copy{};
  copy.copy_command = xenos::CopyCommand::kRaw;
  SetRegister(regs, copy);
  reg::RB_SURFACE_INFO surface{};
  surface.surface_pitch = kWidth;
  SetRegister(regs, surface);
  reg::RB_COLOR_INFO color{};
  color.color_format = xenos::ColorRenderTargetFormat::k_8_8_8_8;
  regs[XE_GPU_REG_RB_COLOR_INFO] = color.value;
  reg::RB_COPY_DEST_INFO dest{};
  dest.copy_dest_format = xenos::ColorFormat::k_8_8_8_8;
  SetRegister(regs, dest);
  reg::RB_COPY_DEST_PITCH pitch{};
  pitch.copy_dest_pitch = kWidth;
  pitch.copy_dest_height = kHeight;
  SetRegister(regs, pitch);
  regs[XE_GPU_REG_RB_COPY_DEST_BASE] = 0x01000000;
  reg::PA_SC_WINDOW_SCISSOR_BR window{};
  window.br_x = kWidth;
  window.br_y = kHeight;
  SetRegister(regs, window);
  reg::PA_SC_SCREEN_SCISSOR_BR screen{};
  screen.br_x = 8192;
  screen.br_y = 8192;
  SetRegister(regs, screen);
  xenos::xe_gpu_vertex_fetch_t fetch{};
  fetch.type = xenos::FetchConstantType::kVertex;
  fetch.address = vertices_physical >> 2;
  fetch.endian = xenos::Endian::kNone;
  fetch.size = 6;
  regs[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0] = fetch.dword_0;
  regs[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 1] = fetch.dword_1;
  Resolve resolve;
  resolve.ok = draw_util::GetResolveInfo(regs, memory, scale, scale, false, false, resolve.info);
  return resolve;
}

void TestResolves() {
  rex::memory::Memory memory;
  EXPECT(memory.Initialize());
  auto* heap = const_cast<rex::memory::BaseHeap*>(memory.LookupHeap(0xA0000000));
  uint32_t address = 0;
  EXPECT(heap && heap->Alloc(4096, 4096, rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                             rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite, false, &address));
  if (!address) {
    return;
  }
  // The D3D9 resolve rectangle, offset back by the half pixel the guest's positions carry.
  float* vertices = memory.TranslateVirtual<float*>(address);
  const float rectangle[] = {-0.5f, -0.5f, kWidth - 0.5f, -0.5f, kWidth - 0.5f, kHeight - 0.5f};
  std::copy(std::begin(rectangle), std::end(rectangle), vertices);
  const uint32_t physical = address & 0x1FFFFFFF;

  uint32_t native_start = 0;
  uint32_t native_length = 0;
  for (uint32_t scale = 1; scale <= 4; ++scale) {
    const Resolve resolve = RunResolve(memory, physical, scale);
    EXPECT(resolve.ok);
    const draw_util::ResolveInfo& info = resolve.info;
    EXPECT(info.coordinate_info.width_div_8 == kWidth / 8 && info.height_div_8 == kHeight / 8);
    EXPECT(info.coordinate_info.draw_resolution_scale_x == scale && info.coordinate_info.draw_resolution_scale_y == scale);
    // EDRAM tiles stay the guest's: 16 tiles a row, 45 rows from tile 0, whatever the scale.
    uint32_t base = 0, row_length = 0, rows = 0, pitch = 0;
    info.GetCopyEdramTileSpan(base, row_length, rows, pitch);
    EXPECT(base == 0 && row_length == 16 && rows == 45 && pitch == 16);
    EXPECT(row_length * rows == 720);
    // The guest destination is native memory at every scale; the scaled copy lives in the scaled address space.
    EXPECT(info.copy_dest_base == 0x01000000);
    EXPECT(info.copy_dest_extent_length >= kWidth * kHeight * 4 &&
           info.copy_dest_extent_length <= kWidth * rex::align(kHeight, xenos::kTextureTileWidthHeight) * 4);
    if (scale == 1) {
      native_start = info.copy_dest_extent_start;
      native_length = info.copy_dest_extent_length;
    }
    EXPECT(info.copy_dest_extent_start == native_start && info.copy_dest_extent_length == native_length);
    EXPECT(uint64_t(info.copy_dest_extent_start + info.copy_dest_extent_length) * scale * scale <=
           uint64_t(SharedMemory::kBufferSize) * scale * scale);
    // The half-pixel gap is filled only when the resolve is scaled.
    EXPECT(info.color_edram_info.fill_half_pixel_offset == (scale > 1));
    draw_util::ResolveCopyShaderConstants constants;
    uint32_t groups_x = 0, groups_y = 0;
    const draw_util::ResolveCopyShaderIndex shader = info.GetCopyShader(scale, scale, constants, groups_x, groups_y);
    EXPECT(shader == draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA);
    const draw_util::ResolveCopyShaderInfo& shader_info = draw_util::resolve_copy_shader_info[size_t(shader)];
    EXPECT((groups_x << shader_info.group_size_x_log2) >= kWidth * scale &&
           ((groups_x - 1) << shader_info.group_size_x_log2) < kWidth * scale);
    EXPECT((groups_y << shader_info.group_size_y_log2) >= kHeight * scale &&
           ((groups_y - 1) << shader_info.group_size_y_log2) < kHeight * scale);
  }
  EXPECT(rex::cvar::SetFlagByName("resolve_resolution_scale_fill_half_pixel_offset", "false"));
  EXPECT(!RunResolve(memory, physical, 2).info.color_edram_info.fill_half_pixel_offset);
  rex::cvar::ResetToDefault("resolve_resolution_scale_fill_half_pixel_offset");
  heap->Release(address, nullptr);
}

void TestGuestTextureLayout() {
  // A 1280x720 resolve target as the guest lays it out: tiled 32x32, 4 KB subresources. Scaling never changes this.
  const texture_util::TextureGuestLayout layout = texture_util::GetGuestTextureLayout(
      xenos::DataDimension::k2DOrStacked, kWidth / 32, kWidth, kHeight, 1, true, xenos::TextureFormat::k_8_8_8_8, true,
      true, 10);
  EXPECT(layout.base.row_pitch_bytes == kWidth * 4);
  EXPECT(layout.base.level_data_extent_bytes >= kWidth * kHeight * 4);
  EXPECT(layout.base.level_data_extent_bytes % xenos::kTextureSubresourceAlignmentBytes == 0);
  EXPECT(layout.packed_level >= 1 && layout.packed_level <= 10);
  uint32_t previous_offset = 0;
  for (uint32_t level = 1; level <= std::min(layout.max_level, layout.packed_level); ++level) {
    const auto& mip = layout.mips[level];
    const uint32_t width = std::max(kWidth >> level, 1u);
    const uint32_t height = std::max(kHeight >> level, 1u);
    EXPECT(mip.x_extent_blocks >= width && mip.y_extent_blocks >= height);
    EXPECT(mip.row_pitch_bytes % (xenos::kTextureTileWidthHeight * 4) == 0);
    EXPECT(level == 1 || layout.mip_offsets_bytes[level] > previous_offset);
    EXPECT(layout.mip_offsets_bytes[level] % xenos::kTextureSubresourceAlignmentBytes == 0);
    previous_offset = layout.mip_offsets_bytes[level];
  }
  EXPECT(layout.mips_total_extent_bytes > previous_offset);
}

// The render target diagnostics log each distinct event once and stop at the limit with one notice; overlap follows
// the EDRAM's wrap at 2048 tiles, which the 2048 - N surfaces of an ultrawide back buffer reach.
void TestRenderTargetDiagnostics() {
  using rex::graphics::DiagnosticDedup;
  using Decision = DiagnosticDedup::Decision;
  DiagnosticDedup dedup(2);
  EXPECT(dedup.Admit(1) == Decision::kLog);
  EXPECT(dedup.Admit(1) == Decision::kSkip);
  EXPECT(dedup.Admit(2) == Decision::kLog);
  EXPECT(dedup.Admit(3) == Decision::kLimitReached);
  EXPECT(dedup.Admit(4) == Decision::kSkip);
  EXPECT(dedup.Admit(1) == Decision::kSkip);
  const uint32_t a[] = {1, 2};
  const uint32_t b[] = {2, 1};
  EXPECT(rex::graphics::DiagnosticHash(a, 2) != rex::graphics::DiagnosticHash(b, 2));

  using rex::graphics::EdramRangesOverlap;
  constexpr uint32_t kTiles = xenos::kEdramTileCount;
  EXPECT(kTiles == 2048);
  // 1280 x 720 colour then depth: 720 tiles of 80 x 16 each, back to back.
  EXPECT(!EdramRangesOverlap(0, 720, 720, 720, kTiles));
  EXPECT(EdramRangesOverlap(0, 721, 720, 720, kTiles));
  // 21:9 1680 x 720: 945 + 945 tiles still fit; 32:9 2880 x 720 colour and depth wrap into each other.
  EXPECT(!EdramRangesOverlap(0, 945, 945, 945, kTiles));
  EXPECT(EdramRangesOverlap(0, 1620, 1620, 1620, kTiles));
  EXPECT(EdramRangesOverlap(2000, 100, 0, 10, kTiles));
  EXPECT(!EdramRangesOverlap(2000, 48, 0, 10, kTiles));
  EXPECT(!EdramRangesOverlap(5, 0, 0, 2048, kTiles));
  EXPECT(EdramRangesOverlap(5, 1, 0, 2048, kTiles));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  rex::InitLogging();
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"internal render scale split at 1x-4x and 100/75/50%", TestInternalSplit},
                          {"EDRAM and scaled resolve sizes at 1x-4x", TestEdramAndScaledResolveSizes},
                          {"host viewport and half-pixel offset at host scales", TestViewportAndHalfPixel},
                          {"scissor at host scales", TestScissor},
                          {"resolve extents, tiles and guest memory at 1x-4x", TestResolves},
                          {"guest texture pitch, mips and alignment", TestGuestTextureLayout},
                          {"render target diagnostics dedup and EDRAM overlap", TestRenderTargetDiagnostics}};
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
