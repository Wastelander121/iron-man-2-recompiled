#include "skip_intro.h"
#include "app_settings.h"

#include <atomic>

#include <rex/ppc/hook.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/platform.h>
#include <rex/ppc/context.h>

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

const uint8_t* Host(const uint8_t* base, uint32_t address) {
  return rex::memory::GuestPtr<const uint8_t*>(const_cast<uint8_t*>(base), address);
}

bool SkipMovie(const uint8_t* base, uint32_t request) {
  if (!Settings().skip_intro.Get()) {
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
  REXLOG_INFO("Skip intro: {}", Settings().skip_intro.Get() ? "on (boot logo movies)" : "off");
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
