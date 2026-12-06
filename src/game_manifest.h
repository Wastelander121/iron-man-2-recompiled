#pragma once

#include <array>
#include <cstdint>

namespace iron_man_2::manifest {

inline constexpr uint32_t kTitleId = 0x53450836;
inline constexpr uint32_t kMediaId = 0x2DF670B9;
inline constexpr uint32_t kImageBase = 0x82000000;
inline constexpr uint32_t kEntryPoint = 0x82434F98;
inline constexpr char kXexName[] = "default.xex";
inline constexpr uint64_t kXexSize = 9285632;
inline constexpr std::array<uint8_t, 32> kXexSha256 = {
    0xEA, 0x03, 0x53, 0xA9, 0x57, 0xD3, 0xC7, 0x36, 0x75, 0x44, 0x13, 0x16, 0x05, 0xD3, 0xEE, 0xDF,
    0x04, 0xFA, 0x1A, 0x29, 0x11, 0xA9, 0x44, 0x65, 0xE9, 0x3F, 0x3F, 0x68, 0x8A, 0x6F, 0x9A, 0x3C,
};

// The supported build as the diagnostics compare other builds with it; only the XEX SHA-256 makes a build supported.
inline constexpr uint32_t kVersion = 0x00000001;
inline constexpr uint32_t kBaseVersion = 0x00000001;
inline constexpr uint32_t kImageSize = 0x00AD0000;
inline constexpr uint32_t kPeTimestamp = 0x4B834F46;

struct ImportLibrary {
  const char* name;
  uint32_t version;
  uint32_t min_version;
  uint32_t records;
};
inline constexpr ImportLibrary kImportLibraries[] = {
    {"xam.xex", 0x20247000, 0x2022FB00, 116},
    {"xboxkrnl.exe", 0x20247000, 0x2022FB00, 269},
};
// SHA-256 of "name:ORD,ORD,...;..." over each library's distinct ordinals, in header order.
inline constexpr char kImportOrdinalsSha256[] = "982D8B3AB33B2C6CD3FECD454AAC08CC4256B6B2BB6220D007784D74D8B83D10";

struct CodeSection {
  const char* name;
  uint32_t address;
  uint32_t size;
  const char* sha256;
};
inline constexpr CodeSection kCodeSections[] = {
    {".text", 0x821A0000, 0x0069F5C4, "1F393AD850846F9D0D6C2EA4E83CC0E632DFCEFFED153C7902A98954BB513850"},
    {"PSFD00", 0x8283F600, 0x000050F4, "2C1A5833E4D5521361946AC737E15EA2AA5CE6AF1A36581CC2A8DEFA2C8F3AB2"},
};

struct RequiredFile {
  const char* path;
  uint64_t size;
};

inline constexpr RequiredFile kRequiredFiles[] = {
    {"AttractMode.usm", 1226784},
    {"BMC_3E_pc_screens.usm", 24740288},
    {"BMC_4C_screens.usm", 30900640},
    {"Credits.usm", 130401984},
    {"DVD_ArmigerAudio.pkg", 1310720},
    {"DVD_CoreGameCode_Release.pkg", 1572864},
    {"DVD_CoreGameCode_ReleaseFinal.pkg", 1572864},
    {"DVD_CrimsonDynamoAudio.pkg", 1769472},
    {"DVD_GlobalAudio.pkg", 786432},
    {"DVD_GlobalParticles.pkg", 4915200},
    {"DVD_HQFrontEnd.pkg", 299139072},
    {"DVD_IronManClassic.pkg", 5308416},
    {"DVD_IronManExtremis.pkg", 4915200},
    {"DVD_IronManGranov.pkg", 5570560},
    {"DVD_IronManMK5Player.pkg", 6422528},
    {"DVD_IronManMark2.pkg", 4980736},
    {"DVD_IronManMark3.pkg", 5177344},
    {"DVD_IronManMark4.pkg", 4390912},
    {"DVD_IronManMark5Walmart.pkg", 5144576},
    {"DVD_IronManMark6.pkg", 3801088},
    {"DVD_IronManPlayer.pkg", 6291456},
    {"DVD_IronManPlayerIGCWeapons.pkg", 229376},
    {"DVD_IronManSilverCenturion.pkg", 5537792},
    {"DVD_IronManUltimate.pkg", 5341184},
    {"DVD_M01A.pkg", 300875776},
    {"DVD_M01B.pkg", 513081344},
    {"DVD_M02A.pkg", 519798784},
    {"DVD_M02B.pkg", 385056768},
    {"DVD_M03A.pkg", 478052352},
    {"DVD_M03B.pkg", 550600704},
    {"DVD_M04A.pkg", 519208960},
    {"DVD_M05A.pkg", 357498880},
    {"DVD_M06A.pkg", 332529664},
    {"DVD_M07A.pkg", 617250816},
    {"DVD_M08A.pkg", 549257216},
    {"DVD_M5IronManMark5.pkg", 5144576},
    {"DVD_MeleeBruteForce.pkg", 360448},
    {"DVD_MeleeKungFu.pkg", 360448},
    {"DVD_MeleeMCMAP.pkg", 294912},
    {"DVD_MeleeMuayThai.pkg", 360448},
    {"DVD_MeleeSuperSoldier.pkg", 360448},
    {"DVD_MeleeYancyStreet.pkg", 360448},
    {"DVD_Render.pkg", 393216},
    {"DVD_RenderUtils.pkg", 557056},
    {"DVD_Shaders.pkg", 425984},
    {"DVD_StringTables.pkg", 622592},
    {"DVD_SuitUpIronManMark2.pkg", 9371648},
    {"DVD_SuitUpIronManMark3.pkg", 9502720},
    {"DVD_SuitUpIronManMark4.pkg", 9502720},
    {"DVD_SuitUpIronManMark6.pkg", 9601024},
    {"DVD_SuitUpWarMachine.pkg", 7471104},
    {"DVD_UI_Global.pkg", 1179648},
    {"DVD_UI_HUD.pkg", 1572864},
    {"DVD_WarMachine.pkg", 6619136},
    {"DVD_WarMachinePlayer.pkg", 6488064},
    {"DVD_WarMachinePlayerIGCWeapons.pkg", 294912},
    {"FMV_BMC_1A.usm", 134340608},
    {"FMV_BMC_2A.usm", 32376128},
    {"FMV_BMC_3A.usm", 63377120},
    {"FMV_BMC_3C.usm", 34292928},
    {"FMV_BMC_3F.usm", 63227360},
    {"FMV_BMC_4A.usm", 22031392},
    {"FMV_BMC_6A.usm", 31116096},
    {"FMV_BMC_7A.usm", 70835552},
    {"FMV_IMC_4D2.usm", 21898336},
    {"FMV_IMC_7E.usm", 27548992},
    {"FMV_IMC_8F.usm", 52056960},
    {"FMV_IMC_8F_2.usm", 22354368},
    {"FrontEnd.usm", 16049312},
    {"default.xex", 9285632},
    {"logo_SEGA.usm", 12390880},
    {"logo_criware.usm", 1392064},
    {"logo_havok.usm", 1569312},
    {"logo_marvel.usm", 16024416},
    {"nxeart", 626688},
};

}  // namespace iron_man_2::manifest
