// Gameplay quality of life: subtitles preference, the Exit Game Lua overlay and the host exit channel, headless.

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "frame_rate.h"
#include "gameplay_qol.h"
#include "lifecycle.h"
#include "localization/qol_text.h"
#include "mark_5_suitcase.h"
#include "mark_v_xf.h"
#include "session_lifecycle.h"
#include "settings_fixture.h"
#include "subtitles.h"
#include "test_isolation.h"
#include "updater/third_party/miniz/miniz.h"

#include <rex/ppc/recompiled_code.h>

// The test links the production hooks without the generated title module.
REX_EXTERN(__imp__sub_82308150) {}
REX_EXTERN(__imp__sub_82229538) {}

namespace {

int g_failures = 0;
int g_checks = 0;
int g_host_exit_calls = 0;

void FakeHostExit() { ++g_host_exit_calls; }

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

std::string SyntheticBundle() {
  std::string text = "header\r\n";
  text.append("\0\0\0\4\0\0\0\4\0\0\0\0\0\0\0\0", 16);
  text +=
      "local FinalPauseMenu = { }; FinalPauseMenu.__index = FinalPauseMenu\r\n"
      "function FinalPauseMenu:OnFinalPauseMenu_MainMenuEnter( event )\r\n"
      "\tself.pauseMenu:findChild(\"Tab_6\").properties.Color = _G.UI_OFF\r\n"
      "\tself.mainPauseMenu.self:selectItemByNumber(0)\r\n"
      "\t_G.MenuManager.self:addMenu(self.mainPauseMenu,\"PauseMenus\")\r\n"
      "\tself:showPauseMenu()\r\n"
      "end\r\n"
      "function FinalPauseMenu:OnFinalPauseMenu_InGameMainEnter( event )\r\n"
      "\tself.mainInGamePauseMenuButton[6].self:setButtonText(\"x\")\r\n"
      "\tself.mainInGamePauseMenu.self:selectItemByNumber(0)\r\n"
      "\t_G.MenuManager.self:addMenu(self.mainInGamePauseMenu,\"PauseMenus\")\r\n"
      "\tself:showPauseMenu()\r\n"
      "end\r\n"
      "function FinalPauseMenu:showPauseMenu( b )\r\n"
      "\tif self.pauseMenu.isValid == true then\r\n"
      "\t\tself.pauseMenu.properties.Color = _G.UI_OFF\r\n"
      "\tend\r\n"
      "end\r\n"
      "function FinalPauseMenu:OnHQUnlockAll( event )\r\n"
      "\t_G.HQUnlockAll = true\r\n"
      "\t_G._print(\"Everything Unlocked\")\r\n"
      "end\r\n"
      "\r\n\r\n\nreturn FinalPauseMenu\r\n"
      "Script\\Game\\UI\\Menus\\FinalPauseMenu.lua";
  text.push_back('\0');
  text.append("\0\0\0\4\0\0\0\4\0\0\0\0\0\0\0\0", 16);
  text +=
      "local FrontEndMenu = { }; FrontEndMenu.__index = FrontEndMenu\n\r\n"
      "function FrontEndMenu:OnFrontEndMenu_FrontEndMenuEnter( event )\r\n"
      "\tif _G.HQShowTitleScreen == false then\r\n"
      "\t\tself.__entity:postEvent(\"GoFrontEndMenu3\")\r\n"
      "\t\treturn\r\n"
      "\tend\r\n"
      "\tlocal buttons = 2\r\n"
      "\t\tself.frontEndMenuButton[1].self:setButtonText(stringTable.lookup(\"sUI_PAUSE_CAMPAIGN\"))\r\n"
      "\t\tself.frontEndMenuButton[2].self:setButtonText(stringTable.lookup(\"sUI_PAUSE_OPTIONS\"))\r\n"
      "end\r\n"
      "function FrontEndMenu:OnFrontEndMenu_GotoHQEnter( event )\r\n"
      "\tself.frontEndUI.properties.Color = _G.UI_OFF\r\n"
      "\t_G.director:postEvent(\"StartHQMainMenu\")\r\n"
      "end\r\n"
      "\nreturn FrontEndMenu\r\n"
      "Script\\Game\\UI\\Menus\\FrontEndMenu.lua";
  text.push_back('\0');
  return text;
}

void TestSubtitlesDefaultOn() {
  im2_test::ResetFlag("iron_man_2.subtitles");
  CHECK(im2_test::HasFlag("iron_man_2.subtitles"));
  CHECK(im2_test::GetFlag("iron_man_2.subtitles") == "true");
}

void TestSubtitlesPersistence() {
  CHECK(im2_test::SetFlag("iron_man_2.subtitles", "false"));
  CHECK(im2_test::GetFlag("iron_man_2.subtitles") == "false");
  CHECK(im2_test::SetFlag("iron_man_2.subtitles", "true"));
  CHECK(im2_test::GetFlag("iron_man_2.subtitles") == "true");
}

void TestExistingSettingsDefaultOn() {
  iron_man_2::test_isolation::TestSandbox sandbox;
  const std::filesystem::path dir = sandbox.NewDir("im2_qol_settings");
  const std::filesystem::path file = dir / "settings.toml";
  CHECK(sandbox.Write(file, "iron_man_2.language = \"en\"\n"));
  im2_test::ResetFlag("iron_man_2_subtitles");
  CHECK(im2_test::LoadFile(file));
  CHECK(im2_test::GetFlag("iron_man_2_subtitles") == "true");
}

void TestSubtitlesPreference() {
  iron_man_2::SubtitlePreferenceState state;
  auto first = iron_man_2::SubtitlesResolvePreference(state, true, false);
  CHECK(first.store_launcher_value);
  CHECK(first.launcher_value);
  auto second = iron_man_2::SubtitlesResolvePreference(state, true, false);
  CHECK(!second.store_launcher_value);
  CHECK(!second.launcher_value);
  auto third = iron_man_2::SubtitlesResolvePreference(state, false, true);
  CHECK(!third.store_launcher_value);
  CHECK(third.launcher_value);
}

void TestLuaPatch() {
  std::string error;
  const std::string patched = iron_man_2::BuildGameplayQoLLua(
      SyntheticBundle(), iron_man_2::GameplayQoLStringsFor("pt-BR"), error);
  if (patched.empty()) std::printf("  synthetic patch error: %s\n", error.c_str());
  CHECK(!patched.empty());
  CHECK(error.empty());
  for (const char* text : {"local buttons = 3", "frontEndMenuButton[3]", "QoLAddExitGameToInGamePauseMenu",
                           "QoLAddExitGameToHQPauseMenu", "Sair do jogo",
                           "setButtonEvent(\"Fire\",\"QoLExitGameTitle\",self.frontEndMenuButton[3])",
                           "setButtonEvent(\"Fire\", \"QoLExitGamePause\", self.qolExitInGameButton)",
                           "setButtonEvent(\"Fire\", \"QoLExitGameHeadquarters\", self.qolHQExitButton)"}) {
    CHECK(patched.find(text) != std::string::npos);
  }
  for (const char* removed : {"QoLExitGameConfirm", "QoLExitCancel", "QoLExitConfirm", "QoLExitGameMain",
                              "QoLExitGameGameplay", "sUI_GLOBAL_BUTTONS_NO", "sUI_GLOBAL_BUTTONS_YES",
                              "Tem certeza", "O progresso", "__IM2_QOL_EXIT__", "_G._clamp", "qolDirectHQ",
                              "Exit Game selected from", "QoLLog"}) {
    CHECK(patched.find(removed) == std::string::npos);
  }
  CHECK(patched.find("function FinalPauseMenu:OnHQUnlockAll( event )\r\n\t_G.HQUnlockAll = true") !=
        std::string::npos);
  CHECK(patched.find("self.__entity:postEvent(\"GoFrontEndMenu3\")") != std::string::npos);
  CHECK(patched.find("local buttons = 3") < patched.find("return FrontEndMenu"));
}

void TestLuaPatchMissingAnchor() {
  std::string error;
  std::string broken = SyntheticBundle();
  broken.replace(broken.find("local buttons = 2"), 17, "local buttons = 4");
  const std::string patched =
      iron_man_2::BuildGameplayQoLLua(broken, iron_man_2::GameplayQoLStringsFor("en"), error);
  CHECK(patched.empty());
  CHECK(!error.empty());
}

// A stand-in for the HQFrontEndMenuFlow record: the start-up DLC check that sets WalmartSuitUnlocked.
std::string SyntheticMarkVXFRecord() {
  std::string text;
  text.append("\0\0\0\4\0\0\0\4\0\0\0\0\0\0\0\0", 16);
  text +=
      "local HQFrontEndMenuFlow = { }; HQFrontEndMenuFlow.__index = HQFrontEndMenuFlow\r\n"
      "function HQFrontEndMenuFlow:OnHQFrontEndMenuFlow_WalmartSuitCheckEnter( event )\r\n"
      "\tlocal port = inputDevice.getLockedController()\r\n"
      "\tif -1 ~= port then\r\n"
      "\t\tlocal result = platformFeatures.isWalMartSuitUnlocked( port )\r\n"
      "\t\tlocal tree = debugTool.getGameplayParametersRegTree()\r\n"
      "\t\ttree:getChild( \"WalmartSuitUnlocked\" ):setValue( result == 0 )\r\n"
      "\t\tif result == -2 then\r\n"
      "\t\t\t_G.MenuManager.self:createButtonPopUp( \"\", \"s360_LOAD_DLC_CORRUPT\", {} )\r\n"
      "\t\t\treturn\r\n"
      "\t\tend\r\n"
      "\tend\r\n"
      "\t\r\n"
      "\t_G.director:postEvent( \"WalmartSuitCheckDone\" )\r\n"
      "end\r\n"
      "\r\n"
      "function HQFrontEndMenuFlow:OnHQFrontEndMenuFlow_Other( event )\r\n"
      "end\r\n"
      "\r\nreturn HQFrontEndMenuFlow\r\n"
      "Script\\Game\\UI\\Menus\\HQFrontEnd\\HQFrontEndMenuFlow.lua";
  text.push_back('\0');
  return text;
}

void TestMarkVXF() {
  using iron_man_2::MarkVXFResult;
  const std::string original = SyntheticMarkVXFRecord();
  std::string text = original;
  CHECK(iron_man_2::UnlockMarkVXF(text) == MarkVXFResult::kUnlocked);
  CHECK(text.size() == original.size());
  CHECK(text.find("isWalMartSuitUnlocked") == std::string::npos);
  CHECK(text.find("s360_LOAD_DLC_CORRUPT") == std::string::npos);
  CHECK(text.find(iron_man_2::kMarkVXFUnlockLine) != std::string::npos);
  CHECK(text.find(iron_man_2::kMarkVXFDoneLine) != std::string::npos);
  CHECK(text.find("function HQFrontEndMenuFlow:OnHQFrontEndMenuFlow_Other( event )") ==
        original.find("function HQFrontEndMenuFlow:OnHQFrontEndMenuFlow_Other( event )"));
  CHECK(text.substr(text.size() - 48) == original.substr(original.size() - 48));
  const std::string once = text;
  CHECK(iron_man_2::UnlockMarkVXF(text) == MarkVXFResult::kAlreadyUnlocked);
  CHECK(text == once);

  std::string other = original;
  other.replace(other.find("isWalMartSuitUnlocked"), 21, "isSomethingElseLocked");
  const std::string other_before = other;
  CHECK(iron_man_2::UnlockMarkVXF(other) == MarkVXFResult::kMissing);
  CHECK(other == other_before);

  std::string error;
  iron_man_2::GameplayQoLLuaGrowth growth;
  const std::string bundle = SyntheticBundle() + original;
  const std::string patched =
      iron_man_2::BuildGameplayQoLLua(bundle, iron_man_2::GameplayQoLStringsFor("en"), error, &growth);
  CHECK(!patched.empty());
  CHECK(growth.mark_v_xf);
  CHECK(patched.find(iron_man_2::kMarkVXFUnlockLine) != std::string::npos);
  CHECK(patched.find("isWalMartSuitUnlocked") == std::string::npos);
  CHECK(patched.size() == bundle.size() + growth.final_pause + growth.front_end);

  // A bundle without the check keeps the Exit Game rows.
  iron_man_2::GameplayQoLLuaGrowth plain;
  CHECK(!iron_man_2::BuildGameplayQoLLua(SyntheticBundle(), iron_man_2::GameplayQoLStringsFor("en"), error, &plain)
             .empty());
  CHECK(!plain.mark_v_xf);
}

// A stand-in for the HQMenu record: the five places that keep the Mark 5 suitcase suit out of selection.
std::string SyntheticMark5SuitcaseRecord() {
  std::string text;
  text.append("\0\0\0\4\0\0\0\4\0\0\0\0\0\0\0\0", 16);
  const std::string step =
      "\tif (self.suitNames[self.suitSelectionBookMark + self.currentSuit] ) == \"M5IronManMark5\" then\r\n"
      "\t\tself.currentSuit = self.currentSuit + 1\r\n"
      "\tend\r\n";
  text +=
      "local HQMenu = { }; HQMenu.__index = HQMenu\r\n"
      "function HQMenu:isSuitUnlocked( suit )\r\n"
      "\tif suit == \"IronManMark4\" then\r\n"
      "\t\treturn true\r\n"
      "\telseif suit == \"M5IronManMark5\" then\r\n"
      "\t\treturn false -- we do not allow usage of mark 5 for selection\r\n"
      "\tend\r\n"
      "end\r\n"
      "function HQMenu:getSuitNumber( suitName )\r\n"
      "\tfor i=1,#self.suitNames,1 do\r\n"
      "\t\tif self.suitNames[i] == suitName  and suitName ~= \"M5IronManMark5\" then\r\n"
      "\t\t\treturn i\r\n"
      "\t\tend\r\n"
      "\tend\r\n"
      "\treturn 1\r\n"
      "end\r\n"
      "function HQMenu:pageSuitIcons()\r\n" + step + "end\r\n"
      "function HQMenu:selectPreviousSuit()\r\n" + step + "end\r\n"
      "function HQMenu:selectNextSuit()\r\n" + step + "end\r\n"
      "function HQMenu:updateIcons( i )\r\n"
      "\tif (self.suitNames[self.suitSelectionBookMark + i + 1] ) == \"M5IronManMark5\" then\r\n"
      "\t\treturn\r\n"
      "\tend\r\n"
      "end\r\n"
      "\r\nreturn HQMenu\r\n"
      "Script\\Game\\UI\\Menus\\HQ\\HQMenu.lua";
  text.push_back('\0');
  // The shipped Mission:CreateHeroStep1, in a record of its own.
  text.append("\0\0\0\4\0\0\0\4\0\0\0\0\0\0\0\0", 16);
  text += "local Mission = { }; Mission.__index = Mission\r\n";
  text += iron_man_2::mark_5_suitcase_detail::Original(iron_man_2::mark_5_suitcase_detail::kRewrites[4]);
  text += "function FeOptions:FigureOutHeroStuff()\r\n";
  text += iron_man_2::mark_5_suitcase_detail::Original(iron_man_2::mark_5_suitcase_detail::kRewrites[5]);
  text += "\tend\r\nend\r\n";
  text += iron_man_2::mark_5_suitcase_detail::Original(iron_man_2::mark_5_suitcase_detail::kRewrites[6]);
  text += "function HQMenu:printCurrentState()\r\n";
  text += iron_man_2::mark_5_suitcase_detail::Original(iron_man_2::mark_5_suitcase_detail::kRewrites[7]);
  text += "\t\r\nend\r\n";
  text += "\r\nreturn Mission\r\nScript\\Game\\Gameflow\\Mission.lua";
  text.push_back('\0');
  return text;
}

void TestMark5Suitcase() {
  using iron_man_2::Mark5SuitcaseResult;
  const std::string original = SyntheticMark5SuitcaseRecord();
  std::string text = original;
  CHECK(iron_man_2::UnlockMark5Suitcase(text) == Mark5SuitcaseResult::kUnlocked);
  CHECK(text.size() == original.size());
  CHECK(text.find("M5IronManMark5\" then\r\n\t\treturn true -- Mark 5 suitcase suit selectable") != std::string::npos);
  CHECK(text.find("return false -- we do not allow") == std::string::npos);
  CHECK(text.find("~= \"M5IronManMark5\"") == std::string::npos);
  CHECK(text.find(") == \"M5IronManMark5\"") == std::string::npos);
  // Outside mission 5 the hero is the Mark V XF character with the suitcase suit's mesh; in mission 5 it is not.
  CHECK(text.find("_createEntity( newHeroType .. \"Character\"") == std::string::npos);
  CHECK(text.find("local m=t==\"M5IronManMark5\" and not _G.director.self:IsSuitcaseSuitLevel()") != std::string::npos);
  CHECK(text.find("if m then t=\"IronManMark5Walmart\" end") != std::string::npos);
  CHECK(text.find("renderResource=resource.getResource(\"ironmanMK5_WEIGHTED_MESH\")") != std::string::npos);
  // Outside mission 5 it takes the Mark V XF loadout, whose four weapon slots are all filled.
  CHECK(text.find("then\r\n\t\tentityTypeSuitEnum = regSuitEnum\r\n\t\tsuitLoadoutKeyNameEnum = suitEnum.IronManMark5Walmart") !=
        std::string::npos);
  CHECK(text.find("this one's fine, like normal") == std::string::npos);
  // The HQ loadout screen reads and saves that Mark V XF loadout for the suitcase suit.
  CHECK(text.find("local k=\"SuitLoadouts\\\\\"..(n==\"M5IronManMark5\" and \"IronManMark5Walmart\" or n)") !=
        std::string::npos);
  CHECK(text.find("if n==\"M5IronManMark5\" then n=\"IronManMark5Walmart\" end") != std::string::npos);
  CHECK(text.find("self:lockSlot(2,true)") == std::string::npos);
  CHECK(text.find("Script\\Game\\Gameflow\\Mission.lua") == original.find("Script\\Game\\Gameflow\\Mission.lua"));
  CHECK(text.find("function HQMenu:updateIcons( i )") == original.find("function HQMenu:updateIcons( i )"));
  CHECK(text.substr(text.size() - 48) == original.substr(original.size() - 48));
  const std::string once = text;
  CHECK(iron_man_2::UnlockMark5Suitcase(text) == Mark5SuitcaseResult::kAlreadyUnlocked);
  CHECK(text == once);

  // A bundle missing any one of the five places is left exactly as it was.
  std::string partial = original;
  partial.replace(partial.find("and suitName ~="), 3, "AND");
  const std::string partial_before = partial;
  CHECK(iron_man_2::UnlockMark5Suitcase(partial) == Mark5SuitcaseResult::kMissing);
  CHECK(partial == partial_before);

  // So is one whose hero creation differs: the suit is never made selectable without the holster fix.
  std::string other_hero = original;
  other_hero.replace(other_hero.find("\tlocal newHeroType\r\n"), 6, "\tLOCAL");
  const std::string other_hero_before = other_hero;
  CHECK(iron_man_2::UnlockMark5Suitcase(other_hero) == Mark5SuitcaseResult::kMissing);
  CHECK(other_hero == other_hero_before);

  std::string error;
  iron_man_2::GameplayQoLLuaGrowth growth;
  const std::string bundle = SyntheticBundle() + SyntheticMarkVXFRecord() + original;
  const std::string patched =
      iron_man_2::BuildGameplayQoLLua(bundle, iron_man_2::GameplayQoLStringsFor("en"), error, &growth);
  CHECK(!patched.empty());
  CHECK(growth.mark_v_xf);
  CHECK(growth.mark_5_suitcase);
  CHECK(patched.size() == bundle.size() + growth.final_pause + growth.front_end);

  iron_man_2::GameplayQoLLuaGrowth plain;
  CHECK(!iron_man_2::BuildGameplayQoLLua(SyntheticBundle(), iron_man_2::GameplayQoLStringsFor("en"), error, &plain)
             .empty());
  CHECK(!plain.mark_5_suitcase);
}

void TestAllLanguages() {
  const std::array<const char*, 6> keys = {"en", "pt-BR", "fr", "de", "it", "es"};
  for (const char* key : keys) {
    const iron_man_2::GameplayQoLStrings strings = iron_man_2::GameplayQoLStringsFor(key);
    CHECK(!strings.exit_game.empty());
  }
  CHECK(std::string(iron_man_2::GameplayQoLStringsFor("fr").exit_game) == "Quitter le jeu");
  CHECK(std::string(iron_man_2::GameplayQoLStringsFor("de").exit_game) == "Spiel beenden");
  CHECK(std::string(iron_man_2::GameplayQoLStringsFor("it").exit_game) == "Esci dal gioco");
  CHECK(std::string(iron_man_2::GameplayQoLStringsFor("es").exit_game) == "Salir del juego");
}

void PutGuestU32(std::array<uint8_t, 256>& memory, uint32_t at, uint32_t value) {
  memory[at] = uint8_t(value >> 24);
  memory[at + 1] = uint8_t(value >> 16);
  memory[at + 2] = uint8_t(value >> 8);
  memory[at + 3] = uint8_t(value);
}

bool LuaArgumentIs(const uint8_t* base, uint32_t state, int argument, std::string_view expected) {
  std::string_view value;
  return iron_man_2::GameplayQoLReadStringArgument(base, state, argument, &value) && value == expected;
}

void TestLuaArgumentReader() {
  const std::string event = "QoLExitGamePause";
  std::array<uint8_t, 256> memory{};
  constexpr uint32_t state = 32;
  constexpr uint32_t stack = 64;
  constexpr uint32_t entity = 80;
  constexpr uint32_t text = 96;
  PutGuestU32(memory, state + 8, stack + 16);
  PutGuestU32(memory, state + 12, stack);
  PutGuestU32(memory, stack, entity);
  PutGuestU32(memory, stack + 4, 7);
  PutGuestU32(memory, stack + 8, text);
  PutGuestU32(memory, stack + 12, 4);
  PutGuestU32(memory, text + 12, uint32_t(event.size()));
  std::memcpy(memory.data() + text + 16, event.data(), event.size());
  CHECK(LuaArgumentIs(memory.data(), state, 1, event));
  std::string_view value;
  CHECK(iron_man_2::GameplayQoLReadStringArgument(memory.data(), state, 1, &value));
  CHECK(value == event);
  CHECK(!LuaArgumentIs(memory.data(), state, 0, event));
  memory[text + 16] = 'X';
  CHECK(!LuaArgumentIs(memory.data(), state, 1, event));
  memory[text + 16] = 'Q';
  PutGuestU32(memory, stack + 12, 3);
  CHECK(!iron_man_2::GameplayQoLReadStringArgument(memory.data(), state, 1, &value));
  PutGuestU32(memory, stack + 12, 4);
  PutGuestU32(memory, text + 12, uint32_t(event.size() + 1));
  CHECK(!LuaArgumentIs(memory.data(), state, 1, event));
  PutGuestU32(memory, text + 12, uint32_t(event.size()));
  PutGuestU32(memory, state + 8, stack + 8);
  CHECK(!iron_man_2::GameplayQoLReadStringArgument(memory.data(), state, 1, &value));
  CHECK(!iron_man_2::GameplayQoLReadStringArgument(memory.data(), 0, 1, &value));
  CHECK(!iron_man_2::GameplayQoLReadStringArgument(nullptr, state, 1, &value));
}

void TestSelectionAction() {
  CHECK(iron_man_2::GameplayQoLExitEventMenu(iron_man_2::kExitGameTitleEvent) ==
        iron_man_2::GameplayQoLMenu::kTitle);
  CHECK(iron_man_2::GameplayQoLExitEventMenu(iron_man_2::kExitGamePauseEvent) ==
        iron_man_2::GameplayQoLMenu::kPause);
  CHECK(iron_man_2::GameplayQoLExitEventMenu(iron_man_2::kExitGameHeadquartersEvent) ==
        iron_man_2::GameplayQoLMenu::kHeadquarters);
  for (const char* other : {"Fire", "Up", "Down", "PS2Circle", "GoFrontEndMenu3", "HQUnlockAll", ""}) {
    CHECK(iron_man_2::GameplayQoLExitEventMenu(other) == iron_man_2::GameplayQoLMenu::kNone);
  }

  g_host_exit_calls = 0;
  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  CHECK(iron_man_2::GameplayQoLHandleSelection("Fire", true) == false);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGameTitleEvent, true) == true);
  CHECK(g_host_exit_calls == 1);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGameTitleEvent, true) == true);
  CHECK(g_host_exit_calls == 1);
  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGamePauseEvent, true) == true);
  CHECK(g_host_exit_calls == 2);
  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGameHeadquartersEvent, true) == true);
  CHECK(g_host_exit_calls == 3);

  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGameTitleEvent, false) == true);
  CHECK(g_host_exit_calls == 3);
  iron_man_2::ConfigureGameplayQoLExitForTest(false, FakeHostExit);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGameTitleEvent, true) == true);
  CHECK(g_host_exit_calls == 3);
  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  CHECK(iron_man_2::GameplayQoLHandleSelection("ButtonEvent", true) == false);
  CHECK(g_host_exit_calls == 3);
}

