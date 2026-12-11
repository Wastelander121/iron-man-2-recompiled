// Iron Man's real hover step (sub_823CE9F8) with its real vector and rotation helpers, on guest memory holding the
// real default.xex image. Only the physics entity is a stand-in: it hands the step its current velocity, takes the
// velocity the step commands and moves by it over the frame's dt, so the step's own dt handling alone decides whether
// vertical displacement depends on the frame rate.

#include "iron_man_2_pch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <vector>

#include "flight_telemetry.h"
#include "guest_fixture.h"

#include "__restfpr_24.inc"
#include "__restfpr_25.inc"
#include "__restgprlr_28.inc"
#include "__savefpr_24.inc"
#include "__savefpr_25.inc"
#include "__savegprlr_28.inc"
#include "sub_821A6DD8.inc"
#include "sub_82238270.inc"
#include "sub_823CE9F8.inc"

// The title's CRT cosine and sine, which the rotation helper calls.
REX_EXTERN(__imp__sub_827CD098) {
  ctx.f1.f64 = std::cos(ctx.f1.f64);
}
REX_EXTERN(sub_827CD098) {
  __imp__sub_827CD098(ctx, base);
}
REX_EXTERN(__imp__sub_827CCFB8) {
  ctx.f1.f64 = std::sin(ctx.f1.f64);
}
REX_EXTERN(sub_827CCFB8) {
  __imp__sub_827CCFB8(ctx, base);
}

namespace {

using namespace iron_man_2;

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

constexpr u32 kComponent = kHeap + 0x100;
constexpr u32 kHolder = kHeap + 0x200;
constexpr u32 kData = kHeap + 0x400;
constexpr u32 kEntity = kHeap + 0x1000;
constexpr u32 kEntityVtable = kHeap + 0x3000;
constexpr u32 kEntityVelocity = kHeap + 0x3800;
constexpr u32 kDownAxis = kHeap + 0x3900;
constexpr u32 kEntityGroundedByte = 616;

// Guest addresses inside the code range whose function-table slots the stand-in entity's virtuals take.
constexpr u32 kStubBase = 0x82800000;
constexpr u32 kStubVelocity = kStubBase;
constexpr u32 kStubSetVelocity = kStubBase + 4;
constexpr u32 kStubApply = kStubBase + 8;
constexpr u32 kStubImpulse = kStubBase + 12;
constexpr u32 kStubDownAxis = kStubBase + 16;
constexpr u32 kStubOrientation = kStubBase + 20;

// Hover component tuning (data fields the step reads): up gain, hold gain, steering gain, top climb speed.
constexpr float kUpGain = 4.0f;
constexpr float kHoldGain = 6.0f;
constexpr float kSteerGain = 4.0f;
constexpr float kMaxUpSpeed = 8.0f;
constexpr float kMinSteerShare = 4.0f;

struct Vec {
  float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
};

struct EntityCalls {
  int set_velocity = 0;
  int impulse = 0;
  Vec commanded;
};

EntityCalls g_calls;

Vec LoadVec(const GuestMemory& memory, u32 address) {
  return {memory.LoadFloat(address), memory.LoadFloat(address + 4), memory.LoadFloat(address + 8),
          memory.LoadFloat(address + 12)};
}

void StoreVec(GuestMemory& memory, u32 address, const Vec& v) {
  memory.StoreFloat(address, v.x);
  memory.StoreFloat(address + 4, v.y);
  memory.StoreFloat(address + 8, v.z);
  memory.StoreFloat(address + 12, v.w);
}

}  // namespace

REX_EXTERN(FlightStubVelocity) {
  ctx.r3.u64 = kEntityVelocity;
}
REX_EXTERN(FlightStubSetVelocity) {
  ++g_calls.set_velocity;
  const u32 v = ctx.r4.u32;
  g_calls.commanded = {std::bit_cast<float>(REX_LOAD_U32(v)), std::bit_cast<float>(REX_LOAD_U32(v + 4)),
                       std::bit_cast<float>(REX_LOAD_U32(v + 8)), std::bit_cast<float>(REX_LOAD_U32(v + 12))};
}
REX_EXTERN(FlightStubApply) {}
REX_EXTERN(FlightStubImpulse) {
  ++g_calls.impulse;
}
REX_EXTERN(FlightStubDownAxis) {
  ctx.r3.u64 = kDownAxis;
}
REX_EXTERN(FlightStubOrientation) {
  ctx.r3.u64 = 0;
}

