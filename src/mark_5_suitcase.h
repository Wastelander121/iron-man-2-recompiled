#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace iron_man_2 {

// The Mark 5 suitcase suit (M5IronManMark5, DVD_IronManMK5Player.pkg) is the last entry of the HQ suit list, has its
// own loadout in the profile template, and FeOptions loads it like any other suit. The shipped HQMenu blocks it from
// selection in five places instead: isSuitUnlocked always answers false, getSuitNumber never returns its slot, the
// paging and previous/next handlers step over it, and the icon colours never light it. These rewrites lift those
// five blocks and leave the rest alone, including getCurrentSuitLoadOut, which keeps the suit's own weapon slot locks.
//
// The suit's own body, M5IronManMark5Body, carries M5IronManMark5Holster, which is built for mission 5 and hangs the
// loading screen in any other mission. So Mission:CreateHeroStep1 is rewritten too: outside the suitcase suit level
// it creates IronManMark5WalmartCharacter, whose body carries the standard IMHolster_Classic and is defined in the
// same player package, and gives that body the suitcase suit's mesh, ironmanMK5_WEIGHTED_MESH, from the suit's own
// hero package (DVD_M5IronManMark5.pkg, which holds the same weapon meshes as DVD_IronManMark5Walmart.pkg). In
// mission 5 the shipped M5IronManMark5Character and its holster are created as before. The rewritten function keeps
// every other step of the shipped one in the same order.
//
// The suit's own loadout fills only weapon slots 3 and 4. Mission 5 knows that (MainCharacterMind:Init arms slot 4
// for the suitcase suit), but any other mission arms slot 2 at the start, which is empty, and the level never
// finishes loading. So FeOptions:FigureOutHeroStuff gives the suit the Mark V XF loadout (four slots, the same melees)
// in the branch it takes when the suit is picked outside mission 5. Mission 5 takes an earlier branch and keeps the
// suit's own loadout.
//
// The HQ loadout screen reads and saves that same Mark V XF loadout when the suitcase suit is selected, so the screen
// shows the four weapons the suit really carries and never edits the suit's own two-slot loadout, which crashed it.
// HQMenu:getCurrentSuitLoadOut and the loadout save in HQMenu:printCurrentState are rewritten for that; every other
// suit reads and saves its own loadout as before, with the same slot locks.
// Each replacement is padded with spaces to the length of the text it replaces, so no Lua record, header or script
// directory offset moves.

enum class Mark5SuitcaseResult {
  kUnlocked,         // the blocks were lifted
  kAlreadyUnlocked,  // the bundle already holds every rewritten line
  kMissing,          // the expected text is not all there; the bundle is unchanged
};