struct MenuRow {
  const char* fire;
  bool exits;
};

// The menus are Lua scripts, so this fixture models the selected row's Fire action and feeds the production event
// names to the production handler. The Lua VM and the native postEvent binding are covered by the argument reader and
// the image fingerprint tests; this is not a substitute for the on-screen run.
void TestExitGameSelectionChain() {
  const std::array<const char*, 6> keys = {"en", "pt-BR", "fr", "de", "it", "es"};
  for (const char* key : keys) {
    std::string error;
    const std::string lua = iron_man_2::BuildGameplayQoLLua(
        SyntheticBundle(), iron_man_2::GameplayQoLStringsFor(key), error);
    CHECK(!lua.empty());
    CHECK(lua.find("setButtonEvent(\"Fire\",\"QoLExitGameTitle\",self.frontEndMenuButton[3])") !=
          std::string::npos);
    CHECK(lua.find("setButtonEvent(\"Fire\", \"QoLExitGamePause\", self.qolExitInGameButton)") !=
          std::string::npos);
    CHECK(lua.find("setButtonEvent(\"Fire\", \"QoLExitGameHeadquarters\", self.qolHQExitButton)") !=
          std::string::npos);
    CHECK(lua.find("self.frontEndMenuButton[3].self:setButtonText(_G.QoLStrings.exit_game)") !=
          std::string::npos);
    CHECK(lua.find("__IM2_QOL_EXIT__") == std::string::npos);
    CHECK(lua.find("_G._clamp") == std::string::npos);
    CHECK(lua.find("qolDirectHQ") == std::string::npos);
  }

  const std::vector<MenuRow> title = {
      {"GoFrontEndMenu1", false}, {"GoFrontEndMenu2", false}, {"QoLExitGameTitle", true}};
  const std::vector<MenuRow> pause = {
      {"GotoFinalMenu1", false}, {"GotoFinalMenu2", false}, {"GotoFinalMenu3", false},
      {"GotoFinalMenu4", false}, {"GotoFinalMenu5", false}, {"GotoFinalMenu6", false},
      {"QoLExitGamePause", true}};
  const std::vector<MenuRow> headquarters = {
      {"ToggleHQPause", false}, {"ConfirmReturnToTitle", false}, {"GotoFinalMenu2", false},
      {"GotoFinalMenu3", false}, {"GotoFinalMenu4", false}, {"QoLExitGameHeadquarters", true}};
  const std::array<const std::vector<MenuRow>*, 3> menus = {&title, &pause, &headquarters};

  for (const std::vector<MenuRow>* menu : menus) {
    for (const MenuRow& row : *menu) {
      if (row.exits) continue;
      iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
      g_host_exit_calls = 0;
      CHECK(iron_man_2::GameplayQoLHandleSelection(row.fire, true) == false);
      CHECK(g_host_exit_calls == 0);
    }

    iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
    g_host_exit_calls = 0;
    for (const MenuRow& row : *menu) {
      if (!row.exits) {
        CHECK(iron_man_2::GameplayQoLHandleSelection(row.fire, true) == false);
        continue;
      }
      CHECK(iron_man_2::GameplayQoLHandleSelection(row.fire, true) == true);
      CHECK(g_host_exit_calls == 1);
      CHECK(iron_man_2::GameplayQoLHandleSelection(row.fire, true) == true);
      CHECK(g_host_exit_calls == 1);
    }
    CHECK(iron_man_2::GameplayQoLHandleSelection("PS2Circle", true) == false);
    CHECK(iron_man_2::GameplayQoLHandleSelection("GoBackFrontEndMenu", true) == false);
    CHECK(g_host_exit_calls == 1);
  }

  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  g_host_exit_calls = 0;
  CHECK(iron_man_2::GameplayQoLHandleSelection("Fire", true) == false);
  CHECK(g_host_exit_calls == 0);

  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  g_host_exit_calls = 0;
  iron_man_2::RequestExit(iron_man_2::ExitClassification::kWindowClose);
  CHECK(iron_man_2::GameplayQoLHandleSelection(iron_man_2::kExitGameHeadquartersEvent, true) == true);
  CHECK(g_host_exit_calls == 1);
}

