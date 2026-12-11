// Real recompiled functions (copied from generated/ at build time) on guest memory holding the real default.xex
// image: the D3D flip callback under the production frame-rate hook (src/frame_rate.cpp), the game's frame
// timer and its display aspect, projection and EDRAM rules. Only kernel calls, the MMIO bus and the timebase read
// are stand-ins.

#include "iron_man_2_pch.h"

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "settings_fixture.h"

#include "frame_rate.h"
#include "guest_fixture.h"
#include "ultrawide_diagnostics.h"

namespace {

struct MmioWrite {
  u32 address;
  u32 value;
};

std::vector<MmioWrite> g_mmio;
u64 g_timebase = 0;

void FixtureMmioStore(u8* base, u32 address, u32 value) {
  if (rex::ppc::IsMMIOBlockAddress(address)) {
    g_mmio.push_back({address, value});
    return;
  }
  *(volatile u32*)(base + address + REX_PHYS_HOST_OFFSET(address)) = __builtin_bswap32(value);
}

}  // namespace

#undef REX_MM_STORE_U32
#define REX_MM_STORE_U32(addr, val) FixtureMmioStore(base, (addr), (val))
#undef REX_GPU_STORE32
#define REX_GPU_STORE32(addr, val) g_mmio.push_back({static_cast<u32>(addr), static_cast<u32>(val)})

#include "__restgprlr_24.inc"
#include "__savegprlr_24.inc"
#include "sub_8241E0A0.inc"
#include "sub_823B5318.inc"
#include "sub_827D1380.inc"
#include "sub_822A1ED0.inc"
#include "sub_827CD9F0.inc"
#include "sub_822FA3E0.inc"
#include "sub_8229FD78.inc"
#include "__restgprlr_29.inc"
#include "__savegprlr_29.inc"
#include "sub_82416DD8.inc"

constexpr u64 kTimebase = 50'000'000;

REX_EXTERN(__imp__KeGetCurrentProcessType) {
  ctx.r3.u64 = 1;
}
REX_EXTERN(__imp__KfAcquireSpinLock) {
  ctx.r3.u64 = 0;
}
REX_EXTERN(__imp__KfReleaseSpinLock) {}
REX_EXTERN(__imp__KeQueryPerformanceFrequency) {
  ctx.r3.u64 = kTimebase;
}

// sub_824301C0 is the game's QueryPerformanceCounter: mftb into *r3.
REX_EXTERN(__imp__sub_824301C0) {
  REX_STORE_U64(ctx.r3.u32, g_timebase);
  ctx.r3.u64 = 1;
}
REX_EXTERN(sub_824301C0) {
  __imp__sub_824301C0(ctx, base);
}

