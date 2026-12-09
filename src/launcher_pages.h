#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "trg/launcher.h"

#include "achievement_list.h"
#include "game_files.h"
#include "graphics_adapters.h"
#include "page_icons.h"
#include "platform.h"
#include "play_gate.h"

// The launcher's pages that depend only on settings and the machine description handed to them, so the headless tests
// draw the same code the launcher does.
namespace iron_man_2 {

inline constexpr const char* kAuthorUrl = "https://github.com/saulob";
inline constexpr const char* kRepositoryUrl = "https://github.com/saulob/iron-man-2-recompiled";
inline constexpr const char* kSponsorUrl = "https://github.com/sponsors/saulob";

struct LauncherPageSpec {
  LauncherPage page;
  const char* name;
  const char* blurb;
};

inline constexpr std::array<LauncherPageSpec, 8> kLauncherPages = {{
    {LauncherPage::kPlay, "Play", "Check the game files and start playing."},
    {LauncherPage::kDisplay, "Display", "Window, monitor and how the picture fits your screen."},
    {LauncherPage::kGraphics, "Graphics", "Graphics card, render resolution, anti-aliasing and texture filtering."},
    {LauncherPage::kGameplay, "Gameplay", "Language, intro and on-screen information."},
    {LauncherPage::kControls, "Controls", "Controller and keyboard."},
    {LauncherPage::kAchievements, "Achievements", "Your achievements on this PC."},
    {LauncherPage::kBugReport, "Bug Report", "Report a problem and send it with one game log."},
    {LauncherPage::kAbout, "About", "About this port, and where your files and settings live."},
}};

// Red and gold for what the player acts on; the status cards keep TRG's own colors.
trg::Theme LauncherTheme();

// ReXGlue sends Shift as a key without ImGuiMod_Shift, which Shift+Tab reads.
void ForwardShiftModifier(ImGuiIO& io);

// PLAY saves first, so a failed save keeps the launcher open.
void ConfigureLauncherFooter(trg::LauncherConfig& config);

trg::PlayCheck PlayCheckFor(PlayBlock block);

struct PlayPageInfo {
  GameFiles::State files = GameFiles::kMissing;
  bool can_start = false;  // the compiled game can be started
  std::filesystem::path game_dir;
  std::string failure_title;
  std::string failure_text;
  std::string failure_identity;  // Title ID, Media ID, version and SHA-256; never translated
};

enum class PlayPageAction { kNone, kInstallImage, kUseFolder };

PlayPageAction DrawPlayPage(trg::Ui& ui, const PlayPageInfo& info, trg::Task& install);

using AchievementIcon = std::function<ImTextureID(const rex::Achievement&)>;

// `entries` is null when the installed game files hold no readable achievements.
void DrawAchievementsPage(trg::Ui& ui, bool installed, const std::vector<AchievementEntry>* entries,
                          const AchievementIcon& icon);

void DrawDisplayPage(trg::Ui& ui, const std::vector<MonitorInfo>& monitors);
// `detecting`: the card list is still being found, so an empty list is not yet "no card".
void DrawGraphicsPage(trg::Ui& ui, const std::vector<GraphicsAdapter>& adapters, bool detecting = false);
void DrawGameplayPage(trg::Ui& ui);
void DrawControlsPage(trg::Ui& ui);

struct AboutPageInfo {
  std::filesystem::path game_dir;
  std::filesystem::path user_dir;
  std::filesystem::path settings_file;
  std::filesystem::path logs_dir;
  const char* user_folder_help = "";
  std::string runtime_fingerprint;
};

void DrawAboutPage(trg::Ui& ui, const AboutPageInfo& info);

}  // namespace iron_man_2