namespace {

void Prepare(GuestMemory& memory) {
  std::memset(memory.base + kHeap, 0, 0x4000);
  memory.Store32(kComponent + kComponentDataHolder, kHolder);
  memory.Store32(kHolder + kComponentDataPointer, kData);
  memory.Store32(kData + kComponentFlags, kComponentActive);
  memory.StoreFloat(kData + 12, kUpGain);
  memory.StoreFloat(kData + 48, kSteerGain);
  memory.StoreFloat(kData + 52, kHoldGain);
  memory.StoreFloat(kData + 56, kMaxUpSpeed);
  memory.StoreFloat(kData + 60, kMinSteerShare);
  memory.StoreFloat(kData + 64, 0.0f);
  memory.Store32(kEntity, kEntityVtable);
  memory.base[kEntity + kEntityGroundedByte] = 0;
  StoreVec(memory, kDownAxis, {0.0f, -1.0f, 0.0f, 0.0f});
  const std::pair<u32, u32> slots[] = {{kEntityVelocitySlot, kStubVelocity}, {296, kStubSetVelocity},
                                       {304, kStubApply},                    {288, kStubImpulse},
                                       {212, kStubDownAxis},                 {72, kStubOrientation}};
  for (const auto& [slot, stub] : slots) {
    memory.Store32(kEntityVtable + slot, stub);
  }
  memory.SetFunction(kStubVelocity, FlightStubVelocity);
  memory.SetFunction(kStubSetVelocity, FlightStubSetVelocity);
  memory.SetFunction(kStubApply, FlightStubApply);
  memory.SetFunction(kStubImpulse, FlightStubImpulse);
  memory.SetFunction(kStubDownAxis, FlightStubDownAxis);
  memory.SetFunction(kStubOrientation, FlightStubOrientation);
  g_calls = {};
}

enum class Command { kUp, kHold, kDown };

u32 ModeFlags(Command command) {
  switch (command) {
    case Command::kUp:
      return kHoverModeUp;
    case Command::kDown:
      return kHoverModeDown;
    default:
      return 0;
  }
}

// How the stand-in world advances after each step: by the frame's real dt (a frame-rate independent integrator) or
// by the title's original 1/30 s whatever the frame took (the per-frame displacement this test must reject).
enum class Integrator { kRealDt, kPerFrame };

struct Trace {
  std::vector<double> time;
  std::vector<double> altitude;
  std::vector<double> velocity;
};

struct Run {
  std::function<double(int)> frame_dt;
  std::function<Command(double)> command;
  double seconds = 10.0;
  double gravity = 0.0;
  double start_velocity = 0.0;
  Integrator integrator = Integrator::kRealDt;
};

Trace Simulate(GuestMemory& memory, const Run& run) {
  Prepare(memory);
  Trace trace;
  double t = 0.0, altitude = 0.0, velocity = run.start_velocity;
  trace.time.push_back(0.0);
  trace.altitude.push_back(0.0);
  trace.velocity.push_back(velocity);
  for (int frame = 0; t < run.seconds - 1e-9; ++frame) {
    const double dt = run.frame_dt(frame);
    memory.Store32(kData + kHoverModeFlags, ModeFlags(run.command(t)));
    StoreVec(memory, kEntityVelocity, {0.0f, float(velocity), 0.0f, 0.0f});
    PPCContext ctx = NewContext();
    ctx.r3.u64 = kComponent;
    ctx.r4.u64 = kEntity;
    ctx.f1.f64 = double(float(dt));
    sub_823CE9F8(ctx, memory.base);
    const double moved = run.integrator == Integrator::kRealDt ? dt : 1.0 / 30.0;
    velocity = double(g_calls.commanded.y) - run.gravity * moved;
    altitude += velocity * moved;
    t += dt;
    trace.time.push_back(t);
    trace.altitude.push_back(altitude);
    trace.velocity.push_back(velocity);
  }
  return trace;
}

double At(const Trace& trace, const std::vector<double>& series, double seconds) {
  const auto it = std::lower_bound(trace.time.begin(), trace.time.end(), seconds - 1e-9);
  if (it == trace.time.end()) {
    return series.back();
  }
  const size_t i = size_t(it - trace.time.begin());
  if (i == 0) {
    return series.front();
  }
  const double t0 = trace.time[i - 1], t1 = trace.time[i];
  const double share = t1 > t0 ? (seconds - t0) / (t1 - t0) : 1.0;
  return series[i - 1] + (series[i] - series[i - 1]) * share;
}

double FirstTime(const Trace& trace, const std::vector<double>& series, const std::function<bool(double)>& reached,
                 double from = 0.0) {
  for (size_t i = 0; i < trace.time.size(); ++i) {
    if (trace.time[i] >= from - 1e-9 && reached(series[i])) {
      return trace.time[i];
    }
  }
  return -1.0;
}

double MaxOf(const std::vector<double>& series) {
  return *std::max_element(series.begin(), series.end());
}

std::function<double(int)> Fixed(int fps) {
  return [fps](int) { return 1.0 / fps; };
}

// A deterministic frame time in [1/160, 1/70] s.
std::function<double(int)> Variable() {
  return [](int frame) {
    const uint32_t hash = (uint32_t(frame) * 2654435761u) ^ 0x9E3779B9u;
    const double share = double(hash % 10007u) / 10006.0;
    return 1.0 / (70.0 + 90.0 * share);
  };
}

bool Near(double value, double reference, double relative, double absolute = 0.0) {
  return std::fabs(value - reference) <= std::max(std::fabs(reference) * relative, absolute);
}

constexpr int kRates[] = {30, 60, 90, 120, 144, 165, 240};

void TestImage(GuestMemory& memory) {
  EXPECT(MatchesFingerprint(kHoverStepFingerprint, [&](u32 address) { return memory.Load32(address); }));
  EXPECT(MatchesFingerprint(kFlightStepFingerprint, [&](u32 address) { return memory.Load32(address); }));
}

void TestCommandPath(GuestMemory& memory) {
  const Trace up = Simulate(memory, {Fixed(30), [](double) { return Command::kUp; }, 1.0 / 30.0});
  EXPECT(g_calls.set_velocity == 1);
  EXPECT(g_calls.impulse == 0);
  EXPECT(Near(memory.LoadFloat(kData + kHoverVelocityY), kMaxUpSpeed * kUpGain / 30.0, 1e-4));
  EXPECT(Near(g_calls.commanded.y, memory.LoadFloat(kData + kHoverVelocityY), 1e-6));
  EXPECT(up.time.size() == 2);
}

void TestRisePerRate(GuestMemory& memory) {
  const auto up = [](double) { return Command::kUp; };
  const Trace reference = Simulate(memory, {Fixed(30), up});
  const double ref1 = At(reference, reference.altitude, 1.0), ref3 = At(reference, reference.altitude, 3.0);
  const double ref10 = At(reference, reference.altitude, 10.0);
  const auto fast = [](double v) { return v >= 0.9 * kMaxUpSpeed; };
  const auto high = [](double a) { return a >= 10.0; };
  const double ref_accel = FirstTime(reference, reference.velocity, fast);
  const double ref_reach = FirstTime(reference, reference.altitude, high);
  std::printf("  rise from rest (up gain %.0f, top speed %.0f m/s)\n", kUpGain, kMaxUpSpeed);
  std::printf("  %-8s %8s %8s %8s %8s %8s %8s\n", "rate", "1 s m", "3 s m", "10 s m", "max m/s", "90% s", "10 m s");
  auto row = [&](const char* name, const Trace& trace) {
    std::printf("  %-8s %8.3f %8.3f %8.3f %8.3f %8.3f %8.3f\n", name, At(trace, trace.altitude, 1.0),
                At(trace, trace.altitude, 3.0), At(trace, trace.altitude, 10.0), MaxOf(trace.velocity),
                FirstTime(trace, trace.velocity, fast), FirstTime(trace, trace.altitude, high));
  };
  row("30", reference);
  for (const int rate : kRates) {
    const Trace trace = Simulate(memory, {Fixed(rate), up});
    if (rate != 30) {
      char name[16];
      std::snprintf(name, sizeof(name), "%d", rate);
      row(name, trace);
    }
    // The step's own first-order lag is Euler-integrated over dt, so 30 FPS climbs a few percent ahead in the first
    // second; a per-frame displacement would be rate / 30 times the reference instead.
    EXPECT(Near(At(trace, trace.altitude, 1.0), ref1, 0.05));
    EXPECT(Near(At(trace, trace.altitude, 3.0), ref3, 0.02));
    EXPECT(Near(At(trace, trace.altitude, 10.0), ref10, 0.01));
    EXPECT(Near(MaxOf(trace.velocity), kMaxUpSpeed, 0.001));
    EXPECT(Near(FirstTime(trace, trace.velocity, fast), ref_accel, 0.15, 2.0 / 30.0));
    EXPECT(Near(FirstTime(trace, trace.altitude, high), ref_reach, 0.03, 1.0 / 30.0));
  }
  const Trace variable = Simulate(memory, {Variable(), up});
  row("70-160", variable);
  EXPECT(Near(At(variable, variable.altitude, 1.0), ref1, 0.05));
  EXPECT(Near(At(variable, variable.altitude, 3.0), ref3, 0.02));
  EXPECT(Near(At(variable, variable.altitude, 10.0), ref10, 0.01));
}

void TestStopHoldAndTransitions(GuestMemory& memory) {
  const auto rise_then_hold = [](double t) { return t < 3.0 ? Command::kUp : Command::kHold; };
  const auto settle = [](double v) { return std::fabs(v) <= 0.1 * kMaxUpSpeed; };
  const Trace reference = Simulate(memory, {Fixed(30), rise_then_hold, 6.0});
  const double ref_stop = FirstTime(reference, reference.velocity, settle, 3.0) - 3.0;
  const double ref_final = reference.altitude.back();
  const auto cycle = [](double t) {
    const int phase = int(t) % 3;
    return phase == 0 ? Command::kUp : phase == 1 ? Command::kHold : Command::kDown;
  };
  const Trace cycle_reference = Simulate(memory, {Fixed(30), cycle, 9.0, 9.8});
  for (const int rate : kRates) {
    const Trace trace = Simulate(memory, {Fixed(rate), rise_then_hold, 6.0});
    EXPECT(Near(FirstTime(trace, trace.velocity, settle, 3.0) - 3.0, ref_stop, 0.15, 2.0 / 30.0));
    EXPECT(Near(trace.altitude.back(), ref_final, 0.02));
    const Trace hold = Simulate(memory, {Fixed(rate), [](double) { return Command::kHold; }, 10.0});
    EXPECT(std::fabs(hold.altitude.back()) < 1e-6);
    EXPECT(std::fabs(MaxOf(hold.velocity)) < 1e-6);
    // Gravity pulls a held hover down by about g / hold gain, plus the g * dt Euler term of the 30 FPS reference.
    const Trace cycled = Simulate(memory, {Fixed(rate), cycle, 9.0, 9.8});
    for (const double t : {1.0, 2.0, 3.0, 6.0, 9.0}) {
      EXPECT(Near(At(cycled, cycled.altitude, t), At(cycle_reference, cycle_reference.altitude, t), 0.10, 1.0));
    }
  }
  const Trace variable = Simulate(memory, {Variable(), cycle, 9.0, 9.8});
  EXPECT(Near(variable.altitude.back(), cycle_reference.altitude.back(), 0.10, 1.0));
  std::printf("  rise 3 s then hold: stop %.3f s, altitude %.3f m at 30 FPS; up/hold/down cycle with gravity %.3f m\n",
              ref_stop, ref_final, cycle_reference.altitude.back());
}

void TestDetectsPerFrameDisplacement(GuestMemory& memory) {
  const auto up = [](double) { return Command::kUp; };
  const Trace original = Simulate(memory, {Fixed(30), up});
  const double reference = At(original, original.altitude, 3.0);
  for (const int rate : {60, 120, 240}) {
    Run run{Fixed(rate), up};
    run.integrator = Integrator::kPerFrame;
    const Trace broken = Simulate(memory, run);
    const double climbed = At(broken, broken.altitude, 3.0);
    EXPECT(!Near(climbed, reference, 0.02));
    EXPECT(Near(climbed / reference, double(rate) / 30.0, 0.05));
  }
}

void TestTelemetryAggregation() {
  for (const int rate : {30, 240}) {
    FlightTelemetry telemetry;
    std::optional<FlightTelemetrySummary> summary;
    const double dt = 1.0 / rate;
    for (int frame = 0; !summary; ++frame) {
      FlightStepSample sample;
      sample.mode = FlightMode::kFlight;
      sample.input = VerticalInput::kUp;
      sample.dt = dt;
      sample.wall_seconds = frame * dt;
      sample.altitude = float(8.0 * frame * dt);
      sample.vertical_velocity = 8.0f;
      summary = telemetry.Add(sample);
    }
    const VerticalBucket& up = summary->modes[size_t(FlightMode::kFlight)].inputs[size_t(VerticalInput::kUp)];
    EXPECT(Near(up.climb / up.span_dt, 8.0, 0.01));
    EXPECT(Near(up.climb / up.velocity_integral, 1.0, 0.01));
    EXPECT(Near(summary->modes[size_t(FlightMode::kFlight)].dt_sum / summary->real_seconds, 1.0, 0.01));
    const auto lines = FormatFlightTelemetry(*summary);
    EXPECT(lines[size_t(FlightMode::kHover)].empty());
    EXPECT(lines[size_t(FlightMode::kFlight)].starts_with("[DEBUG_SAULO][Flight] flight | real 10.0"));
  }
  FlightTelemetry telemetry;
  FlightStepSample sample;
  sample.altitude = 0.0f;
  sample.wall_seconds = 0.0;
  EXPECT(!telemetry.Add(sample));
  sample.altitude = 100.0f;
  sample.wall_seconds = 2.0;
  EXPECT(!telemetry.Add(sample));
  sample.mode = FlightMode::kFlight;
  sample.wall_seconds = 10.0;
  const auto summary = telemetry.Add(sample);
  EXPECT(summary && summary->modes[0].inputs[size_t(VerticalInput::kNone)].spans == 0);
  EXPECT(summary && summary->transitions == 1);
  EXPECT(HoverVerticalInput(kHoverModeUp) == VerticalInput::kUp);
  EXPECT(HoverVerticalInput(kHoverModeDown) == VerticalInput::kDown);
  EXPECT(HoverVerticalInput(kHoverModeOverride | kHoverModeUp) == VerticalInput::kNone);
  EXPECT(FlightVerticalInput(-1.0f) == VerticalInput::kDown);
  EXPECT(FlightVerticalInput(0.0f) == VerticalInput::kNone);
  EXPECT(sizeof(FlightTelemetry) < 1024);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path image = IM2_IMAGE_FILE;
  GuestMemory memory;
  if (!std::filesystem::exists(image)) {
    std::printf("SKIP no guest image at %s (tools\\dump-xex-images.ps1 writes it)\n0 checks, 0 failures\n",
                image.string().c_str());
    return 0;
  }
  if (!memory.Map(image)) {
    std::printf("FAIL guest memory or image %s\n", image.string().c_str());
    return 1;
  }
  struct Group {
    const char* name;
    void (*run)(GuestMemory&);
  };
  const Group groups[] = {
      {"hover and flight step fingerprints match the image", TestImage},
      {"recompiled hover step commands its climb through the entity", TestCommandPath},
      {"recompiled hover climb at 30-240 FPS and 70-160 FPS", TestRisePerRate},
      {"recompiled hover stop, hold and up/hold/down transitions per rate", TestStopHoldAndTransitions},
      {"per-frame displacement is detected", TestDetectsPerFrameDisplacement},
      {"flight telemetry aggregation", [](GuestMemory&) { TestTelemetryAggregation(); }},
  };
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run(memory);
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