std::string SourceText(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void TestModernButtonPromptsRemoved(const std::filesystem::path& root) {
  CHECK(!im2_test::HasFlag("iron_man_2_modern_button_prompts") && !im2_test::HasFlag("iron_man_2.modern_button_prompts"));
  CHECK(!std::filesystem::exists(root / "src" / "button_prompts.cpp"));
  CHECK(!std::filesystem::exists(root / "src" / "button_prompts.h"));
  CHECK(!std::filesystem::exists(root / "assets" / "button_prompts"));
  for (const char* file : {"src/launcher_host.cpp", "src/launcher_pages.cpp", "src/settings.cpp", "CMakeLists.txt",
                           "cmake/Launcher.cmake"}) {
    const std::string text = SourceText(root / file);
    CHECK(!text.empty() && text.find("button_prompt") == std::string::npos &&
          text.find("ButtonPromptLink") == std::string::npos);
  }
}

void TestExitRequestGate() {
  iron_man_2::ConfigureGameplayQoLExitForTest(true, FakeHostExit);
  CHECK(iron_man_2::ReserveGameplayQoLExitRequest());
  CHECK(!iron_man_2::ReserveGameplayQoLExitRequest());
  CHECK(iron_man_2::IsNormalExit(iron_man_2::ExitClassification::kInGameQuit));
  CHECK(!iron_man_2::ShouldWriteMinidump(iron_man_2::ExitClassification::kInGameQuit));
  iron_man_2::RequestExit(iron_man_2::ExitClassification::kInGameQuit);
  CHECK(iron_man_2::GlobalLifecycle().exit_classification() == iron_man_2::ExitClassification::kInGameQuit);
  iron_man_2::RequestExit(iron_man_2::ExitClassification::kWindowClose);
  CHECK(iron_man_2::GlobalLifecycle().exit_classification() == iron_man_2::ExitClassification::kInGameQuit);
}

void TestQolSheet(const std::filesystem::path& root) {
  std::ifstream in(root / "localization" / "qol" / "strings.tsv", std::ios::binary);
  if (!in) {
    std::printf("  SKIP QoL sheet: localization/qol/strings.tsv not found\n");
    return;
  }
  std::string line;
  int rows = 0;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line.rfind("key\t", 0) == 0) continue;
    const size_t a = line.find('\t');
    CHECK(a != std::string::npos);
    if (a == std::string::npos) continue;
    const std::string key = line.substr(0, a);
    const iron_man_2::GameplayQoLStrings strings = iron_man_2::GameplayQoLStringsFor(key);
    CHECK(strings.exit_game == line.substr(a + 1));
    ++rows;
  }
  CHECK(rows == 6);
}

