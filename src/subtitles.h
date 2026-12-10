#pragma once

#include <array>
#include <cstdint>

#include "frame_rate.h"

namespace iron_man_2 {

// sub_82308150 reads Preferences\ShowSubtitles into the movie/IGC player (byte 557 of the player object). The port
// applies its own preference after the first read and follows later in-game changes.
inline constexpr uint32_t kSubtitlePreferenceLoad = 0x82308150;
inline constexpr uint32_t kSubtitlePreferenceOffset = 557;
inline constexpr std::array<GuestWord, 12> kSubtitlePreferenceFingerprint = {{
    {0x82308150, 0x7D8802A6},  // mflr r12
    {0x82308154, 0x9181FFF8},  // stw r12,-8(r1)
    {0x82308158, 0xFBC1FFE8},  // std r30,-24(r1)
    {0x8230815C, 0xFBE1FFF0},  // std r31,-16(r1)
    {0x82308160, 0x9421FF70},  // stwu r1,-144(r1)
    {0x82308164, 0x7C7F1B78},  // mr r31,r3
    {0x82308168, 0x48000371},  // bl 0x823084D8
    {0x8230816C, 0x907F0234},  // stw r3,564(r31)
    {0x82308170, 0x4812C119},  // bl 0x82434288
    {0x82308174, 0x38800000},  // li r4,0
    {0x82308178, 0x38A00030},  // li r5,48
    {0x8230817C, 0x4812AC6D},  // bl 0x82432DE8
}};

struct SubtitlePreferenceState {
  bool initialised = false;
};

// First read: the launcher value replaces the guest's byte. Later reads: the guest value is kept and returned as the
// launcher value when it changed.
struct SubtitlePreferenceResult {
  bool store_launcher_value = false;
  bool launcher_value = false;
};

SubtitlePreferenceResult SubtitlesResolvePreference(SubtitlePreferenceState& state, bool launcher_value,
                                                    bool guest_value);

void LogSubtitlesState();

}  // namespace iron_man_2
