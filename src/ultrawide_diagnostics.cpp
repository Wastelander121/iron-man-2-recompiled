#include "ultrawide_diagnostics.h"

#include <cstring>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc.h>

REXCVAR_DEFINE_BOOL(iron_man_2_ultrawide_diagnostics, false, "Iron Man 2",
                    "Log the guest's back buffer, render target objects, projections and 2D canvas once per distinct "
                    "call, for the True Ultrawide investigation; rendering is unchanged");

namespace iron_man_2 {
namespace {

GuestEventLog g_back_buffers(16);
GuestEventLog g_render_targets(96);
GuestEventLog g_projections(64);
GuestEventLog g_canvases(4);

uint32_t Load32(const uint8_t* base, uint32_t address) {
  return rex::memory::load_and_swap<uint32_t>(base + address);
}

float LoadFloat(const uint8_t* base, uint32_t address) {
  const uint32_t bits = Load32(base, address);
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

// Logging only reads registers and guest memory; a different image is reported once and left alone.
template <typename Words>
bool Logging(const uint8_t* base, const Words& fingerprint, const char* function) {
  if (!REXCVAR_GET(iron_man_2_ultrawide_diagnostics)) {
    return false;
  }
  const bool matches = MatchesFingerprint(fingerprint, [base](uint32_t address) { return Load32(base, address); });
  static std::atomic<bool> warned{false};
  if (!matches && !warned.exchange(true)) {
    REXLOG_WARN("Ultrawide diagnostics: {} is not the supported game's; it is not logged", function);
  }
  return matches;
}

}  // namespace

void LogUltrawideDiagnosticsState() {
  if (REXCVAR_GET(iron_man_2_ultrawide_diagnostics)) {
    REXLOG_INFO("Ultrawide diagnostics: on (guest back buffer, render targets, projections and 2D canvas)");
  }
}

}  // namespace iron_man_2

REX_EXTERN(__imp__sub_82460168);
REX_HOOK_RAW(sub_82460168) {
  if (iron_man_2::Logging(base, iron_man_2::kBackBufferFingerprint, "the back buffer creation") &&
      iron_man_2::g_back_buffers.Admit(iron_man_2::GuestEventKey(
          {uint32_t(ctx.lr), ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32}))) {
    REXLOG_INFO("Ultrawide diagnostics: back buffer {}x{} args {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} from {:08X}",
                ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, ctx.r9.u32, ctx.r10.u32,
                uint32_t(ctx.lr));
  }
  __imp__sub_82460168(ctx, base);
}

REX_EXTERN(__imp__sub_822A5B00);
REX_HOOK_RAW(sub_822A5B00) {
  if (iron_man_2::Logging(base, iron_man_2::kRenderTargetFingerprint, "the render target object") &&
      iron_man_2::g_render_targets.Admit(iron_man_2::GuestEventKey(
          {uint32_t(ctx.lr), ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32}))) {
    REXLOG_INFO("Ultrawide diagnostics: render target {}x{} args {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} from {:08X}",
                ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, ctx.r9.u32, ctx.r10.u32,
                uint32_t(ctx.lr));
  }
  __imp__sub_822A5B00(ctx, base);
}

REX_EXTERN(__imp__sub_822FA3E0);
REX_HOOK_RAW(sub_822FA3E0) {
  const bool logging = iron_man_2::Logging(base, iron_man_2::kProjectionFingerprint, "the projection");
  const uint32_t matrix = ctx.r3.u32;
  const uint32_t caller = uint32_t(ctx.lr);
  const float fov = float(ctx.f1.f64), inverse_aspect = float(ctx.f2.f64);
  const float near_z = float(ctx.f3.f64), far_z = float(ctx.f4.f64);
  __imp__sub_822FA3E0(ctx, base);
  uint32_t fov_bits, aspect_bits;
  std::memcpy(&fov_bits, &fov, sizeof(fov_bits));
  std::memcpy(&aspect_bits, &inverse_aspect, sizeof(aspect_bits));
  if (logging && iron_man_2::g_projections.Admit(iron_man_2::GuestEventKey({caller, fov_bits, aspect_bits}))) {
    REXLOG_INFO(
        "Ultrawide diagnostics: projection fov {} inverse aspect {} near {} far {} -> m00 {} m11 {} m22 {} m32 {} "
        "from {:08X}",
        fov, inverse_aspect, near_z, far_z, iron_man_2::LoadFloat(base, matrix),
        iron_man_2::LoadFloat(base, matrix + 20), iron_man_2::LoadFloat(base, matrix + 40),
        iron_man_2::LoadFloat(base, matrix + 56), caller);
  }
}

REX_EXTERN(__imp__sub_823093A0);
REX_HOOK_RAW(sub_823093A0) {
  const bool logging = iron_man_2::Logging(base, iron_man_2::kCanvasFingerprint, "the 2D canvas");
  const uint32_t caller = uint32_t(ctx.lr);
  __imp__sub_823093A0(ctx, base);
  const uint32_t canvas = ctx.r3.u32;
  if (logging && iron_man_2::g_canvases.Admit(iron_man_2::GuestEventKey({canvas}))) {
    REXLOG_INFO("Ultrawide diagnostics: 2D canvas at {:08X} size {}x{} from {:08X}", canvas,
                iron_man_2::LoadFloat(base, canvas + iron_man_2::kCanvasSizeOffset),
                iron_man_2::LoadFloat(base, canvas + iron_man_2::kCanvasSizeOffset + 4), caller);
  }
}
