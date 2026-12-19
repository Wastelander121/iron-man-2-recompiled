#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "frame_rate.h"

namespace rex::filesystem {
class IFileSystem;
}

namespace iron_man_2 {

// Exit Game in the title and pause menus is a Lua overlay over the game's own menus. The six-language label lives in
// localization/qol/strings.tsv and src/localization/qol_text.h.
struct GameplayQoLStrings {
  std::string exit_game;
};

GameplayQoLStrings GameplayQoLStringsFor(std::string_view language);

// Lua's Entity:postEvent binding (sub_82229538) receives the event name as its second argument. Each Exit Game row
// posts one of these dedicated names when its Fire action runs, so the hook sees the real selection of that row.
inline constexpr std::string_view kExitGameTitleEvent = "QoLExitGameTitle";
inline constexpr std::string_view kExitGamePauseEvent = "QoLExitGamePause";
inline constexpr std::string_view kExitGameHeadquartersEvent = "QoLExitGameHeadquarters";

inline constexpr std::array<GuestWord, 12> kEntityPostEventFingerprint = {{
    {0x82229538, 0x7D8802A6},  // mflr r12
    {0x8222953C, 0x9181FFF8},  // stw r12,-8(r1)
    {0x82229540, 0xFBC1FFE8},  // std r30,-24(r1)
    {0x82229544, 0xFBE1FFF0},  // std r31,-16(r1)
    {0x82229548, 0x9421FE70},  // stwu r1,-400(r1)
    {0x8222954C, 0x8163000C},  // lwz r11,12(r3)
    {0x82229550, 0x7C7F1B78},  // mr r31,r3
    {0x82229554, 0x81430008},  // lwz r10,8(r3)
    {0x82229558, 0x7D2B5050},  // subf r9,r11,r10
    {0x8222955C, 0x55280038},  // rlwinm r8,r9,0,0,28
    {0x82229560, 0x2F080010},  // cmpwi cr6,r8,16
    {0x82229564, 0x4198028C},  // blt cr6,0x822297f0
}};

enum class GameplayQoLMenu {
  kNone,
  kTitle,
  kPause,
  kHeadquarters,
};

// The menu whose Exit Game row posts `event_name`, or kNone.
GameplayQoLMenu GameplayQoLExitEventMenu(std::string_view event_name);

// One host shutdown request per process. The default request uses the runtime lifecycle; tests replace it.
using GameplayQoLHostExit = void (*)();

// Handles the real selection action of an Exit Game row. Returns true when the event belongs to one of the three
// rows, in which case the native hook consumes it and never reaches the generic event dispatch. The host request is
// made only when the hook fingerprint matched and the overlay is active.
bool GameplayQoLHandleSelection(std::string_view event_name, bool hook_verified);

// Reads a string argument from a Lua 5.1 C call (`state` is the lua_State, argument 0 is the first one).
bool GameplayQoLReadStringArgument(const uint8_t* base, uint32_t state, int argument, std::string_view* value);

// The first Exit Game request wins; later requests from the same process are ignored.
bool ReserveGameplayQoLExitRequest();

// Host exit request from the overlay's direct Exit Game action. The runtime stops the title.
void RequestGameplayQoLExit();

// Test seam: sets the overlay state and the host handler, and clears the one-shot request.
void ConfigureGameplayQoLExitForTest(bool active, GameplayQoLHostExit host_exit);

struct GameplayQoLLuaGrowth {
  size_t final_pause = 0;
  size_t front_end = 0;
  // True when the Mark V XF start-up check was rewritten (see mark_v_xf.h). A missing check never stops the menus.
  bool mark_v_xf = false;
  // True when the Mark 5 suitcase suit's five selection blocks were lifted (see mark_5_suitcase.h).
  bool mark_5_suitcase = false;
};

// The Lua bundle with the two menus extended, Mark V XF unlocked and the Mark 5 suitcase suit selectable. `error` names the missing anchor when the build differs.
std::string BuildGameplayQoLLua(std::string_view lua, const GameplayQoLStrings& strings, std::string& error,
                                GameplayQoLLuaGrowth* growth = nullptr);

struct GameplayQoLPackage {
  std::vector<uint8_t> package;
  size_t compressed = 0;
  size_t capacity = 0;
  bool mark_v_xf = false;
  bool mark_5_suitcase = false;
  std::string error;
};

// Rewrites the Lua resource and its script directory inside DVD_CoreGameCode_ReleaseFinal.pkg in place.
GameplayQoLPackage PatchCoreGameCodePackage(std::span<const uint8_t> package, std::string_view language);

struct GameplayQoLLink {
  bool active = false;
  std::string summary;
};

// Reads the installed core package, prepares the patched copy in cache_dir and links the game's device path to it.
// The installed game, saves and profiles are never written.
GameplayQoLLink LinkGameplayQoLPackage(rex::filesystem::IFileSystem& file_system, const std::filesystem::path& cache_dir,
                                       std::string_view language);

// True only after the package was validated, linked and resolved through the VFS.
bool GameplayQoLExitActive();

}  // namespace iron_man_2
