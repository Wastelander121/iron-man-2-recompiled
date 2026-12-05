// Skip intro against the real recompiled movie functions (copied from generated/ at build time) on guest memory holding
// the real default.xex image: the production hook (src/skip_intro.cpp) on the fullscreen movie's Play, driven through
// the game's own movie manager and playMovie request. Only the engine objects those call into are stand-ins.

#include "iron_man_2_pch.h"

#include <cstdio>
#include <string>

#include <rex/cvar.h>

#include "guest_fixture.h"
#include "skip_intro.h"

#include "__restgprlr_18.inc"
#include "__restgprlr_29.inc"
#include "__savegprlr_18.inc"
#include "__savegprlr_29.inc"
#include "sub_82305518.inc"
#include "sub_82306688.inc"
#include "sub_82314350.inc"

namespace {

struct Calls {
  int audio_ready = 0;
  int log = 0;
  int create = 0;
  int destroy = 0;
  int pause_audio = 0;
  int restore_audio = 0;
  int other = 0;
  u32 destroyed = 0;
};

Calls g_calls;

constexpr u32 kManager = kHeap + 0x100;
constexpr u32 kManagerTable = kHeap + 0x180;
constexpr u32 kMovie = kHeap + 0x200;
constexpr u32 kMovieTable = kHeap + 0x280;
constexpr u32 kRequest = kHeap + 0x300;
constexpr u32 kListener = kHeap + 0x500;
constexpr u32 kGlobalTable = kHeap + 0x600;
constexpr u32 kAudioTable = kHeap + 0x880;
constexpr u32 kLog = kHeap + 0x900;
constexpr u32 kLogTable = kHeap + 0x980;

// The engine globals the movie functions reach through.
constexpr u32 kScriptGlobal = 0x82A592F0;
constexpr u32 kAudioGlobal = 0x82A5A920;
constexpr u32 kLogGlobal = 0x82A45AD0;
constexpr u32 kPlaybackState = 0x82A58830 + 96;
constexpr u32 kPlaybackByte = 0x82A58B10 + 9;

constexpr u32 kCreateFunction = 0x821A0010;
constexpr u32 kDestroyFunction = 0x821A0020;
constexpr u32 kScriptFunction = 0x821A0030;
constexpr u32 kAudioReadyFunction = 0x821A0040;
constexpr u32 kLogFunction = 0x821A0050;

constexpr u32 kRequestSucceeded = 0x40000000;

}  // namespace

#define IM2_OTHER_CALLEE(name) \
  REX_EXTERN(name) {           \
    ++g_calls.other;           \
    ctx.r3.u64 = 0;            \
  }

IM2_OTHER_CALLEE(sub_821A0788)
IM2_OTHER_CALLEE(sub_822DA8E8)
IM2_OTHER_CALLEE(sub_822E4728)
IM2_OTHER_CALLEE(sub_822E48E8)
IM2_OTHER_CALLEE(sub_822E5CA8)
IM2_OTHER_CALLEE(sub_82305808)
IM2_OTHER_CALLEE(sub_823071F8)
IM2_OTHER_CALLEE(sub_82307260)
IM2_OTHER_CALLEE(sub_82308150)
IM2_OTHER_CALLEE(sub_823121E8)
IM2_OTHER_CALLEE(sub_823144E8)
IM2_OTHER_CALLEE(sub_8231D4A8)
IM2_OTHER_CALLEE(sub_8231D728)
IM2_OTHER_CALLEE(sub_823A6248)
IM2_OTHER_CALLEE(sub_825AB178)
IM2_OTHER_CALLEE(sub_8273B1C8)
IM2_OTHER_CALLEE(sub_8273BD10)
IM2_OTHER_CALLEE(sub_8273BEA0)
IM2_OTHER_CALLEE(sub_8273BF88)
IM2_OTHER_CALLEE(sub_8273BFC8)
IM2_OTHER_CALLEE(sub_8273C0C0)
IM2_OTHER_CALLEE(sub_8273C190)
IM2_OTHER_CALLEE(sub_8273C250)
IM2_OTHER_CALLEE(sub_8273CF20)
IM2_OTHER_CALLEE(sub_8273DFF0)
IM2_OTHER_CALLEE(sub_8273E018)
IM2_OTHER_CALLEE(sub_8273E048)