namespace mark_5_suitcase_detail {

// before + target + after is the shipped text; before + target' + after, with target' padded to the target's
// length, is the rewritten one. The context on either side keeps both forms unique in the bundle.
struct Rewrite {
  std::string_view before;
  std::string_view target;
  std::string_view after;
  std::string_view replacement;
  std::size_t count;  // occurrences expected in the whole bundle
};

inline constexpr std::array<Rewrite, 8> kRewrites{{
    // isSuitUnlocked answers true for the suit.
    {"elseif suit == \"M5IronManMark5\" then\r\n\t\t", "return false -- we do not allow usage of mark 5 for selection",
     "\r\n", "return true -- Mark 5 suitcase suit selectable", 1},
    // getSuitNumber returns the suit's slot like any other.
    {"if self.suitNames[i] == suitName  ", "and suitName ~= \"M5IronManMark5\"", " then", "", 1},
    // pageSuitIcons and the previous/next handlers no longer step over it.
    {"if ", "(self.suitNames[self.suitSelectionBookMark + self.currentSuit] ) == \"M5IronManMark5\"", " then", "false", 3},
    // updateSuitSelectionIconSidecarTextures lights its icon.
    {"if ", "(self.suitNames[self.suitSelectionBookMark + i + 1] ) == \"M5IronManMark5\"", " then", "false", 1},
    // Mission:CreateHeroStep1 gives the suit the standard holster outside mission 5.
    {"function Mission:CreateHeroStep1()\r\n",
     "\tlocal newHeroType\r\n"
     "\tif self.currentHeroType == 1 then\r\n"
     "\t\tnewHeroType = self.feOptions.self.heroEntityType1\r\n"
     "\telse\r\n"
     "\t\tnewHeroType = self.feOptions.self.heroEntityType2\r\n"
     "\tend\r\n"
     "\tself.prp.hero = _createEntity( newHeroType .. \"Character\", \"MainCharacter\" .. self.currentHeroType )\r\n"
     "\r\n"
     "\t\r\n"
     "\t-- hook up squad\r\n"
     "\tself.prp.hero.self:GetMind().self.mSquad = self:GetSquadForHero()\r\n"
     "\r\n"
     "\tself.feOptions.self:SetSuitResource( self.prp.hero.self:GetBody().properties )\r\n"
     "\r\n"
     "\t-- CLEAN THIS SHIT UP\r\n"
     "\tself.prp.hero.self:GetBody().self:Init()\r\n"
     "\tself.prp.hero.self:Spawn()\r\n"
     "\tself.prp.hero.self:GetBody().self.controllerHook.isSuspended = true\r\n"
     "\t\r\n"
     "\t-- hook up health bar\r\n"
     "\tif _G.healthMeter then -- test for existence to save vm restart..\r\n"
     "\t\t_G.healthMeter.self:setMaxValue( self.prp.hero.self:GetTotalHealth() )\r\n"
     "\t\t-- set current if resuming game..\r\n"
     "\t\t_G.healthMeter:postEvent( \"IM2UpdateMeter\",  self.prp.hero.self:GetHealth(), true )\r\n"
     "\tend\r\n"
     "\tif _G.armorMeter then\r\n"
     "\t\t_G.armorMeter.self:setMaxValue( self.prp.hero.self:GetTotalArmor() )\r\n"
     "\tend\r\n",
     "end\r\n",
     "\tlocal o=self.feOptions.self\r\n"
     "\tlocal t=o.heroEntityType2\r\n"
     "\tif self.currentHeroType==1 then t=o.heroEntityType1 end\r\n"
     "\tlocal m=t==\"M5IronManMark5\" and not _G.director.self:IsSuitcaseSuitLevel()\r\n"
     "\tif m then t=\"IronManMark5Walmart\" end\r\n"
     "\tself.prp.hero=_createEntity(t..\"Character\",\"MainCharacter\"..self.currentHeroType)\r\n"
     "\tlocal h=self.prp.hero\r\n"
     "\tif m then h.self:GetBody().properties.renderResource=resource.getResource(\"ironmanMK5_WEIGHTED_MESH\") end\r\n"
     "\th.self:GetMind().self.mSquad=self:GetSquadForHero()\r\n"
     "\to:SetSuitResource(h.self:GetBody().properties)\r\n"
     "\th.self:GetBody().self:Init()\r\n"
     "\th.self:Spawn()\r\n"
     "\th.self:GetBody().self.controllerHook.isSuspended=true\r\n"
     "\tif _G.healthMeter then\r\n"
     "\t\t_G.healthMeter.self:setMaxValue(h.self:GetTotalHealth())\r\n"
     "\t\t_G.healthMeter:postEvent(\"IM2UpdateMeter\",h.self:GetHealth(),true)\r\n"
     "\tend\r\n"
     "\tif _G.armorMeter then\r\n"
     "\t\t_G.armorMeter.self:setMaxValue(h.self:GetTotalArmor())\r\n"
     "\tend\r\n",
     1},
    // Outside mission 5 the suit takes the Mark V XF loadout, whose four weapon slots are all filled.
    {"\telseif regSuitEnum == suitEnum.M5IronManMark5 then",
     " -- this one's fine, like normal..\r\n\t\tentityTypeSuitEnum = regSuitEnum\r\n"
     "\t\tsuitLoadoutKeyNameEnum = regSuitEnum",
     "\r\n",
     "\r\n\t\tentityTypeSuitEnum = regSuitEnum\r\n\t\tsuitLoadoutKeyNameEnum = suitEnum.IronManMark5Walmart", 1},
    // The HQ loadout screen shows the suitcase suit's Mark V XF loadout...
    {"function HQMenu:getCurrentSuitLoadOut()\r\n",
     "\t\r\n"
     "\tself.suitSlots = {} -- array of size 8 please\r\n"
     "\t\r\n"
     "\tfor i=1,4,1 do\r\n"
     " -- last index of weapon slot images is a blank\r\n"
     "\tif self.progressRegistry :getChild(\"SuitLoadouts\\\\\" .. self.suitNames[self.currentSelectedSuit] .. \"\\\\AuxWeapon\"..i):isValid() then\r\n"
     "\t\tself.suitSlots[i] = self.progressRegistry :getChild(\"SuitLoadouts\\\\\" .. self.suitNames[self.currentSelectedSuit] .. \"\\\\AuxWeapon\"..i):getValueAsNum() --6 -- last index of melee slot images is a blank\r\n"
     "\telse\r\n"
     "\t\tself.suitSlots[i] = nil\r\n"
     "\tend\r\n"
     "\r\n"
     "\tend\r\n"
     "\tlocal meleeLimit = 1\r\n"
     "\t\r\n"
     "\tfor i=5,5 + meleeLimit,1 do\r\n"
     "\t\tself.suitSlots[i] = self.progressRegistry :getChild(\"SuitLoadouts\\\\\" .. self.suitNames[self.currentSelectedSuit] .. \"\\\\Melees\"):getChildAt(i-5):getValueAsNum()\r\n"
     "\tend\r\n"
     "\t\r\n"
     "\t\r\n"
     "\t-- lock the appropriate slots\r\n"
     "\tif self.suitNames[self.currentSelectedSuit] == \"WarMachine\" then -- warmachine\r\n"
     "\t\tself:unlockAllSlots()\r\n"
     "\t\tself:lockSlot(self:remapWeaponSlots(1),true, _G.AuxWpnBaseTypeEnum.WMChainGun)\r\n"
     "\telseif self.suitNames[self.currentSelectedSuit] == \"M5IronManMark5\" then -- suitcase suit\r\n"
     "\t\tself:unlockAllSlots()\r\n"
     "\t\tself:lockSlot(3,true, _G.AuxWpnBaseTypeEnum.IMRepulsor)\r\n"
     "\t\tself:lockSlot(2,true)\r\n"
     "\t\tself:lockSlot(4,true)\r\n"
     "\telse -- iron man\r\n"
     "\t\tself:unlockAllSlots()\r\n"
     "\t\tself:lockSlot(self:remapWeaponSlots(3),true, _G.AuxWpnBaseTypeEnum.IMRepulsor)\r\n"
     "\tend\r\n"
     "\r\n",
     "end\r\n",
     "\tself.suitSlots = {}\r\n"
     "\tlocal n=self.suitNames[self.currentSelectedSuit]\r\n"
     "\tlocal k=\"SuitLoadouts\\\\\"..(n==\"M5IronManMark5\" and \"IronManMark5Walmart\" or n)\r\n"
     "\tfor i=1,4,1 do\r\n"
     "\t\tlocal c=self.progressRegistry:getChild(k..\"\\\\AuxWeapon\"..i)\r\n"
     "\t\tif c:isValid() then self.suitSlots[i]=c:getValueAsNum() else self.suitSlots[i]=nil end\r\n"
     "\tend\r\n"
     "\tfor i=5,6,1 do\r\n"
     "\t\tself.suitSlots[i]=self.progressRegistry:getChild(k..\"\\\\Melees\"):getChildAt(i-5):getValueAsNum()\r\n"
     "\tend\r\n"
     "\tself:unlockAllSlots()\r\n"
     "\tif n==\"WarMachine\" then\r\n"
     "\t\tself:lockSlot(self:remapWeaponSlots(1),true,_G.AuxWpnBaseTypeEnum.WMChainGun)\r\n"
     "\telse\r\n"
     "\t\tself:lockSlot(self:remapWeaponSlots(3),true,_G.AuxWpnBaseTypeEnum.IMRepulsor)\r\n"
     "\tend\r\n",
     1},
    // ...and saves changes to it.
    {"\t\r\n",
     "\t-- GOD THESE ENUMS ARE FUCKED...\r\n"
     "\t-- hard wiring them..\r\n"
     "\tlocal prefix = \"IM\"\r\n"
     "\tif self.suitNames[self.currentSelectedSuit] == \"WarMachine\" then\r\n"
     "\t\tprefix = \"WM\"\r\n"
     "\tend\r\n"
     "\t\r\n"
     "\tlocal suitLoadoutRegKey = self.progressRegistry :getChild( \"SuitLoadouts\\\\\" .. self.suitNames[self.currentSelectedSuit] )",
     "\r\n",
     "\tlocal n=self.suitNames[self.currentSelectedSuit]\r\n"
     "\tlocal prefix=\"IM\"\r\n"
     "\tif n==\"WarMachine\" then prefix=\"WM\" end\r\n"
     "\tif n==\"M5IronManMark5\" then n=\"IronManMark5Walmart\" end\r\n"
     "\tlocal suitLoadoutRegKey=self.progressRegistry:getChild(\"SuitLoadouts\\\\\"..n)",
     1},
}};

inline std::string Original(const Rewrite& rewrite) {
  std::string text(rewrite.before);
  text += rewrite.target;
  text += rewrite.after;
  return text;
}

inline std::string Rewritten(const Rewrite& rewrite) {
  std::string text(rewrite.before);
  text += rewrite.replacement;
  text.append(rewrite.target.size() - rewrite.replacement.size(), ' ');
  text += rewrite.after;
  return text;
}

inline std::size_t Count(std::string_view text, std::string_view needle) {
  std::size_t count = 0;
  for (std::size_t at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

}  // namespace mark_5_suitcase_detail

// Lifts the five blocks in place, all or none. The text keeps its length whatever the result.
inline Mark5SuitcaseResult UnlockMark5Suitcase(std::string& text) {
  using namespace mark_5_suitcase_detail;
  bool shipped = true;
  bool rewritten = true;
  for (const Rewrite& rewrite : kRewrites) {
    const std::size_t originals = Count(text, Original(rewrite));
    shipped = shipped && originals == rewrite.count;
    rewritten = rewritten && originals == 0 && Count(text, Rewritten(rewrite)) == rewrite.count;
  }
  if (!shipped) return rewritten ? Mark5SuitcaseResult::kAlreadyUnlocked : Mark5SuitcaseResult::kMissing;
  for (const Rewrite& rewrite : kRewrites) {
    const std::string original = Original(rewrite);
    const std::string replacement = Rewritten(rewrite);
    for (std::size_t at = text.find(original); at != std::string::npos;
         at = text.find(original, at + replacement.size())) {
      text.replace(at, original.size(), replacement);
    }
  }
  return Mark5SuitcaseResult::kUnlocked;
}

}  // namespace iron_man_2