std::vector<uint8_t> ReadFile(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return {};
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

uint32_t ReadU32(const std::vector<uint8_t>& data, size_t at) {
  return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | data[at + 3];
}

struct LuaRecordView {
  std::string path;
  std::string source;
  uint32_t word1 = 0;
  uint32_t word2 = 0;
  uint32_t span = 0;
  uint32_t trailing_nuls = 0;
  bool has_next = false;
};

std::vector<LuaRecordView> ParseLuaRecords(std::string_view bundle, std::string& error) {
  std::vector<LuaRecordView> records;
  const std::string_view marker = "Script\\";
  const std::string_view meta_marker("\0\0\0\4\0\0\0\4", 8);
  size_t path = bundle.find(marker);
  while (path != std::string_view::npos) {
    const size_t path_end = bundle.find('\0', path);
    if (path_end == std::string_view::npos) {
      error = "path is not terminated";
      return {};
    }
    const size_t meta = bundle.find(meta_marker, path_end);
    if (meta == std::string_view::npos) {
      error = "metadata missing after " + std::string(bundle.substr(path, path_end - path));
      return {};
    }
    const size_t start = meta + 16;
    const size_t next = bundle.find(marker, start);
    const size_t end = next == std::string_view::npos ? bundle.size() : next;
    if (start > end || meta + 16 > bundle.size()) {
      error = "bad record";
      return {};
    }
    size_t nuls = 0;
    while (end > start + nuls && bundle[end - 1 - nuls] == '\0') ++nuls;
    LuaRecordView record;
    record.path = std::string(bundle.substr(path, path_end - path));
    record.span = uint32_t(end - start);
    record.trailing_nuls = uint32_t(nuls);
    record.has_next = next != std::string_view::npos;
    record.word1 = uint32_t(uint8_t(bundle[meta + 8])) << 24 | uint32_t(uint8_t(bundle[meta + 9])) << 16 |
                   uint32_t(uint8_t(bundle[meta + 10])) << 8 | uint8_t(bundle[meta + 11]);
    record.word2 = uint32_t(uint8_t(bundle[meta + 12])) << 24 | uint32_t(uint8_t(bundle[meta + 13])) << 16 |
                   uint32_t(uint8_t(bundle[meta + 14])) << 8 | uint8_t(bundle[meta + 15]);
    record.source = std::string(bundle.substr(start, end - start - nuls));
    records.push_back(std::move(record));
    path = next;
  }
  return records;
}

uint32_t ReadU32(std::string_view data, size_t at) {
  return uint32_t(uint8_t(data[at])) << 24 | uint32_t(uint8_t(data[at + 1])) << 16 |
         uint32_t(uint8_t(data[at + 2])) << 8 | uint8_t(data[at + 3]);
}

struct CanonicalLuaRecord {
  uint32_t header = 0;
  uint32_t span = 0;
  uint32_t length = 0;
  std::string name;
};

std::vector<CanonicalLuaRecord> ParseCanonicalLua(std::string_view bundle, std::string& error) {
  std::vector<CanonicalLuaRecord> records;
  uint32_t header = 0x10;
  while (header + 20 <= bundle.size()) {
    if (records.size() >= 65536) {
      error = "too many records";
      return {};
    }
    const uint32_t w0 = ReadU32(bundle, header);
    const uint32_t w1 = ReadU32(bundle, header + 4);
    const uint32_t w2 = ReadU32(bundle, header + 8);
    const uint32_t w3 = ReadU32(bundle, header + 12);
    const uint32_t w4 = ReadU32(bundle, header + 16);
    if (w0 != 0 || w1 != 4 || w2 != 4 || w3 < 4) {
      error = "bad header";
      return {};
    }
    const uint32_t span = w3 - 4;
    const uint32_t source = header + 20;
    if (source > bundle.size() || span > bundle.size() - source) {
      error = "bad source";
      return {};
    }
    const uint32_t name = source + span;
    const size_t nul = bundle.find('\0', name);
    if (nul == std::string_view::npos || nul == name || nul - name > 512 || w4 > span) {
      error = "bad name";
      return {};
    }
    records.push_back({header, span, w4, std::string(bundle.substr(name, nul - name))});
    header = uint32_t((nul + 1 + 4 + 15) & ~size_t(15));
  }
  if (records.empty()) error = "empty bundle";
  return records;
}

std::optional<size_t> LuaScriptDirectory(const std::vector<uint8_t>& package) {
  const uint32_t count = ReadU32(package, 0x20);
  for (uint32_t i = 0; i < count; ++i) {
    const size_t entry = 0x24 + size_t(i) * 0x24;
    if (entry + 0x24 > package.size()) return std::nullopt;
    const uint32_t offset = ReadU32(package, entry);
    const uint32_t size = ReadU32(package, entry + 4);
    const uint32_t aux = ReadU32(package, entry + 12);
    if (offset == 0 || size < 12 || offset > package.size() || size > package.size() - offset) continue;
    if (aux == 0 || ReadU32(package, offset) != 2 || ReadU32(package, offset + 4) != 0 ||
        ReadU32(package, offset + 8) != aux || size < 12 + size_t(aux) * 32) {
      continue;
    }
    return entry;
  }
  return std::nullopt;
}

void TestFingerprints(const std::filesystem::path& root) {
  const std::vector<uint8_t> image = ReadFile(root / "game" / "analysis" / "default.image.bin");
  if (image.empty()) {
    std::printf("  SKIP image fingerprints: game/analysis/default.image.bin not found\n");
    return;
  }
  for (const iron_man_2::GuestWord& word : iron_man_2::kSubtitlePreferenceFingerprint) {
    CHECK(ReadU32(image, word.address - 0x82000000) == word.value);
  }
  for (const iron_man_2::GuestWord& word : iron_man_2::kEntityPostEventFingerprint) {
    CHECK(ReadU32(image, word.address - 0x82000000) == word.value);
  }
  std::array<iron_man_2::GuestWord, 12> mismatched = iron_man_2::kEntityPostEventFingerprint;
  mismatched[7].value ^= 0x00000001u;
  const auto read = [&image](uint32_t address) { return ReadU32(image, address - 0x82000000); };
  CHECK(MatchesFingerprint(iron_man_2::kEntityPostEventFingerprint, read));
  CHECK(!MatchesFingerprint(mismatched, read));
}

std::optional<std::string> LuaBundle(const std::vector<uint8_t>& package, size_t* entry_out = nullptr,
                                     uint32_t* offset_out = nullptr, uint32_t* capacity_out = nullptr) {
  const uint32_t count = ReadU32(package, 0x20);
  for (uint32_t i = 0; i < count; ++i) {
    const size_t entry = 0x24 + size_t(i) * 0x24;
    const uint32_t offset = ReadU32(package, entry);
    const uint32_t raw_size = ReadU32(package, entry + 4);
    const uint32_t capacity = ReadU32(package, entry + 16);
    if (offset == 0 || capacity == 0 || raw_size == 0 || offset + capacity > package.size()) continue;
    std::vector<uint8_t> raw(raw_size);
    mz_ulong length = raw_size;
    if (mz_uncompress(raw.data(), &length, package.data() + offset, capacity) != MZ_OK || length != raw_size) {
      continue;
    }
    std::string_view text(reinterpret_cast<const char*>(raw.data()), raw.size());
    if (text.find("local FinalPauseMenu = { }; FinalPauseMenu.__index = FinalPauseMenu") != std::string_view::npos &&
        text.find("local FrontEndMenu = { }; FrontEndMenu.__index = FrontEndMenu") != std::string_view::npos) {
      if (entry_out) *entry_out = entry;
      if (offset_out) *offset_out = offset;
      if (capacity_out) *capacity_out = capacity;
      return std::string(text);
    }
  }
  return std::nullopt;
}

std::optional<std::string> ResourceText(const std::vector<uint8_t>& package, std::string_view marker) {
  const uint32_t count = ReadU32(package, 0x20);
  for (uint32_t i = 0; i < count; ++i) {
    const size_t entry = 0x24 + size_t(i) * 0x24;
    const uint32_t offset = ReadU32(package, entry);
    const uint32_t raw_size = ReadU32(package, entry + 4);
    const uint32_t capacity = ReadU32(package, entry + 16);
    if (offset == 0 || capacity == 0 || raw_size == 0 || offset + capacity > package.size()) continue;
    std::vector<uint8_t> raw(raw_size);
    mz_ulong length = raw_size;
    if (mz_uncompress(raw.data(), &length, package.data() + offset, capacity) != MZ_OK || length != raw_size) {
      continue;
    }
    const std::string_view text(reinterpret_cast<const char*>(raw.data()), raw.size());
    if (text.find(marker) != std::string_view::npos) {
      return std::string(text);
    }
  }
  return std::nullopt;
}

void TestAllLanguagePackages(const std::vector<uint8_t>& package);

void TestRealPackage(const std::filesystem::path& root) {
  const std::filesystem::path file =
      root / "out" / "build" / "win-amd64-relwithdebinfo" / "game" / "DVD_CoreGameCode_ReleaseFinal.pkg";
  const std::vector<uint8_t> package = ReadFile(file);
  if (package.empty()) {
    std::printf("  SKIP core package: %s not found\n", file.string().c_str());
    return;
  }
  const iron_man_2::GameplayQoLPackage patched = iron_man_2::PatchCoreGameCodePackage(package, "pt-BR");
  const iron_man_2::GameplayQoLPackage english = iron_man_2::PatchCoreGameCodePackage(package, "en");
  if (!english.error.empty()) std::printf("  English core package patch error: %s\n", english.error.c_str());
  if (!patched.error.empty()) std::printf("  PT-BR core package patch error: %s\n", patched.error.c_str());
  CHECK(english.error.empty());
  CHECK(patched.error.empty());
  CHECK(english.mark_v_xf);
  CHECK(patched.mark_v_xf);
  CHECK(english.mark_5_suitcase);
  CHECK(patched.mark_5_suitcase);
  CHECK(patched.package.size() == package.size());
  CHECK(patched.compressed > 0 && patched.compressed <= patched.capacity);
  if (patched.error.empty()) {
    std::printf("  core package: %zu of %zu bytes compressed (en %zu, pt-BR %zu)\n", patched.compressed,
                patched.capacity, english.compressed, patched.compressed);
  }
  if (patched.error.empty()) {
    const std::optional<std::string> original = LuaBundle(package);
    size_t lua_entry = 0;
    uint32_t lua_offset = 0;
    uint32_t lua_capacity = 0;
    const std::optional<std::string> modified = LuaBundle(patched.package, &lua_entry, &lua_offset, &lua_capacity);
    CHECK(original.has_value() && modified.has_value());
    if (original && modified) {
      const std::optional<size_t> dir_entry = LuaScriptDirectory(package);
      const uint32_t dir_offset = dir_entry ? ReadU32(package, *dir_entry) : 0;
      const uint32_t dir_size = dir_entry ? ReadU32(package, *dir_entry + 4) : 0;
      bool only_slot_changed = true;
      for (size_t i = 0; i < package.size() && only_slot_changed; ++i) {
        if (i >= lua_entry + 4 && i < lua_entry + 8) continue;
        if (i >= lua_offset && i < size_t(lua_offset) + lua_capacity) continue;
        if (dir_entry && i >= dir_offset && i < size_t(dir_offset) + dir_size) continue;
        if (package[i] != patched.package[i]) only_slot_changed = false;
      }
      CHECK(only_slot_changed);
      std::string parse_error;
      const std::vector<LuaRecordView> before = ParseLuaRecords(*original, parse_error);
      CHECK(parse_error.empty());
      const std::vector<LuaRecordView> after = ParseLuaRecords(*modified, parse_error);
      CHECK(parse_error.empty());
      CHECK(before.size() == after.size());
      CHECK(before.size() > 400);
      if (before.size() == after.size()) {
        for (size_t i = 0; i < before.size(); ++i) {
          CHECK(before[i].path == after[i].path);
          const std::string_view path = before[i].path;
          const bool metadata_changed = path == "Script\\Game\\UI\\Menus\\TopDebugMenu.lua" ||
                                        path == "Script\\Game\\UI\\Menus\\FinalPauseMenu.lua";
          if (metadata_changed) {
            CHECK(after[i].has_next);
            CHECK(after[i].word1 == after[i].span + 4);
            CHECK(after[i].word2 == after[i].span - after[i].trailing_nuls);
            CHECK(after[i].word2 == before[i].word2 + (after[i].span - before[i].span));
          } else {
            CHECK(after[i].word1 == before[i].word1);
            CHECK(after[i].word2 == before[i].word2);
          }
          const bool source_changed = after[i].source.find("local FinalPauseMenu = { }") != std::string::npos ||
                                      after[i].source.find("local FrontEndMenu = { }") != std::string::npos;
          if (!source_changed) {
            CHECK(before[i].source == after[i].source);
          } else if (path == "Script\\Game\\UI\\Menus\\TopDebugMenu.lua") {
            CHECK(after[i].source.rfind("_G.QoLStrings", 0) == 0);
            CHECK(after[i].source.find("QoLAddExitGameToInGamePauseMenu") != std::string::npos);
            CHECK(after[i].source.find("QoLExitGamePause") != std::string::npos);
            CHECK(after[i].source.find("QoLExitGameHeadquarters") != std::string::npos);
            CHECK(after[i].source.find("__IM2_QOL_EXIT__") == std::string::npos);
            CHECK(after[i].source.find("_G._clamp") == std::string::npos);
          } else if (path == "Script\\Game\\UI\\Menus\\FinalPauseMenu.lua") {
            CHECK(after[i].source.rfind("local FrontEndMenu", 0) == 0);
            CHECK(after[i].source.find("QoLExitGameTitle") != std::string::npos);
            CHECK(after[i].source.find("__IM2_QOL_EXIT__") == std::string::npos);
            CHECK(after[i].source.find("_G._clamp") == std::string::npos);
          }
        }
      }
      CHECK(modified->find("_G.QoLStrings") != std::string::npos);
      CHECK(modified->find("QoLAddExitGameToInGamePauseMenu") != std::string::npos);
      CHECK(modified->find("Sair do jogo") != std::string::npos);
    }
    if (original) {
      const std::optional<size_t> dir_before = LuaScriptDirectory(package);
      const std::optional<size_t> dir_after = LuaScriptDirectory(patched.package);
      CHECK(dir_before.has_value());
      CHECK(dir_after.has_value());
      if (dir_before && dir_after) {
        std::string parse_error;
        const std::vector<CanonicalLuaRecord> before_records = ParseCanonicalLua(*original, parse_error);
        CHECK(parse_error.empty());
        const uint32_t before_offset = ReadU32(package, *dir_before);
        const uint32_t after_offset = ReadU32(patched.package, *dir_after);
        const uint32_t before_count = ReadU32(package, before_offset + 8);
        const uint32_t after_count = ReadU32(patched.package, after_offset + 8);
        CHECK(before_count == uint32_t(before_records.size()));
        CHECK(after_count == before_count);
        if (before_count == uint32_t(before_records.size()) && before_count > 0) {
          uint32_t previous_header = 0;
          for (uint32_t i = 0; i < after_count; ++i) {
            const size_t old_entry = size_t(before_offset) + 12 + size_t(i) * 32;
            const size_t new_entry = size_t(after_offset) + 12 + size_t(i) * 32;
            if (old_entry + 32 > package.size() || new_entry + 32 > patched.package.size()) {
              CHECK(false);
              break;
            }
            const uint32_t old_e8 = ReadU32(package, old_entry + 8);
            const uint32_t old_e12 = ReadU32(package, old_entry + 12);
            const uint32_t old_e16 = ReadU32(package, old_entry + 16);
            const uint32_t new_e8 = ReadU32(patched.package, new_entry + 8);
            const uint32_t new_e12 = ReadU32(patched.package, new_entry + 12);
            const uint32_t new_e16 = ReadU32(patched.package, new_entry + 16);
            const uint32_t new_e24 = ReadU32(patched.package, new_entry + 24);
            CHECK(ReadU32(patched.package, new_entry + 0) == ReadU32(package, old_entry + 0));
            CHECK(ReadU32(patched.package, new_entry + 4) == ReadU32(package, old_entry + 4));
            CHECK(ReadU32(patched.package, new_entry + 20) == ReadU32(package, old_entry + 20));
            CHECK(ReadU32(patched.package, new_entry + 28) == ReadU32(package, old_entry + 28));
            CHECK(old_e12 == before_records[i].header);
            CHECK(new_e12 >= old_e12);
            CHECK(i == 0 || new_e12 > previous_header);
            CHECK(new_e8 == (i == 0 ? 0u : old_e8 + (new_e12 - old_e12)));
            CHECK(new_e16 == new_e24);
            previous_header = new_e12;
            if (size_t(new_e12) + 20 > modified->size()) {
              CHECK(false);
              continue;
            }
            CHECK(ReadU32(*modified, new_e12) == 0);
            CHECK(ReadU32(*modified, new_e12 + 4) == 4);
            CHECK(ReadU32(*modified, new_e12 + 8) == 4);
            const uint32_t span = ReadU32(*modified, new_e12 + 12) - 4;
            const uint32_t length = ReadU32(*modified, new_e12 + 16);
            CHECK(length <= span);
            const size_t source = size_t(new_e12) + 20;
            const size_t name = source + span;
            CHECK(name < modified->size());
            if (name >= modified->size()) continue;
            const size_t nul = modified->find('\0', name);
            CHECK(nul != std::string::npos);
            if (nul == std::string::npos) continue;
            CHECK(modified->substr(name, nul - name) == before_records[i].name);
            CHECK(new_e16 == uint32_t(nul + 1 - new_e12));
            const bool modified_record = before_records[i].name.find("FinalPauseMenu.lua") != std::string::npos ||
                                         before_records[i].name.find("FrontEndMenu.lua") != std::string::npos;
            if (modified_record) {
              CHECK(span > before_records[i].span);
              CHECK(length > before_records[i].length);
            } else {
              CHECK(span == before_records[i].span);
              CHECK(length == before_records[i].length);
            }
            CHECK(span >= before_records[i].span);
          }
        }
      }
    }
  }
  if (patched.error.empty()) {
    const uint32_t count = ReadU32(patched.package, 0x20);
    bool found = false;
    for (uint32_t i = 0; i < count && !found; ++i) {
      const size_t entry = 0x24 + size_t(i) * 0x24;
      const uint32_t offset = ReadU32(patched.package, entry);
      const uint32_t raw_size = ReadU32(patched.package, entry + 4);
      const uint32_t capacity = ReadU32(patched.package, entry + 16);
      if (offset == 0 || capacity == 0 || raw_size == 0 || offset + capacity > patched.package.size()) continue;
      std::vector<uint8_t> raw(raw_size);
      mz_ulong length = raw_size;
      if (mz_uncompress(raw.data(), &length, patched.package.data() + offset, capacity) != MZ_OK ||
          length != raw_size) {
        continue;
      }
      const std::string_view text(reinterpret_cast<const char*>(raw.data()), raw.size());
      if (text.find("QoLAddExitGameToInGamePauseMenu") != std::string_view::npos &&
          text.find("Sair do jogo") != std::string_view::npos) {
        found = true;
      }
    }
    CHECK(found);
  }
  const std::optional<std::string> hsm = ResourceText(package, "FinalPauseMenuHSM");
  CHECK(hsm.has_value());
  if (hsm) {
    CHECK(hsm->find("FrontEndMenuHSM") != std::string::npos);
    CHECK(hsm->find("HQUnlockAll") != std::string::npos);
    CHECK(hsm->find("GoFrontEndMenu3") != std::string::npos);
    CHECK(hsm->find("QoLExitGameMain") == std::string::npos);
    CHECK(hsm->find("QoLExitGameGameplay") == std::string::npos);
  }
  TestAllLanguagePackages(package);
}

void ValidatePatchedLanguage(const std::vector<uint8_t>& package, const iron_man_2::GameplayQoLPackage& patched,
                             const std::vector<CanonicalLuaRecord>& records, uint32_t before_offset,
                             std::string_view language) {
  CHECK(patched.error.empty());
  if (!patched.error.empty()) {
    std::printf("  %s core package patch error: %s\n", std::string(language).c_str(), patched.error.c_str());
    return;
  }
  CHECK(patched.package.size() == package.size());
  CHECK(patched.compressed > 0 && patched.compressed <= patched.capacity);
  const std::optional<std::string> modified = LuaBundle(patched.package);
  CHECK(modified.has_value());
  if (!modified) return;
  const std::optional<size_t> dir_after = LuaScriptDirectory(patched.package);
  CHECK(dir_after.has_value());
  if (!dir_after) return;
  const uint32_t after_offset = ReadU32(patched.package, *dir_after);
  const uint32_t count = ReadU32(patched.package, after_offset + 8);
  CHECK(count == uint32_t(records.size()));
  if (count != uint32_t(records.size())) return;
  uint32_t previous_header = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const size_t old_entry = size_t(before_offset) + 12 + size_t(i) * 32;
    const size_t new_entry = size_t(after_offset) + 12 + size_t(i) * 32;
    if (old_entry + 32 > package.size() || new_entry + 32 > patched.package.size()) {
      CHECK(false);
      break;
    }
    const uint32_t old_e8 = ReadU32(package, old_entry + 8);
    const uint32_t old_e12 = ReadU32(package, old_entry + 12);
    const uint32_t old_e16 = ReadU32(package, old_entry + 16);
    const uint32_t new_e8 = ReadU32(patched.package, new_entry + 8);
    const uint32_t new_e12 = ReadU32(patched.package, new_entry + 12);
    const uint32_t new_e16 = ReadU32(patched.package, new_entry + 16);
    const uint32_t new_e24 = ReadU32(patched.package, new_entry + 24);
    CHECK(ReadU32(patched.package, new_entry + 0) == ReadU32(package, old_entry + 0));
    CHECK(ReadU32(patched.package, new_entry + 4) == ReadU32(package, old_entry + 4));
    CHECK(ReadU32(patched.package, new_entry + 20) == ReadU32(package, old_entry + 20));
    CHECK(ReadU32(patched.package, new_entry + 28) == ReadU32(package, old_entry + 28));
    CHECK(old_e12 == records[i].header);
    CHECK(new_e12 >= old_e12);
    CHECK(i == 0 || new_e12 > previous_header);
    CHECK(new_e8 == (i == 0 ? 0u : old_e8 + (new_e12 - old_e12)));
    CHECK(new_e16 == new_e24);
    previous_header = new_e12;
    if (size_t(new_e12) + 20 > modified->size()) {
      CHECK(false);
      continue;
    }
    CHECK(ReadU32(*modified, new_e12) == 0);
    CHECK(ReadU32(*modified, new_e12 + 4) == 4);
    CHECK(ReadU32(*modified, new_e12 + 8) == 4);
    const uint32_t span = ReadU32(*modified, new_e12 + 12) - 4;
    const uint32_t length = ReadU32(*modified, new_e12 + 16);
    CHECK(length <= span);
    const size_t source = size_t(new_e12) + 20;
    const size_t name = source + span;
    CHECK(name < modified->size());
    if (name >= modified->size()) continue;
    const size_t nul = modified->find('\0', name);
    CHECK(nul != std::string::npos);
    if (nul == std::string::npos) continue;
    CHECK(modified->substr(name, nul - name) == records[i].name);
    CHECK(new_e16 == uint32_t(nul + 1 - new_e12));
    const bool modified_record = records[i].name.find("FinalPauseMenu.lua") != std::string::npos ||
                                 records[i].name.find("FrontEndMenu.lua") != std::string::npos;
    if (modified_record) {
      CHECK(span > records[i].span);
      CHECK(length > records[i].length);
    } else {
      CHECK(span == records[i].span);
      CHECK(length == records[i].length);
    }
  }
  const iron_man_2::GameplayQoLStrings strings = iron_man_2::GameplayQoLStringsFor(language);
  CHECK(modified->find(strings.exit_game) != std::string::npos);
  CHECK(modified->find("QoLExitGameTitle") != std::string::npos);
  CHECK(modified->find("QoLExitGamePause") != std::string::npos);
  CHECK(modified->find("QoLExitGameHeadquarters") != std::string::npos);
  CHECK(modified->find("setButtonEvent(\"Fire\",\"GoFrontEndMenu1\",self.__entity)") != std::string::npos);
  CHECK(modified->find("setButtonEvent(\"Fire\",\"GotoFinalMenu2\",self.__entity)") != std::string::npos);
  CHECK(modified->find("self.__entity:postEvent(\"GoFrontEndMenu3\")") != std::string::npos);
  CHECK(modified->find("function FinalPauseMenu:OnHQUnlockAll( event )") != std::string::npos);
  CHECK(modified->find("__IM2_QOL_EXIT__") == std::string::npos);
  CHECK(modified->find("qolDirectHQ") == std::string::npos);
  CHECK(modified->find("QoLExitGameConfirm") == std::string::npos);
  CHECK(modified->find("QoLExitGameMain") == std::string::npos);
  CHECK(modified->find("QoLExitGameGameplay") == std::string::npos);
  CHECK(modified->find("QoLExitCancel") == std::string::npos);
  CHECK(modified->find("QoLExitConfirm") == std::string::npos);
}

