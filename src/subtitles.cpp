#include "subtitles.h"

#include <atomic>
#include <cstdint>

#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>

#include "app_settings.h"

namespace iron_man_2 {
namespace {

std::atomic<bool> g_warned{false};
SubtitlePreferenceState g_state;

uint8_t* GuestByte(uint8_t* base, uint32_t address) {
  return rex::memory::GuestPtr<uint8_t*>(base, address);
}

bool PreferenceLoadMatches(const uint8_t* base) {
  static const bool matches = MatchesFingerprint(kSubtitlePreferenceFingerprint, [base](uint32_t address) {
    return rex::memory::load_and_swap<uint32_t>(const_cast<uint8_t*>(base) + address);
  });
  static std::atomic<bool> logged{false};
  if (matches && !logged.exchange(true)) {
#ifdef IM2_DEV_QOL_DIAGNOSTICS
    REXLOG_INFO("[DEBUG_SAULO][QoL] Subtitles preference hook installed");
#endif
  }
  if (!matches && !g_warned.exchange(true)) {
    REXLOG_WARN("Subtitles: the preference loader does not match this build; the game keeps its own value");
  }
  return matches;
}

}  // namespace

SubtitlePreferenceResult SubtitlesResolvePreference(SubtitlePreferenceState& state, bool launcher_value,
                                                    bool guest_value) {
  SubtitlePreferenceResult result;
  if (!state.initialised) {
    state.initialised = true;
    result.store_launcher_value = true;
    result.launcher_value = launcher_value;
    return result;
  }
  if (guest_value != launcher_value) {
    result.launcher_value = guest_value;
  }
  return result;
}

void LogSubtitlesState() { REXLOG_INFO("Subtitles: {}", Settings().subtitles.Get() ? "on" : "off"); }

}  // namespace iron_man_2

REX_EXTERN(__imp__sub_82308150);

REX_HOOK_RAW(sub_82308150) {
  if (!iron_man_2::PreferenceLoadMatches(base)) {
    __imp__sub_82308150(ctx, base);
    return;
  }
  const uint32_t player = ctx.r3.u32;
  __imp__sub_82308150(ctx, base);
  if (player == 0) {
    return;
  }
  uint8_t* const preference = iron_man_2::GuestByte(const_cast<uint8_t*>(base),
                                                    player + iron_man_2::kSubtitlePreferenceOffset);
  const bool guest_value = *preference != 0;
  const bool launcher_value = iron_man_2::Settings().subtitles.Get();
  const iron_man_2::SubtitlePreferenceResult result =
      iron_man_2::SubtitlesResolvePreference(iron_man_2::g_state, launcher_value, guest_value);
  if (result.store_launcher_value) {
    *preference = result.launcher_value ? 1 : 0;
    REXLOG_INFO("Subtitles: launcher preference {} applied", result.launcher_value ? "on" : "off");
  } else if (result.launcher_value != launcher_value) {
    (void)iron_man_2::Settings().subtitles.Set(result.launcher_value);
    REXLOG_INFO("Subtitles: in-game preference {} saved", result.launcher_value ? "on" : "off");
  }
}
