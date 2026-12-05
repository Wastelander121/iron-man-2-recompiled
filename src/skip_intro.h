#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "frame_rate.h"

namespace iron_man_2 {

inline constexpr std::string_view kSkipIntroSetting = "iron_man_2_skip_intro";

// The publisher and middleware logos of the boot sequence; every other movie plays.
inline constexpr std::array<std::string_view, 4> kBootLogoMovies = {"logo_SEGA", "logo_criware", "logo_havok",
                                                                    "logo_marvel"};

inline bool IsBootLogoMovie(std::string_view name) {
  return std::find(kBootLogoMovies.begin(), kBootLogoMovies.end(), name) != kBootLogoMovies.end();
}

// sub_82306688: the fullscreen movie's Play (r3 movie, r4 request with the name at +0, width at +4, height at +8).
// Returning false is the game's own "did not start" path, which the boot script answers like a finished movie.
inline constexpr uint32_t kMoviePlay = 0x82306688;
inline constexpr std::array<GuestWord, 10> kMoviePlayFingerprint = {{
    {0x82306688, 0x7D8802A6},  // mflr r12
    {0x82306690, 0x9421FBB0},  // stwu r1,-1104(r1)
    {0x82306694, 0x81640004},  // lwz r11,4(r4)
    {0x82306698, 0x7C7F1B78},  // mr r31,r3
    {0x8230669C, 0x7C972378},  // mr r23,r4
    {0x823066A8, 0x81640008},  // lwz r11,8(r4)
    {0x823069F0, 0x394BC96C},  // addi r10,r11,"logo_SEGA"
    {0x82306A2C, 0x394AC978},  // addi r10,r10,"logo_marvel"
    {0x82306A64, 0x394AC984},  // addi r10,r10,"logo_criware"
    {0x82306A9C, 0x394AC994},  // addi r10,r10,"logo_havok"
}};

// The request's movie name, empty when there is none or it is longer than any boot logo.
template <typename LoadWord, typename LoadByte>
std::string RequestedMovie(uint32_t request, LoadWord word, LoadByte byte) {
  constexpr uint32_t kLimit = 16;
  const uint32_t name = request ? word(request) : 0;
  std::string text;
  for (uint32_t i = 0; name && i < kLimit; ++i) {
    const char c = static_cast<char>(byte(name + i));
    if (!c) {
      return text;
    }
    text += c;
  }
  return {};
}

void LogSkipIntroState();

}  // namespace iron_man_2