void TestAllLanguagePackages(const std::vector<uint8_t>& package) {
  const std::optional<std::string> original = LuaBundle(package);
  CHECK(original.has_value());
  if (!original) return;
  std::string parse_error;
  const std::vector<CanonicalLuaRecord> records = ParseCanonicalLua(*original, parse_error);
  CHECK(parse_error.empty());
  const std::optional<size_t> dir_before = LuaScriptDirectory(package);
  CHECK(dir_before.has_value());
  if (!dir_before || records.empty()) return;
  const uint32_t before_offset = ReadU32(package, *dir_before);
  CHECK(ReadU32(package, before_offset + 8) == uint32_t(records.size()));
  for (const char* language : {"en", "pt-BR", "fr", "de", "it", "es"}) {
    ValidatePatchedLanguage(package, iron_man_2::PatchCoreGameCodePackage(package, language), records, before_offset,
                            language);
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestSubtitlesDefaultOn();
  TestSubtitlesPersistence();
  TestExistingSettingsDefaultOn();
  TestSubtitlesPreference();
  TestLuaPatch();
  TestLuaPatchMissingAnchor();
  TestMarkVXF();
  TestMark5Suitcase();
  TestAllLanguages();
  TestLuaArgumentReader();
  TestSelectionAction();
  TestExitGameSelectionChain();
#ifdef IM2_REPO_ROOT
  const std::filesystem::path root = IM2_REPO_ROOT;
#else
  const std::filesystem::path root = std::filesystem::current_path();
#endif
  TestFingerprints(root);
  TestQolSheet(root);
  TestRealPackage(root);
  TestExitRequestGate();
  TestModernButtonPromptsRemoved(root);
  std::printf("Gameplay QoL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