// memset
REX_EXTERN(sub_8242FB50) {
  std::memset(base + ctx.r3.u32, int(ctx.r4.u32), ctx.r5.u32);
}
// The movie manager singleton.
REX_EXTERN(sub_82308750) {
  ctx.r3.u64 = kManager;
}
REX_EXTERN(sub_82305380) {
  ++g_calls.pause_audio;
}
REX_EXTERN(sub_82305458) {
  ++g_calls.restore_audio;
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

void CreateMovie(PPCContext& ctx, u8*) {
  ++g_calls.create;
  ctx.r3.u64 = kMovie;
}
void DestroyMovie(PPCContext& ctx, u8*) {
  ++g_calls.destroy;
  g_calls.destroyed = ctx.r4.u32;
}
void ScriptEvent(PPCContext&, u8*) {}
void AudioReady(PPCContext& ctx, u8*) {
  ++g_calls.audio_ready;
  ctx.r3.u64 = 0;
}
void Log(PPCContext&, u8*) {
  ++g_calls.log;
}

void ResetWorld(GuestMemory& memory, const std::string& movie, u32 width, u32 height) {
  std::memset(memory.base + kHeap, 0, 0x1000);
  g_calls = {};
  memory.Store32(kManager, kManagerTable);
  memory.Store32(kManagerTable + 0, kCreateFunction);
  memory.Store32(kManagerTable + 4, kDestroyFunction);
  memory.Store32(kMovie, kMovieTable);
  memory.Store32(kMovieTable + 0, kMoviePlay);
  memory.Store32(kRequest + 8, width);
  memory.Store32(kRequest + 12, height);
  std::memcpy(memory.base + kRequest + 16, movie.c_str(), movie.size() + 1);
  memory.Store32(kScriptGlobal, kGlobalTable);
  memory.Store32(kGlobalTable + 212, kScriptFunction);
  memory.Store32(kAudioTable + 8, kAudioReadyFunction);
  memory.Store32(kAudioGlobal, kAudioTable);
  memory.Store32(kLogGlobal, kLog);
  memory.Store32(kLog, kLogTable);
  memory.Store32(kLogTable, kLogFunction);
  memory.Store32(kPlaybackState, 0);
  memory.base[kPlaybackByte] = 0xAB;
}

struct Request {
  u32 result = 0;
  u32 flags = 0;
  u32 state = 0;
  u8 byte = 0;
  bool preserved = true;
};

// The playMovie request: sub_82314350 builds the movie parameters, asks the manager (sub_82305518) to play them and
// the manager calls the movie's Play through its table.
Request PlayMovie(GuestMemory& memory) {
  PPCContext ctx = NewContext();
  const PPCContext before = ctx;
  ctx.r3.u64 = kRequest;
  ctx.r4.u64 = kListener;
  sub_82314350(ctx, memory.base);
  Request request;
  request.result = ctx.r3.u32;
  request.flags = memory.Load32(kRequest + 272);
  request.state = memory.Load32(kPlaybackState);
  request.byte = memory.base[kPlaybackByte];
  for (const auto reg : kSaved) {
    request.preserved = request.preserved && (ctx.*reg).u64 == (before.*reg).u64;
  }
  request.preserved = request.preserved && ctx.r1.u64 == before.r1.u64;
  return request;
}

void SetSkipIntro(bool on) {
  rex::cvar::SetFlagByName(kSkipIntroSetting, on ? "true" : "false");
}

void TestOffRunsTheGamesPlay(GuestMemory& memory) {
  SetSkipIntro(false);
  for (const std::string_view movie : kBootLogoMovies) {
    ResetWorld(memory, std::string(movie), 1280, 720);
    const Request request = PlayMovie(memory);
    EXPECT(g_calls.audio_ready == 1);
    EXPECT(g_calls.create == 1 && g_calls.pause_audio == 1);
    EXPECT(request.result == 1 && request.preserved);
  }
}

void TestOnSkipsTheBootLogos(GuestMemory& memory) {
  SetSkipIntro(true);
  for (const std::string_view movie : kBootLogoMovies) {
    ResetWorld(memory, std::string(movie), 1280, 720);
    const Request request = PlayMovie(memory);
    // The game's Play never runs; its manager takes the same path as a movie that did not start.
    EXPECT(g_calls.audio_ready == 0 && g_calls.log == 0 && g_calls.other == 1);
    EXPECT(g_calls.create == 1 && g_calls.destroy == 1 && g_calls.destroyed == kMovie);
    EXPECT(g_calls.pause_audio == 1 && g_calls.restore_audio == 1);
    EXPECT(memory.Load32(kManager + 8) == 0);
    EXPECT(request.result == 1 && (request.flags & kRequestSucceeded) == 0);
    EXPECT(request.state == 1 && request.byte == 0);
    EXPECT(request.preserved);
  }
}

void TestOnKeepsEveryOtherMovie(GuestMemory& memory) {
  SetSkipIntro(true);
  for (const char* movie : {"FrontEnd", "AttractMode", "FMV_IMC_7E", "Credits", "logo_Marvel", "logo_comiccon",
                            "logo_SEGAx", "logo_SEG", "", "logo_criware_and_longer_than_any_logo"}) {
    ResetWorld(memory, movie, 1280, 720);
    PlayMovie(memory);
    EXPECT(g_calls.audio_ready == 1);
  }
}

void TestUnknownImageIsLeftAlone(GuestMemory& memory) {
  SetSkipIntro(true);
  for (const GuestWord& word : kMoviePlayFingerprint) {
    EXPECT(memory.Load32(word.address) == word.value);
  }
  const GuestWord changed = kMoviePlayFingerprint.back();
  memory.Store32(changed.address, changed.value ^ 1);
  ResetWorld(memory, "logo_SEGA", 1280, 720);
  PlayMovie(memory);
  EXPECT(g_calls.audio_ready == 1);
  memory.Store32(changed.address, changed.value);
}

void TestNames(GuestMemory& memory) {
  const auto word = [&memory](u32 address) { return memory.Load32(address); };
  const auto byte = [&memory](u32 address) { return memory.base[address]; };
  ResetWorld(memory, "logo_havok", 1280, 720);
  memory.Store32(kListener, kRequest + 16);
  EXPECT(RequestedMovie(kListener, word, byte) == "logo_havok");
  memory.Store32(kListener, 0);
  EXPECT(RequestedMovie(kListener, word, byte).empty());
  EXPECT(RequestedMovie(0, word, byte).empty());
  EXPECT(IsBootLogoMovie("logo_marvel") && !IsBootLogoMovie("logo_Marvel") && !IsBootLogoMovie("FrontEnd"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path image = IM2_IMAGE_FILE;
  GuestMemory memory;
  if (!memory.Map(image)) {
    std::printf("FAIL guest memory or image %s (tools\\dump-xex-images.ps1 writes it)\n", image.string().c_str());
    return 1;
  }
  memory.SetFunction(kCreateFunction, CreateMovie);
  memory.SetFunction(kDestroyFunction, DestroyMovie);
  memory.SetFunction(kScriptFunction, ScriptEvent);
  memory.SetFunction(kAudioReadyFunction, AudioReady);
  memory.SetFunction(kLogFunction, Log);
  // The movie table holds the guest address of Play; this is the symbol the game's own registration binds to it.
  memory.SetFunction(kMoviePlay, sub_82306688);

  LogSkipIntroState();
  EXPECT(rex::cvar::GetFlagByName(kSkipIntroSetting) == "false");
  TestOffRunsTheGamesPlay(memory);
  TestOnSkipsTheBootLogos(memory);
  TestOnKeepsEveryOtherMovie(memory);
  TestUnknownImageIsLeftAlone(memory);
  TestNames(memory);
  SetSkipIntro(false);
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