// The D3D read-pointer poll's callees: the current thread id and the GPU-hang handler.
REX_EXTERN(__imp__sub_824348D0) {
  ctx.r3.u64 = 0;
}
REX_EXTERN(sub_824348D0) {
  __imp__sub_824348D0(ctx, base);
}
REX_EXTERN(__imp__sub_82421D20) {
  ctx.r3.u64 = 0;
}
REX_EXTERN(sub_82421D20) {
  __imp__sub_82421D20(ctx, base);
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

constexpr u32 kDevice = kHeap;
constexpr u32 kDeviceCell = kHeap + 0x8000;
constexpr u32 kRingState = kHeap + 0x8100;
constexpr u32 kDevicePointerSlot = 0x82000510;
constexpr u32 kFrontbufferRegister = 0x7FC86110;

// D3D device fields the flip callback reads and writes.
constexpr u32 kVblankCount = 16756;
constexpr u32 kLastDue = 16764;
constexpr u32 kSwapCount = 16772;
constexpr u32 kImmediateFlips = 16776;
constexpr u32 kQueue = 16780;
constexpr u32 kQueueRead = 16908;
constexpr u32 kQueueWrite = 16912;
constexpr u32 kRefreshRate = 21764;
constexpr u32 kRingPointer = 10900;

// The frame timer's state (sub_823B5318).
constexpr u32 kVariableTiming = 0x82879F17;
constexpr u32 kTimeScale = 0x8287AED0;
constexpr u32 kFrameTimeLimit = 0x8287AED4;
constexpr u32 kMeasuredFps = 0x8288D9F4;
constexpr u32 kTargetFps = 0x8288D9F8;
constexpr u32 kPreviousCounter = 0x82A45AB0;
constexpr u32 kRampFrames = 0x82A45AB8;
constexpr u32 kRampStep = 0x82A45ABC;
constexpr u32 kElapsedSeconds = 0x82A45AC0;
constexpr u32 kCounterFrequency = 0x82A45BD8;
constexpr u32 kCounterStart = 0x82A45BE0;

void SetFrameRate(int fps) {
  im2_test::SetFlag(kFrameRateSetting, std::to_string(fps));
}

// ---------------------------------------------------------------------------------------------------------------
// The flip callback

constexpr u32 kVblank = 1000;
constexpr u32 kFrontbuffer = 0x1FF3A000;
// The game's argument: its frontbuffer, PresentationInterval TWO and the tearing threshold of sub_8241E250.
constexpr u32 kGameArgument = kFrontbuffer | (2u << kFlipIntervalShift) | 0x5A;

struct Flip {
  u32 queued = 0;
  u32 address = 0;
  u32 due = 0;
  u32 last_due = 0;
  u32 immediate = 0;
  std::vector<MmioWrite> mmio;
};

void ResetDevice(GuestMemory& memory, u32 last_due) {
  std::memset(memory.base + kDevice, 0, 0x8000);
  memory.Store32(kDevicePointerSlot, kDeviceCell);
  memory.Store32(kDeviceCell, kDevice);
  memory.Store32(kDevice + kRingPointer, kRingState);
  memory.Store32(kDevice + kVblankCount, kVblank);
  memory.Store32(kDevice + kLastDue, last_due);
  memory.Store32(kDevice + kSwapCount, 5);
  memory.Store32(kDevice + kRefreshRate, 60);
}

Flip RunFlip(GuestMemory& memory, u32 argument, PPCContext* out = nullptr) {
  g_mmio.clear();
  PPCContext ctx = NewContext();
  ctx.r3.u64 = argument;
  sub_8241E0A0(ctx, memory.base);
  if (out) {
    *out = ctx;
  }
  Flip flip;
  flip.queued = memory.Load32(kDevice + kQueueWrite) - memory.Load32(kDevice + kQueueRead);
  flip.address = memory.Load32(kDevice + kQueue);
  flip.due = memory.Load32(kDevice + kQueue + 4);
  flip.last_due = memory.Load32(kDevice + kLastDue);
  flip.immediate = memory.Load32(kDevice + kImmediateFlips);
  flip.mmio = g_mmio;
  return flip;
}

void TestImage(GuestMemory& memory) {
  EXPECT(MatchesFingerprint(kFlipCallbackFingerprint, [&](u32 address) { return memory.Load32(address); }));
  // sub_8241E250: lis r11,-32190 / addi r6,r11,-8032 registers sub_8241E0A0, after rlwinm r11,r11,8,0,23 put the
  // interval in bits 8-11 of its argument.
  const u32 high = memory.Load32(0x8241E370);
  const u32 low = memory.Load32(0x8241E378);
  EXPECT(high == 0x3D608242 && low == 0x38CBE0A0);
  EXPECT(((high & 0xFFFF) << 16) + u32(int16_t(low & 0xFFFF)) == kFlipCallback);
  EXPECT(memory.Load32(0x8241E344) == 0x556B402E);
  // sub_822A0270: li r11,2 / stw r11,132(r31) is PresentationInterval TWO for the 30.0 target.
  EXPECT(memory.Load32(0x822A033C) == 0x39600002 && memory.Load32(0x822A0340) == 0x917F0084);
  EXPECT(memory.LoadFloat(kTargetFps) == 30.0f);
  EXPECT(memory.LoadFloat(kFrameTimeLimit) == 0.04f);
  EXPECT(memory.LoadFloat(kTimeScale) == 1.0f);
  EXPECT(memory.base[kVariableTiming] == 1);

  const std::string callback = [] {
    std::ifstream in(std::filesystem::path(IM2_FIXTURE_DIR) / "sub_8241E0A0.inc", std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }();
  EXPECT(callback.find("// rlwinm r29,r30,24,28,31") != std::string::npos);
  EXPECT(callback.find("__builtin_rotateleft64(ctx.r30.u32 | (ctx.r30.u64 << 32), 24) & 0xF;") != std::string::npos);
  EXPECT(callback.find("REX_GPU_STORE32(ctx.r11.u32 + 24848, ctx.r30.u32);") != std::string::npos);
}

// The hook comes from the iron_man_2_frame_rate archive, as in the game: it must replace the generated weak alias
// that the dispatcher registers, while an unhooked function's alias still resolves to its body.
void TestHookLink(GuestMemory&) {
  PPCFunc* volatile hooked = &sub_8241E0A0;
  PPCFunc* volatile original = &__imp__sub_8241E0A0;
  PPCFunc* volatile timer = &sub_823B5318;
  PPCFunc* volatile timer_body = &__imp__sub_823B5318;
  EXPECT(hooked != original);
  EXPECT(timer == timer_body);
  std::ifstream in(std::filesystem::path(IM2_REPO_ROOT) / "generated/default/iron_man_2_register.cpp", std::ios::binary);
  const std::string registrations((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  EXPECT(registrations.find("registrar->SetFunction(0x8241E0A0, sub_8241E0A0);") != std::string::npos);
  EXPECT(registrations.find("__imp__sub_8241E0A0") == std::string::npos);
}

void TestFlipCallback(GuestMemory& memory) {
  EXPECT(im2_test::HasFlag(kFrameRateSetting));
  EXPECT(im2_test::GetFlag(kFrameRateSetting) == "60");
  EXPECT(ConfiguredFrameRate() == kFrameRateDefault);

  // Default 60: one flip per guest vblank, queued for the vblank handler.
  ResetDevice(memory, kVblank);
  Flip flip = RunFlip(memory, kGameArgument);
  EXPECT(flip.queued == 1 && flip.address == kFrontbuffer && flip.due == kVblank + 1 && flip.mmio.empty());
  // Back-to-back frames keep one flip per vblank.
  flip = RunFlip(memory, kGameArgument);
  EXPECT(flip.queued == 2 && flip.last_due == kVblank + 2);

  // 30 keeps the game's own two vblanks per flip.
  SetFrameRate(kFrameRateOriginal);
  ResetDevice(memory, kVblank);
  flip = RunFlip(memory, kGameArgument);
  EXPECT(flip.queued == 1 && flip.address == kFrontbuffer && flip.due == kVblank + 2);
  EXPECT(flip.last_due == kVblank + 2 && flip.immediate == 0 && flip.mmio.empty());

  // Values that are not choices read as the default.
  for (const int invalid : {75, -1, 1000}) {
    SetFrameRate(invalid);
    ResetDevice(memory, kVblank);
    flip = RunFlip(memory, kGameArgument);
    EXPECT(flip.due == kVblank + 1 && flip.mmio.empty());
  }

  for (const int fps : {90, 120, 144, 165, 240}) {
    SetFrameRate(fps);
    ResetDevice(memory, kVblank);
    flip = RunFlip(memory, kGameArgument);
    EXPECT(flip.queued == 0 && flip.immediate == 1 && flip.last_due == kVblank);
    EXPECT(flip.mmio.size() == 1 && flip.mmio[0].address == kFrontbufferRegister &&
           flip.mmio[0].value == kFrontbuffer);
  }

  // The hook changes r3 only: the callee-saved state after it matches a direct call with the same argument.
  SetFrameRate(60);
  ResetDevice(memory, kVblank);
  PPCContext hooked;
  RunFlip(memory, kGameArgument, &hooked);
  SetFrameRate(30);
  ResetDevice(memory, kVblank);
  g_mmio.clear();
  PPCContext direct = NewContext();
  direct.r3.u64 = FlipArgumentFor(60, kGameArgument);
  __imp__sub_8241E0A0(direct, memory.base);
  EXPECT(memory.Load32(kDevice + kQueue + 4) == kVblank + 1);
  EXPECT(hooked.r1.u64 == direct.r1.u64 && hooked.lr == direct.lr);
  const PPCContext seeded = NewContext();
  for (const auto reg : kSaved) {
    EXPECT((hooked.*reg).u64 == (direct.*reg).u64);
    EXPECT((hooked.*reg).u64 == (seeded.*reg).u64);
  }
  SetFrameRate(kFrameRateDefault);
}

// ---------------------------------------------------------------------------------------------------------------
// The frame timer

void ResetTimer(GuestMemory& memory) {
  g_timebase = 1'000'000'000;
  memory.Store64(kCounterFrequency, kTimebase);
  memory.Store64(kCounterStart, g_timebase);
  memory.Store64(kPreviousCounter, g_timebase);
  memory.Store32(kRampFrames, 0);
  memory.StoreFloat(kTimeScale, 1.0f);
  memory.base[kVariableTiming] = 1;
}

// One main-loop iteration (sub_823B5788): the timer, then the update's step as every consumer computes it.
double TimerFrame(GuestMemory& memory, double seconds) {
  g_timebase += u64(std::llround(seconds * double(kTimebase)));
  PPCContext ctx = NewContext();
  sub_823B5318(ctx, memory.base);
  return double(memory.LoadFloat(kTimeScale) / memory.LoadFloat(kMeasuredFps));
}

double GameSpeed(GuestMemory& memory, double fps, double seconds) {
  ResetTimer(memory);
  double game = 0.0;
  const int frames = int(std::lround(fps * seconds));
  for (int i = 0; i < frames; ++i) {
    game += TimerFrame(memory, 1.0 / fps);
  }
  return game / (frames / fps);
}

void TestFrameTimer(GuestMemory& memory) {
  // The update runs on the measured frame time, so the game keeps real-time speed down to 25 FPS; below that the
  // 40 ms limit slows it to fps * 0.04.
  for (const double fps : {15.0, 20.0, 24.0, 30.0, 40.0, 50.0, 60.0, 90.0, 120.0, 144.0, 165.0, 240.0, 360.0, 500.0,
                           1000.0}) {
    const double speed = GameSpeed(memory, fps, 2.0);
    const double expected = std::min(1.0, fps * 0.04);
    EXPECT(std::abs(speed - expected) < 1e-3);
  }
  ResetTimer(memory);
  EXPECT(std::abs(TimerFrame(memory, 1.0 / 30.0) - 1.0 / 30.0) < 1e-6);
  EXPECT(std::abs(memory.LoadFloat(kMeasuredFps) - 30.0f) < 1e-3f);
  EXPECT(std::abs(TimerFrame(memory, 1.0 / 60.0) - 1.0 / 60.0) < 1e-6);
  EXPECT(std::abs(memory.LoadFloat(kElapsedSeconds) - 0.05f) < 1e-5f);

  // Effective rates far above the selectable ones (a light scene or a loading screen at 300 to 1000 FPS, with the
  // sub-millisecond intervals of log 036): the guest clock keeps real time and an animation of a given length
  // takes that long, at a steady rate and at a mix of rates.
  for (const double fps : {300.0, 400.0, 600.0, 682.5, 1000.0}) {
    EXPECT(std::abs(GameSpeed(memory, fps, 2.0) - 1.0) < 1e-3);
    for (const double length : {0.25, 1.0, 3.0}) {
      ResetTimer(memory);
      double game = 0.0;
      double real = 0.0;
      while (game < length) {
        game += TimerFrame(memory, 1.0 / fps);
        real += 1.0 / fps;
      }
      EXPECT(std::abs(real - length) < 2.0 / fps + 1e-6);
    }
  }
  ResetTimer(memory);
  {
    const double intervals[] = {0.00007, 0.00036, 0.0024, 0.0118, 1.0 / 406.6, 1.0 / 303.8, 0.0003, 0.0082};
    double game = 0.0;
    double real = 0.0;
    int frames = 0;
    while (game < 4.0) {
      const double seconds = intervals[frames++ % std::size(intervals)];
      game += TimerFrame(memory, seconds);
      real += seconds;
    }
    EXPECT(std::abs(real / game - 1.0) < 1e-3);
  }
  // A frame no longer than one counter tick gives a zero step instead of a runaway one.
  ResetTimer(memory);
  TimerFrame(memory, 1.0 / 60.0);
  const double zero_step = TimerFrame(memory, 0.0);
  EXPECT(std::isfinite(zero_step) && zero_step >= 0.0 && zero_step < 1e-6);
  EXPECT(std::abs(TimerFrame(memory, 1.0 / 60.0) - 1.0 / 60.0) < 1e-6);

  // Frame drops: whatever mix of intervals the frames take, game time equals real time (each above
  // 25 FPS), so a GPU that cannot hold the selected rate neither slows nor speeds the game.
  ResetTimer(memory);
  {
    double game = 0.0;
    double real = 0.0;
    const double intervals[] = {1.0 / 240.0, 1.0 / 240.0, 1.0 / 90.0, 1.0 / 30.0, 1.0 / 144.0, 0.0012, 0.0031,
                                1.0 / 60.0, 0.039, 1.0 / 165.0};
    for (int i = 0; i < 2000; ++i) {
      const double seconds = intervals[i % std::size(intervals)];
      game += TimerFrame(memory, seconds);
      real += seconds;
    }
    EXPECT(std::abs(game / real - 1.0) < 1e-3);
  }

  // A stall gives one 40 ms step and the next frame is back on its own time: no catch-up burst, the rest is lost.
  for (const double stall : {0.1, 0.25, 0.5}) {
    ResetTimer(memory);
    for (int i = 0; i < 30; ++i) {
      TimerFrame(memory, 1.0 / 60.0);
    }
    EXPECT(std::abs(TimerFrame(memory, 1.0 / 60.0 + stall) - 0.04) < 1e-6);
    EXPECT(std::abs(TimerFrame(memory, 1.0 / 60.0) - 1.0 / 60.0) < 1e-6);
    EXPECT(std::abs(TimerFrame(memory, 1.0 / 60.0) - 1.0 / 60.0) < 1e-6);
  }

  // The scripted time-scale ramp moves once per frame within [0, 1]; at 0 the update is paused and resumes after.
  ResetTimer(memory);
  memory.Store32(kRampFrames, 10);
  memory.StoreFloat(kRampStep, -0.125f);
  for (int i = 0; i < 10; ++i) {
    TimerFrame(memory, 1.0 / 60.0);
  }
  EXPECT(memory.LoadFloat(kTimeScale) == 0.0f && memory.Load32(kRampFrames) == 0);
  EXPECT(TimerFrame(memory, 1.0 / 60.0) == 0.0);
  memory.Store32(kRampFrames, 4);
  memory.StoreFloat(kRampStep, 0.5f);
  TimerFrame(memory, 1.0 / 60.0);
  EXPECT(memory.LoadFloat(kTimeScale) == 0.5f);
  for (int i = 0; i < 3; ++i) {
    TimerFrame(memory, 1.0 / 60.0);
  }
  EXPECT(memory.LoadFloat(kTimeScale) == 1.0f && memory.Load32(kRampFrames) == 0);
  EXPECT(std::abs(TimerFrame(memory, 1.0 / 60.0) - 1.0 / 60.0) < 1e-6);

  // With variable timing off (debug command 58 only) every frame is 1/30 s whatever its length.
  ResetTimer(memory);
  memory.base[kVariableTiming] = 0;
  for (const double seconds : {1.0 / 60.0, 1.0 / 30.0, 0.1}) {
    EXPECT(std::abs(TimerFrame(memory, seconds) - 1.0 / 30.0) < 1e-6);
  }
  memory.base[kVariableTiming] = 1;
}

// ---------------------------------------------------------------------------------------------------------------
// Display aspect, projection and EDRAM (evidence for True Ultrawide, which is not implemented)

constexpr u32 kDisplay = kHeap + 0x9000;
constexpr u32 kDisplayWidescreen = 400;
constexpr u32 kMatrix = kHeap + 0xA000;

bool PreservesSaved(const PPCContext& before, const PPCContext& after) {
  for (const auto reg : kSaved) {
    if ((before.*reg).u64 != (after.*reg).u64) {
      return false;
    }
  }
  return before.r1.u64 == after.r1.u64;
}

float InverseAspect(GuestMemory& memory, u32 widescreen) {
  memory.Store32(kDisplay + kDisplayWidescreen, widescreen);
  PPCContext ctx = NewContext();
  const PPCContext before = ctx;
  ctx.r3.u64 = kDisplay;
  sub_822A1ED0(ctx, memory.base);
  EXPECT(PreservesSaved(before, ctx));
  return float(ctx.f1.f64);
}

std::array<float, 16> Projection(GuestMemory& memory, float fov_y, float inverse_aspect, float near_z, float far_z) {
  PPCContext ctx = NewContext();
  const PPCContext before = ctx;
  ctx.r3.u64 = kMatrix;
  ctx.f1.f64 = fov_y;
  ctx.f2.f64 = inverse_aspect;
  ctx.f3.f64 = near_z;
  ctx.f4.f64 = far_z;
  sub_822FA3E0(ctx, memory.base);
  EXPECT(PreservesSaved(before, ctx) && ctx.lr == before.lr);
  std::array<float, 16> m{};
  for (u32 i = 0; i < 16; ++i) {
    m[i] = memory.LoadFloat(kMatrix + i * 4);
  }
  return m;
}

u32 EdramTiles(GuestMemory& memory, u32 width, u32 height, u32 format, u32 msaa) {
  PPCContext ctx = NewContext();
  ctx.r3.u64 = width;
  ctx.r4.u64 = height;
  ctx.r5.u64 = format;
  ctx.r6.u64 = msaa;
  sub_8229FD78(ctx, memory.base);
  return ctx.r3.u32;
}

void TestDisplayEvidence(GuestMemory& memory) {
  // sub_822A1ED0 (display vtable slot 30): the projection's height/width, 9/16 once sub_822A0270 picked 1280x720.
  EXPECT(memory.Load32(0x822A1ED0) == 0x81630190 && memory.Load32(0x822A1EE4) == 0xC02A007C &&
         memory.Load32(0x822A1EF0) == 0xC02BE788);
  EXPECT(InverseAspect(memory, 1) == 0.5625f);
  EXPECT(InverseAspect(memory, 0) == 0.75f);

  // Both gameplay projections pass that slot's result as f2 to sub_822FA3E0.
  EXPECT(memory.Load32(0x823BA6A4) == 0x80EB0078 && memory.Load32(0x823BA6CC) == 0x4BF3FD15);
  EXPECT(memory.Load32(0x82280540) == 0x816B0078 && memory.Load32(0x82280564) == 0x48079E7D);

  // sub_822FA3E0 is a left-handed perspective with a fixed vertical FOV: x scale = y scale * height/width, so a
  // smaller inverse aspect widens the view (hor+) and leaves the vertical extent alone.
  constexpr float kFov = 1.0f, kNear = 0.5f, kFar = 4000.0f;
  const auto native = Projection(memory, kFov, 0.5625f, kNear, kFar);
  const auto wide = Projection(memory, kFov, 9.0f / 21.0f, kNear, kFar);
  const float cot = 1.0f / std::tan(kFov * 0.5f);
  EXPECT(std::abs(native[5] - cot) < 1e-5f && native[5] == wide[5]);
  EXPECT(std::abs(native[0] - cot * 0.5625f) < 1e-5f);
  EXPECT(std::abs(wide[0] - cot * 9.0f / 21.0f) < 1e-5f);
  EXPECT(std::abs(native[10] - kFar / (kFar - kNear)) < 1e-5f && native[11] == 1.0f);
  EXPECT(std::abs(native[14] + kNear * kFar / (kFar - kNear)) < 1e-3f && native[15] == 0.0f);

  // sub_822A0270 sizes the display at 1280x720 (or 640x480) but creates the back buffer with literal 1280 and 720,
  // and places targets at fixed EDRAM tiles 720 and 1440; a wider canvas needs all of these moved.
  EXPECT(memory.Load32(0x822A02C4) == 0x39600500 && memory.Load32(0x822A0290) == 0x3B4002D0);
  EXPECT(memory.Load32(0x822A0518) == 0x388002D0 && memory.Load32(0x822A0520) == 0x38600500 &&
         memory.Load32(0x822A0524) == 0x481BFC45);
  EXPECT(memory.Load32(0x822A06C0) == 0x20750800);
  EXPECT(memory.Load32(0x822C4B60) == 0x38E002D0 && memory.Load32(0x822C4B74) == 0x4BFE0F8D);
  for (const u32 site : {0x8230AEFCu, 0x8230C5ECu, 0x8230C614u, 0x8230D168u}) {
    EXPECT(memory.Load32(site) == 0x38E005A0);
  }

  // sub_8229FD78 is the game's own EDRAM rule: 80x16-sample tiles, MSAA doubling, formats 21/32/37 at 64 bits.
  constexpr u32 kColour = 0x18280186, kDepth = 0x1A220197, kWide = 21;
  EXPECT(EdramTiles(memory, 1280, 720, kColour, 0) == 720 && EdramTiles(memory, 1280, 720, kDepth, 0) == 720);
  EXPECT(EdramTiles(memory, 640, 480, kColour, 0) == 240);
  EXPECT(EdramTiles(memory, 1280, 720, kColour, 1) == 1440 && EdramTiles(memory, 1280, 720, kColour, 2) == 2880);
  EXPECT(EdramTiles(memory, 1280, 720, kWide, 0) == 1440);
  // Colour plus depth at 720 lines: 4:3, 16:10 and 21:9 fit the 2048 tiles, 32:9 does not; at 21:9 the fixed
  // tile-720 and tile-1440 targets fall inside the wider colour and depth buffers.
  struct Canvas {
    u32 width, tiles;
    bool fits;
  };
  for (const Canvas c : {Canvas{960, 540, true}, {1152, 675, true}, {1280, 720, true}, {1680, 945, true},
                         {2560, 1440, false}}) {
    const u32 tiles = EdramTiles(memory, c.width, 720, kColour, 0);
    EXPECT(tiles == c.tiles);
    EXPECT((tiles * 2 <= 2048) == c.fits);
  }
  const u32 ultrawide = EdramTiles(memory, 1680, 720, kColour, 0);
  EXPECT(720 < ultrawide && 1440 < ultrawide * 2);
}

}  // namespace

// The functions the True Ultrawide diagnostics observe are this image's: the device setup creates the 1280 x 720 back
// buffer through sub_82460168 and its surfaces through sub_822A5B00, and sub_823093A0 sizes the 2D canvas from
// 1280.0 and 960.0.
void TestUltrawideDiagnostics(GuestMemory& memory) {
  const auto load = [&](u32 address) { return memory.Load32(address); };
  EXPECT(MatchesFingerprint(kBackBufferFingerprint, load));
  EXPECT(MatchesFingerprint(kRenderTargetFingerprint, load));
  EXPECT(MatchesFingerprint(kProjectionFingerprint, load));
  EXPECT(MatchesFingerprint(kCanvasFingerprint, load));
  EXPECT(!MatchesFingerprint(kProjectionFingerprint, [](u32) { return 0x60000000u; }));
  // sub_822A0270: li r4,720 / li r3,1280 / bl sub_82460168.
  EXPECT(memory.Load32(0x822A0518) == 0x388002D0 && memory.Load32(0x822A0520) == 0x38600500 &&
         memory.Load32(0x822A0524) == 0x481BFC45);
  // sub_823093A0 reads 1280.0 at +256 and 960.0 at +236 of 0x82141C60 and stores them at canvas +48 and +52.
  EXPECT(memory.LoadFloat(0x82141D60) == 1280.0f && memory.LoadFloat(0x82141D4C) == 960.0f);
  EXPECT(kCanvasSizeOffset == 48);
}

// Log 036: ThreadRender spun in sub_82416DD8, the guest wait on the GPU's read pointer, for the whole stop timeout. A
// wait whose pointer never advances keeps returning 1; the title's stop request has to end it.
constexpr u32 kPollDevice = kHeap + 0xA000;
constexpr u32 kPollObject = kHeap + 0xD000;
constexpr u32 kPollFence = kHeap + 0xD100;
constexpr u32 kPollThread = kHeap + 0xD200;
constexpr u32 kPollPcr = kHeap + 0xD300;

PPCContext PollContext(GuestMemory& memory, const std::atomic<bool>* stop) {
  std::memset(memory.base + kPollDevice, 0, 0x3000);
  memory.Store32(kPollObject, kPollDevice);
  memory.Store32(kPollObject + 8, 0);
  memory.Store32(kPollObject + 12, 100000);
  memory.Store32(kPollDevice + 10896, kPollFence);
  memory.Store32(kPollFence, 0);
  memory.Store32(kPollThread + 88, 100000);
  memory.Store32(kPollPcr + 256, kPollThread);
  PPCContext ctx = NewContext();
  ctx.r13.u64 = kPollPcr;
  ctx.stop_requested = stop;
  return ctx;
}

bool PollThrowsStop(GuestMemory& memory, PPCContext& ctx) {
  try {
    ctx.r3.u64 = kPollObject;
    sub_82416DD8(ctx, memory.base);
  } catch (const rex::ThreadStop&) {
    return true;
  }
  return false;
}

void TestGpuPollStop(GuestMemory& memory) {
  PPCFunc* volatile hooked = &sub_82416DD8;
  PPCFunc* volatile original = &__imp__sub_82416DD8;
  EXPECT(hooked != original);

  std::atomic<bool> stop{false};
  PPCContext ctx = PollContext(memory, &stop);
  for (int i = 0; i < 1000; ++i) {
    EXPECT(!PollThrowsStop(memory, ctx) && ctx.r3.u32 == 1);
  }
  memory.base[kPollDevice + 10941] = 2;
  EXPECT(!PollThrowsStop(memory, ctx) && ctx.r3.u32 == 0);
  memory.base[kPollDevice + 10941] = 0;

  // A stopped thread leaves the wait at its next poll, from the recompiled caller's loop; the unhooked body keeps
  // returning 1, which is the stall the log shows.
  const auto spin = [&](bool through_hook, int limit_ms) {
    PPCContext spinning = PollContext(memory, &stop);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
    uint64_t polls = 0;
    while (std::chrono::steady_clock::now() < deadline) {
      try {
        spinning.r3.u64 = kPollObject;
        (through_hook ? sub_82416DD8 : __imp__sub_82416DD8)(spinning, memory.base);
      } catch (const rex::ThreadStop&) {
        return std::pair<bool, uint64_t>{true, polls};
      }
      ++polls;
    }
    return std::pair<bool, uint64_t>{false, polls};
  };
  stop = false;
  std::thread stopper([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    stop = true;
  });
  const auto stopped = spin(true, 2000);
  stopper.join();
  EXPECT(stopped.first && stopped.second > 0);

  stop = true;
  const auto unhooked = spin(false, 200);
  EXPECT(!unhooked.first);
  stop = false;
}

// Log 039: the GPU hung (DEVICE_HUNG) while the ring and fence waits blocked between polls; that blocking was removed.
// At each call site of the poll, an unchanged word must cost a poll, never a sleep.
void TestGpuPollNeverBlocks(GuestMemory& memory) {
  std::atomic<bool> stop{false};
  for (const u32 return_address : {0x8241C604u, 0x8241CC40u, 0x8241D6B8u, 0x8241EEACu, 0x82422024u, 0x82422A34u}) {
    PPCContext ctx = PollContext(memory, &stop);
    memory.Store32(kPollObject + 20, 0x1234);
    const auto begin = std::chrono::steady_clock::now();
    bool waiting = true;
    for (int i = 0; i < 2000; ++i) {
      ctx.r3.u64 = kPollObject;
      ctx.lr = return_address;
      sub_82416DD8(ctx, memory.base);
      waiting = waiting && ctx.r3.u32 == 1;
    }
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    EXPECT(waiting && elapsed_ms < 250.0);
  }
  stop = true;
  PPCContext ctx = PollContext(memory, &stop);
  ctx.lr = 0x8241D6B8;
  EXPECT(PollThrowsStop(memory, ctx));
}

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
  const Group groups[] = {{"image fingerprints and generated flip callback", TestImage},
                          {"production hook replaces the generated weak alias", TestHookLink},
                          {"recompiled flip callback under the frame-rate hook", TestFlipCallback},
                          {"recompiled frame timer at 15-240 FPS, stalls and pause", TestFrameTimer},
                          {"recompiled D3D read-pointer wait ends on a stop request", TestGpuPollStop},
                          {"recompiled D3D GPU waits poll without blocking at every call site", TestGpuPollNeverBlocks},
                          {"recompiled display aspect, projection and EDRAM rule", TestDisplayEvidence},
                          {"True Ultrawide diagnostic hooks match the image", TestUltrawideDiagnostics}};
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
