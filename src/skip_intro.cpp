#include "skip_intro.h"

#include <atomic>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/platform.h>
#include <rex/ppc.h>

REXCVAR_DEFINE_BOOL(iron_man_2_skip_intro, false, "Iron Man 2", "Skip the logo movies shown while the game starts");

namespace iron_man_2 {
namespace {

bool MoviePlayMatches(const uint8_t* base) {
  const bool matches = MatchesFingerprint(kMoviePlayFingerprint, [base](uint32_t address) {
    return rex::memory::load_and_swap<uint32_t>(base + address);
  });
  static std::atomic<bool> warned{false};
  if (!matches && !warned.exchange(true)) {
    REXLOG_WARN("Skip intro: the movie player does not match this build; every movie plays");
  }
  return matches;
}

// Generated code shifts the 4 KB-page physical window by a page where the host cannot map it directly.
const uint8_t* Host(const uint8_t* base, uint32_t address) {
#if REX_PLATFORM_WIN32
  return base + address + (address >= 0xE0000000u ? 0x1000u : 0u);
#else
  return base + address;
#endif
}

bool SkipMovie(const uint8_t* base, uint32_t request) {
  if (!REXCVAR_GET(iron_man_2_skip_intro)) {
    return false;
  }
  const std::string name = RequestedMovie(
      request, [base](uint32_t address) { return rex::memory::load_and_swap<uint32_t>(Host(base, address)); },
      [base](uint32_t address) { return *Host(base, address); });
  if (!IsBootLogoMovie(name) || !MoviePlayMatches(base)) {
    return false;
  }
  REXLOG_INFO("Skip intro: {} skipped", name);
  return true;
}

}  // namespace

void LogSkipIntroState() {
  REXLOG_INFO("Skip intro: {}", REXCVAR_GET(iron_man_2_skip_intro) ? "on (boot logo movies)" : "off");
}

}  // namespace iron_man_2

REX_EXTERN(__imp__sub_82306688);

REX_HOOK_RAW(sub_82306688) {
  if (iron_man_2::SkipMovie(base, ctx.r4.u32)) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_82306688(ctx, base);
}
