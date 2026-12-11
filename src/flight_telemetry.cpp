#include "flight_telemetry.h"

#ifdef IM2_DEV_QOL_DIAGNOSTICS
#include <chrono>
#include <cstring>
#include <mutex>

#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>
#endif

namespace iron_man_2 {

#ifdef IM2_DEV_QOL_DIAGNOSTICS
namespace {

constexpr uint32_t kCodeBegin = 0x821A0000;
constexpr uint32_t kCodeEnd = 0x821A0000 + 0x6A46F4;

std::mutex g_mutex;
FlightTelemetry g_telemetry;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  return rex::memory::load_and_swap<uint32_t>(base + address);
}

float LoadFloat(const uint8_t* base, uint32_t address) {
  const uint32_t bits = Load32(base, address);
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

bool GuestObject(uint32_t address) {
  return address >= 0x10000 && address < 0xE0000000u && (address & 3) == 0;
}

template <typename Words>
bool Verified(const uint8_t* base, const Words& fingerprint) {
  static const bool matches =
      MatchesFingerprint(fingerprint, [base](uint32_t address) { return Load32(base, address); });
  return matches;
}

double WallSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t ActiveData(const uint8_t* base, uint32_t component) {
  if (!GuestObject(component)) {
    return 0;
  }
  const uint32_t holder = Load32(base, component + kComponentDataHolder);
  if (!GuestObject(holder)) {
    return 0;
  }
  const uint32_t data = Load32(base, holder + kComponentDataPointer);
  return GuestObject(data) && (Load32(base, data + kComponentFlags) & kComponentActive) ? data : 0;
}

// Calls one of the physics entity's getters, as the step itself does, and returns the pointer it gives back.
uint32_t EntityGetter(PPCContext& ctx, uint8_t* base, uint32_t entity, uint32_t slot, uint32_t argument) {
  const uint32_t vtable = Load32(base, entity);
  if (!GuestObject(vtable)) {
    return 0;
  }
  const uint32_t target = Load32(base, vtable + slot);
  if (target < kCodeBegin || target >= kCodeEnd || (target & 3) != 0) {
    return 0;
  }
  PPCFunc* getter = rex::ppc::ResolveFunction(target);
  if (!getter) {
    return 0;
  }
  const PPCContext saved = ctx;
  ctx.r3.u64 = entity;
  ctx.r4.u64 = argument;
  getter(ctx, base);
  const uint32_t result = ctx.r3.u32;
  ctx = saved;
  return GuestObject(result) ? result : 0;
}

void Record(PPCContext& ctx, uint8_t* base, FlightStepSample sample, uint32_t entity) {
  if (GuestObject(entity)) {
    if (const uint32_t transform = EntityGetter(ctx, base, entity, kEntityTransformSlot, 1)) {
      sample.altitude = LoadFloat(base, transform + kTransformTranslationY);
    }
    if (const uint32_t velocity = EntityGetter(ctx, base, entity, kEntityVelocitySlot, 0)) {
      sample.vertical_velocity = LoadFloat(base, velocity + 4);
    }
  }
  sample.wall_seconds = WallSeconds();
  std::optional<FlightTelemetrySummary> summary;
  {
    std::lock_guard lock(g_mutex);
    summary = g_telemetry.Add(sample);
  }
  if (summary) {
    for (const std::string& line : FormatFlightTelemetry(*summary)) {
      if (!line.empty()) {
        REXLOG_INFO("{}", line);
      }
    }
  }
}

}  // namespace

void LogFlightTelemetryState() {
  REXLOG_INFO("[DEBUG_SAULO][Flight] hover and flight step telemetry on, one line per mode every {:.0f} s",
              FlightTelemetry::kWindowSeconds);
}

#else

void LogFlightTelemetryState() {}

#endif

}  // namespace iron_man_2

#ifdef IM2_DEV_QOL_DIAGNOSTICS
REX_EXTERN(__imp__sub_823CE9F8);
REX_HOOK_RAW(sub_823CE9F8) {
  const uint32_t component = ctx.r3.u32;
  const uint32_t entity = ctx.r4.u32;
  const double dt = ctx.f1.f64;
  __imp__sub_823CE9F8(ctx, base);
  if (!iron_man_2::Verified(base, iron_man_2::kHoverStepFingerprint)) {
    return;
  }
  if (const uint32_t data = iron_man_2::ActiveData(base, component)) {
    iron_man_2::FlightStepSample sample;
    sample.mode = iron_man_2::FlightMode::kHover;
    sample.input = iron_man_2::HoverVerticalInput(iron_man_2::Load32(base, data + iron_man_2::kHoverModeFlags));
    sample.dt = dt;
    sample.commanded = iron_man_2::LoadFloat(base, data + iron_man_2::kHoverVelocityY);
    iron_man_2::Record(ctx, base, sample, entity);
  }
}

REX_EXTERN(__imp__sub_823D23C0);
REX_HOOK_RAW(sub_823D23C0) {
  const uint32_t component = ctx.r3.u32;
  const uint32_t entity = ctx.r4.u32;
  const double dt = ctx.f1.f64;
  __imp__sub_823D23C0(ctx, base);
  if (!iron_man_2::Verified(base, iron_man_2::kFlightStepFingerprint)) {
    return;
  }
  if (const uint32_t data = iron_man_2::ActiveData(base, component)) {
    iron_man_2::FlightStepSample sample;
    sample.mode = iron_man_2::FlightMode::kFlight;
    sample.input = iron_man_2::FlightVerticalInput(iron_man_2::LoadFloat(base, data + iron_man_2::kFlightRisePush));
    sample.dt = dt;
    sample.commanded = iron_man_2::LoadFloat(base, data + iron_man_2::kFlightRise);
    iron_man_2::Record(ctx, base, sample, entity);
  }
}
#endif
