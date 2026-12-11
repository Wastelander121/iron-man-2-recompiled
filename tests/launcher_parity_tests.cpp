// Launcher parity: the launcher's own pages, footer, hotkeys, saved settings, graphics card selection and in-game
// readouts, run against the production code with an ImGui context that has no window and no renderer.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#endif

#include <imgui.h>
#include <imgui_internal.h>

#include "settings_fixture.h"
#include <rex/ppc/hook.h>
#include <rex/ui/achievement_toast_text.h>
#include <rex/ui/ui_event.h>
#include "ui/overlay/achievement_toast_policy.h"

#include "trg/launcher.h"
#include "trg/layout.h"
#include "trg/platform.h"

#include "achievement_toast_settings.h"
#include "app_settings.h"
#include "aspect_ratio.h"
#include "controller_glyphs.h"
#include "corner_overlay.h"
#include "dpi.h"
#include "frame_counter.h"
#include "frame_rate.h"
#include "frame_sampler.h"
#include "graphics_adapters.h"
#include "incident_page.h"
#include "render_resolution.h"
#include "keybinds.h"
#include "language.h"
#include "launcher.h"
#include "launcher_pages.h"
#include "launcher_quit.h"
#include "localization/active_language.h"
#include "localization/ui_text.h"
#include "page_icons.h"
#include "platform.h"
#include "play_gate.h"
#include "presentation_setting.h"
#include "relaunch_command.h"
#include "report_history.h"
#include "setting_access.h"
#include "setting_migration.h"
#include "settings.h"
#include "skip_intro.h"
#include "test_isolation.h"
#include "updater/update_ui.h"
#include "user_data.h"
#include "window_size.h"
#include "window_title.h"

// The guest originals behind the host hooks this executable links; nothing here runs guest code.
REX_EXTERN(__imp__sub_8241E0A0) {}
REX_EXTERN(__imp__sub_82416DD8) {}
REX_EXTERN(__imp__sub_823B5318) {}
REX_EXTERN(__imp__sub_82306688) {}

namespace {

using namespace iron_man_2;
namespace isolation = iron_man_2::test_isolation;
namespace fs = std::filesystem;

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* expression, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, expression);
  }
}
#define EXPECT(condition) Expect(static_cast<bool>(condition), #condition, __LINE__)

const std::string kWindowUnits = std::string("iron_man_2.window_size_units = \"physical\"\n");

bool Has(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }

const std::vector<GraphicsAdapter> kCards = {{0, "Test Card Alpha", 0x10de, 0x2684, 0x1001},
                                             {1, "Test Card Beta", 0x8086, 0xa780, 0x2002}};

const std::vector<MonitorInfo> TestMonitors() {
  std::vector<MonitorInfo> monitors(2);
  monitors[0].width = 1920;
  monitors[0].height = 1080;
  monitors[0].primary = true;
  monitors[1].width = 2560;
  monitors[1].height = 1440;
  return monitors;
}

std::vector<std::string> WatchedKeys() {
  std::vector<std::string> keys = {kGraphicsAdapterSetting, "monitor", "window_width", "window_height", "fullscreen",
                                   "iron_man_2_aspect_ratio", std::string(kLetterboxSetting),
                                   std::string(kFrameRateSetting), "resolution_scale",
                                   "swap_post_effect", "native_2x_msaa", "anisotropic_override", kLanguageSetting,
                                   std::string(kSkipIntroSetting), "iron_man_2_show_fps",
                                   "iron_man_2_show_render_resolution", "iron_man_2_show_frame_counter",
                                   "iron_man_2_achievement_notifications", "iron_man_2_subtitles", "mnk_mode", "detailed_logging",
                                   "iron_man_2_launcher", "iron_man_2_modern_button_prompts"};
  for (std::string_view key : kVsyncOffSettings) {
    keys.emplace_back(key);
  }
  for (const KeyboardAction& action : kKeyboardActions) {
    keys.emplace_back(action.key);
  }
  return keys;
}

std::set<std::string> g_translated;

const char* CaptureText(const char* english) {
  g_translated.insert(english);
  return Tr(english);
}

struct Folders {
  fs::path game, user, logs, settings, shipped;
};

Folders MakeFolders(isolation::TestSandbox& sandbox, std::string_view player_settings) {
  const fs::path root = sandbox.NewDir("im2_launcher_parity");
  Folders folders{root / "game", root / "user", root / "logs", root / "user" / "settings.toml",
                  root / "iron_man_2.toml"};
  std::error_code ec;
  fs::create_directories(folders.game, ec);
  fs::create_directories(folders.user, ec);
  sandbox.Write(folders.shipped, isolation::ReadText(fs::path(IM2_REPO_ROOT) / "config/iron_man_2.toml"));
  if (!player_settings.empty()) {
    sandbox.Write(folders.settings, player_settings);
  }
  return folders;
}

std::vector<AchievementEntry> TestAchievements(int count) {
  std::vector<AchievementEntry> entries;
  for (int i = 0; i < count; ++i) {
    AchievementEntry entry;
    entry.info.id = uint32_t(i + 1);
    entry.info.label = "Test trophy " + std::to_string(i + 1);
    entry.info.description = "Test trophy earned";
    entry.info.unachieved_description = "Test trophy locked";
    entry.info.gamerscore = 10;
    entry.unlocked = i % 2 == 0;
    entries.push_back(entry);
  }
  return entries;
}

struct Screen {
  float width = 1280.0f;
  float height = 720.0f;
  float density = 1.0f;
};

// The launcher as launcher.cpp assembles it, minus the pages that need the game files, the runtime or the network.
class Fixture {
 public:
  explicit Fixture(const Folders& folders, Screen screen = {}) : folders_(folders), screen_(screen) {
    context_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.DisplaySize = ImVec2(screen.width, screen.height);
    io.DeltaTime = 1.0f / 60.0f;
    trg::Fonts fonts = trg::LoadSystemFonts(trg::layout::kTextBody);
    if (!fonts.regular) {
      io.Fonts->AddFontDefault();
    }

    settings.Capture(folders.settings, folders.shipped);
    trg::SetTranslator(&CaptureText);
    trg::SetOpenHandler([this](const std::string& target) { opened.push_back(target); });

    trg::LauncherConfig config;
    config.settings = &settings;
    ConfigureLauncherFooter(config);
    config.fonts = fonts;
    config.render_scale = screen.density;
    config.branding.title = "IRON MAN 2";
    config.branding.subtitle.clear();
    config.branding.subtitle_segments = {{"BY SAULOB", kAuthorUrl}};
    config.sponsor = {"Sponsor on GitHub", kSponsorUrl, {}};
    config.on_save_result = [this](bool ok) { ok ? ++saves : ++failed_saves; };
    config.can_play = [this] { return PlayCheckFor(EvaluatePlayGate(installing, files, guest)); };

    for (const LauncherPageSpec& spec : kLauncherPages) {
      config.pages.push_back(MakePage(spec));
    }
    launcher = std::make_unique<trg::Launcher>(std::move(config));
    Frames(3);
  }

  ~Fixture() {
    launcher.reset();
    for (ImTextureData* texture : ImGui::GetPlatformIO().Textures) {
      texture->SetTexID(ImTextureID_Invalid);
      texture->SetStatus(ImTextureStatus_Destroyed);
    }
    ImGui::DestroyContext(context_);
    trg::SetOpenHandler(nullptr);
    trg::SetTranslator(nullptr);
    localization::SetActiveLanguage(kLanguageDefault);
  }

  Fixture(const Fixture&) = delete;
  Fixture& operator=(const Fixture&) = delete;

  void Frame() {
    localization::SetActiveLanguage(settings.Get(kLanguageSetting, kLanguageDefault));
    ImGui::NewFrame();
    ForwardShiftModifier(ImGui::GetIO());
    const trg::Result result = launcher->Frame();
    if (banner && result == trg::Result::kNone) {
      const auto action = trg::update::DrawUpdateBanner(*banner, launcher->config().theme, launcher->config().fonts);
      if (action != trg::update::UpdateUiAction::kNone) {
        banner_actions.push_back(action);
      }
    }
    if (result == trg::Result::kPlay) {
      ++plays;
    } else if (result == trg::Result::kQuit &&
               LauncherQuitAllowed(ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
      ++quits;
    }
    ImGui::Render();
    for (ImTextureData* texture : ImGui::GetPlatformIO().Textures) {
      if (texture->Status == ImTextureStatus_WantCreate) {
        texture->SetTexID(ImTextureID(1));
        texture->SetStatus(ImTextureStatus_OK);
      } else if (texture->Status == ImTextureStatus_WantUpdates) {
        texture->SetStatus(ImTextureStatus_OK);
      } else if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 0) {
        texture->SetTexID(ImTextureID_Invalid);
        texture->SetStatus(ImTextureStatus_Destroyed);
      }
    }
  }

  void Frames(int count) {
    for (int i = 0; i < count; ++i) {
      Frame();
    }
  }

  void Down(ImGuiKey key) { ImGui::GetIO().AddKeyEvent(key, true); }
  void Up(ImGuiKey key) { ImGui::GetIO().AddKeyEvent(key, false); }

  void Tap(ImGuiKey key) {
    Down(key);
    Frames(2);
    Up(key);
    Frames(3);
  }

  void ShiftTab() {
    Down(ImGuiKey_LeftShift);
    Frames(3);
    Tap(ImGuiKey_Tab);
    Up(ImGuiKey_LeftShift);
    Frames(3);
  }

  void Click(ImVec2 position) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(position.x, position.y);
    Frames(2);
    io.AddMouseButtonEvent(0, true);
    Frames(2);
    io.AddMouseButtonEvent(0, false);
    Frames(3);
  }

  ImGuiID HoveredAt(ImVec2 position) {
    ImGui::GetIO().AddMousePosEvent(position.x, position.y);
    Frames(2);
    return ImGui::GetCurrentContext()->HoveredIdPreviousFrame;
  }

  // The clickable items of an area, with the middle of the span each one was found over.
  std::vector<ImVec2> Targets(ImVec2 min, ImVec2 max, float step_x, float step_y) {
    std::map<ImGuiID, std::pair<ImVec2, ImVec2>> found;
    std::vector<ImGuiID> order;
    for (float y = min.y; y < max.y; y += step_y) {
      for (float x = min.x; x < max.x; x += step_x) {
        const ImGuiID id = HoveredAt({x, y});
        if (!id) {
          continue;
        }
        auto [it, added] = found.try_emplace(id, ImVec2(x, y), ImVec2(x, y));
        if (added) {
          order.push_back(id);
        }
        it->second.second = ImVec2(std::max(it->second.second.x, x), std::max(it->second.second.y, y));
      }
    }
    std::vector<ImVec2> targets;
    for (ImGuiID id : order) {
      const auto& [first, last] = found.at(id);
      targets.push_back({(first.x + last.x) * 0.5f, (first.y + last.y) * 0.5f});
    }
    ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    Frames(2);
    return targets;
  }

  bool PopupOpen() const { return ImGui::GetCurrentContext()->OpenPopupStack.Size > 0; }

  ImGuiWindow* Popup() const {
    return PopupOpen() ? ImGui::GetCurrentContext()->OpenPopupStack.back().Window : nullptr;
  }

  ImGuiWindow* Window(std::string_view part) const {
    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
      if (window->WasActive && std::string_view(window->Name).find(part) != std::string_view::npos) {
        return window;
      }
    }
    return nullptr;
  }

  int Page(std::string_view name) const { return launcher->FindPage(name); }

  void Show(std::string_view name) {
    launcher->GoToPage(Page(name));
    Frames(4);
  }

  std::map<std::string, std::string> Snapshot() const {
    std::map<std::string, std::string> values;
    for (const std::string& key : WatchedKeys()) {
      values[key] = settings.Get(key);
    }
    return values;
  }

  GameSettings settings;
  std::unique_ptr<trg::Launcher> launcher;
  std::vector<std::string> opened;
  std::set<int> icon_sizes;
  int plays = 0;
  int quits = 0;
  int saves = 0;
  int failed_saves = 0;
  bool installing = false;
  bool guest = true;
  GameFiles::State files = GameFiles::kReady;
  std::string install_failure;
  std::string install_failure_text;
  int image_installs = 0;
  int folder_installs = 0;
  std::vector<GraphicsAdapter> cards = kCards;
  std::vector<AchievementEntry> achievements = TestAchievements(3);
  bool achievements_readable = true;
  int icon_requests = 0;
  std::optional<trg::update::UpdateSnapshot> banner;
  std::vector<trg::update::UpdateUiAction> banner_actions;

 private:
  trg::Page MakePage(const LauncherPageSpec& spec) {
    trg::Page page;
    page.name = spec.name;
    page.blurb = spec.blurb;
    page.icon = [this, id = spec.page](int pixels) {
      if (icon_sizes.insert(pixels).second) {
        EXPECT(RenderPageIcon(id, pixels).size() == size_t(pixels) * size_t(pixels) * 4);
      }
      return ImTextureID{};
    };
    switch (spec.page) {
      case LauncherPage::kPlay:
        page.draw = [this](trg::Ui& ui) {
          const PlayPageInfo info{files, guest, folders_.game, install_failure, install_failure_text};
          const PlayPageAction action = DrawPlayPage(ui, info, install_task_);
          image_installs += action == PlayPageAction::kInstallImage;
          folder_installs += action == PlayPageAction::kUseFolder;
        };
        break;
      case LauncherPage::kAchievements:
        page.draw = [this](trg::Ui& ui) {
          DrawAchievementsPage(ui, files == GameFiles::kReady, achievements_readable ? &achievements : nullptr,
                               [this](const rex::Achievement&) {
                                 ++icon_requests;
                                 return ImTextureID{};
                               });
        };
        break;
      case LauncherPage::kBugReport:
        page.draw = [this](trg::Ui& ui) {
          if (!incidents_) {
            incidents_ = std::make_unique<IncidentPage>(IncidentPage::Places{folders_.logs, {}, folders_.user, {}});
          }
          incidents_->Draw(ui, {"0.0.1", "Iron Man 2", "Windows", "Test OS", "ReXGlue SDK 0.10.0"});
        };
        break;
      case LauncherPage::kDisplay:
        page.draw = [](trg::Ui& ui) {
          static const std::vector<MonitorInfo> monitors = TestMonitors();
          DrawDisplayPage(ui, monitors);
        };
        break;
      case LauncherPage::kGraphics:
        page.draw = [this](trg::Ui& ui) { DrawGraphicsPage(ui, cards); };
        break;
      case LauncherPage::kGameplay:
        page.draw = DrawGameplayPage;
        break;
      case LauncherPage::kControls:
        page.draw = DrawControlsPage;
        break;
      case LauncherPage::kAbout:
        page.draw = [this](trg::Ui& ui) {
          DrawAboutPage(ui, {folders_.game, folders_.user, folders_.settings, folders_.logs,
                             UserDataFolderHelp(UserDataOutcome::kPortable), std::string(64, 'a')});
        };
        break;
    }
    return page;
  }

  Folders folders_;
  Screen screen_;
  ImGuiContext* context_ = nullptr;
  trg::Task install_task_;
  std::unique_ptr<IncidentPage> incidents_;
};

bool Inside(const ImRect& rect, ImVec2 point) {
  return point.x >= rect.Min.x - 1 && point.x <= rect.Max.x + 1 && point.y >= rect.Min.y - 1 &&
         point.y <= rect.Max.y + 1;
}

// The focused item's centre is on screen and inside every window that holds it.
bool FocusVisible() {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  ImGuiWindow* window = g.NavWindow;
  if (!window || !g.NavId) {
    return false;
  }
  const ImVec2 centre = ImGui::WindowRectRelToAbs(window, window->NavRectRel[ImGuiNavLayer_Main]).GetCenter();
  if (!Inside(ImRect(ImVec2(0, 0), g.IO.DisplaySize), centre)) {
    return false;
  }
  for (; window; window = (window->Flags & ImGuiWindowFlags_ChildWindow) ? window->ParentWindow : nullptr) {
    if (!Inside(window->InnerClipRect, centre)) {
      return false;
    }
  }
  return true;
}

// Walks every item Tab reaches, entering child windows with Space and leaving them with Escape.
class Crawl {
 public:
  explicit Crawl(Fixture& fixture) : fixture_(fixture) {}

  std::function<void()> leaf;
  int visited = 0;
  int hidden = 0;
  int children = 0;

  void Run() {
    fixture_.Tap(ImGuiKey_Tab);
    Walk(0);
  }

 private:
  static ImGuiWindow* ChildFor(ImGuiID id) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (ImGuiWindow* window : g.Windows) {
      if (window->WasActive && window->ChildId == id && window->ParentWindow == g.NavWindow) {
        return window;
      }
    }
    return nullptr;
  }

  void Walk(int depth) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    std::set<ImGuiID> seen;
    const ImGuiID entry = depth ? g.NavId : 0;
    for (int step = 0; step < 120; ++step) {
      const ImGuiID id = g.NavId;
      if (id) {
        if (!seen.insert(id).second) {
          if (id == entry && !FocusVisible()) {
            ++hidden;
          }
          return;
        }
        ImGuiWindow* const window = g.NavWindow;
        if (ChildFor(id)) {
          if (depth < 4) {
            fixture_.Tap(ImGuiKey_Space);
            if (g.NavWindow != window) {
              ++children;
              Walk(depth + 1);
              for (int back = 0; back < 4 && g.NavWindow != window; ++back) {
                fixture_.Tap(ImGuiKey_Escape);
              }
              if (g.NavWindow != window) {
                return;
              }
            }
          }
        } else {
          ++visited;
          if (id != entry && !FocusVisible()) {
            ++hidden;
            std::printf("  focus outside the view in %s\n", window->Name);
          }
          if (leaf) {
            leaf();
          }
        }
      }
      fixture_.Tap(ImGuiKey_Tab);
    }
  }

  Fixture& fixture_;
};

// A press that neither changed a setting nor opened anything may have collapsed a section: press again to restore it.
void PressAndKeepSections(Fixture& fixture) {
  const auto before = fixture.Snapshot();
  const size_t opened = fixture.opened.size();
  const int saves = fixture.saves;
  const int quits = fixture.quits;
  const int plays = fixture.plays;
  fixture.Tap(ImGuiKey_Space);
  if (!fixture.PopupOpen() && !fixture.launcher->capturing_key() && fixture.Snapshot() == before &&
      fixture.opened.size() == opened && fixture.saves == saves && fixture.quits == quits &&
      fixture.plays == plays) {
    fixture.Tap(ImGuiKey_Space);
  }
}

struct PageWalk {
  std::set<std::string> changed;
  int visited = 0;
  int hidden = 0;
  int captures = 0;
  int popups = 0;
};

// Activates every item the keyboard reaches on one page and undoes what it changed.
PageWalk ActivatePage(Fixture& fixture, std::string_view name) {
  PageWalk walk;
  fixture.Show(name);
  const int page = fixture.Page(name);
  Crawl crawl(fixture);
  crawl.leaf = [&] {
    const ImGuiWindow* window = ImGui::GetCurrentContext()->NavWindow;
    if (!window || Has(window->Name, "##sidebar")) {
      return;
    }
    const auto before = fixture.Snapshot();
    PressAndKeepSections(fixture);
    if (fixture.launcher->capturing_key()) {
      ++walk.captures;
      fixture.Tap(walk.captures == 1 ? ImGuiKey_J : ImGuiKey_Escape);
      if (fixture.launcher->capturing_key()) {
        fixture.Tap(ImGuiKey_Escape);
      }
    } else if (fixture.PopupOpen()) {
      ++walk.popups;
      if (!(fixture.Popup()->Flags & ImGuiWindowFlags_Modal)) {
        fixture.Tap(ImGuiKey_DownArrow);
        fixture.Tap(ImGuiKey_Space);
        if (fixture.Snapshot() == before && fixture.PopupOpen()) {
          fixture.Tap(ImGuiKey_UpArrow);
          fixture.Tap(ImGuiKey_Space);
        }
      }
      if (fixture.PopupOpen()) {
        fixture.Tap(ImGuiKey_Escape);
      }
    }
    for (const auto& [key, value] : fixture.Snapshot()) {
      if (value != before.at(key)) {
        walk.changed.insert(key);
        fixture.settings.Set(key, before.at(key));
      }
    }
    if (fixture.launcher->page() != page) {
      fixture.launcher->GoToPage(page);
    }
    fixture.Frames(2);
  };
  crawl.Run();
  walk.visited = crawl.visited;
  walk.hidden = crawl.hidden;
  return walk;
}

bool Changed(const PageWalk& walk, std::initializer_list<std::string_view> keys) {
  bool all = true;
  for (std::string_view key : keys) {
    if (!walk.changed.count(std::string(key))) {
      std::printf("  not reached by keyboard: %.*s\n", static_cast<int>(key.size()), key.data());
      all = false;
    }
  }
  return all;
}

void TestPageList() {
  std::printf("tabs, order and icons\n");
  const char* names[] = {"Play", "Display", "Graphics", "Gameplay", "Controls", "Achievements", "Bug Report", "About"};
  EXPECT(kLauncherPages.size() == std::size(names));
  std::set<std::vector<uint8_t>> images;
  for (size_t i = 0; i < kLauncherPages.size(); ++i) {
    EXPECT(std::string_view(kLauncherPages[i].name) == names[i]);
    EXPECT(*kLauncherPages[i].blurb);
    images.insert(RenderPageIcon(kLauncherPages[i].page, 32));
  }
  EXPECT(images.size() == kLauncherPages.size());
  const std::pair<float, int> sizes[] = {{1.0f, 21}, {1.5f, 32}, {2.25f, 47}};
  for (const auto& [scale, pixels] : sizes) {
    EXPECT(int(trg::layout::kSidebarIcon * scale + 0.5f) == pixels);
    for (const LauncherPageSpec& spec : kLauncherPages) {
      const std::vector<uint8_t> rgba = RenderPageIcon(spec.page, pixels);
      EXPECT(rgba.size() == size_t(pixels) * size_t(pixels) * 4);
    }
  }
}

void TestPlayGateAndHotkeys(isolation::TestSandbox& sandbox) {
  std::printf("Play gate, Enter, controller Start, Escape, Ctrl+S and held keys\n");
  const Folders folders = MakeFolders(sandbox, "");
  for (const bool installing : {false, true}) {
    for (const GameFiles::State files :
         {GameFiles::kReady, GameFiles::kMissing, GameFiles::kIncomplete, GameFiles::kUnsupported}) {
      for (const bool guest : {false, true}) {
        const bool allowed = !installing && files == GameFiles::kReady && guest;
        EXPECT(PlayCheckFor(EvaluatePlayGate(installing, files, guest)).ok == allowed);
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_GamepadStart}) {
          Fixture fixture(folders);
          fixture.installing = installing;
          fixture.files = files;
          fixture.guest = guest;
          fixture.Show("Display");
          fixture.Tap(key);
          EXPECT(fixture.plays == (allowed ? 1 : 0));
          EXPECT(fixture.quits == 0);
          if (!allowed) {
            EXPECT(fixture.launcher->page() == fixture.Page("Play"));
          }
        }
      }
    }
  }
  {
    Fixture fixture(folders);
    for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_GamepadStart}) {
      const int before = fixture.plays;
      fixture.Down(key);
      fixture.Frames(90);
      fixture.Up(key);
      fixture.Frames(3);
      EXPECT(fixture.plays == before + 1);
    }
    fixture.Down(ImGuiKey_LeftCtrl);
    fixture.Down(ImGuiKey_S);
    fixture.Frames(90);
    fixture.Up(ImGuiKey_S);
    fixture.Up(ImGuiKey_LeftCtrl);
    fixture.Frames(3);
    EXPECT(fixture.saves == 1);
    fixture.Tap(ImGuiKey_S);
    EXPECT(fixture.saves == 1);
    fixture.Down(ImGuiKey_Escape);
    fixture.Frames(90);
    fixture.Up(ImGuiKey_Escape);
    fixture.Frames(3);
    EXPECT(fixture.quits == 0);
  }
  {
    Fixture fixture(folders);
    fixture.Down(ImGuiKey_LeftCtrl);
    fixture.Frames(3);
    ImGui::GetIO().AddFocusEvent(false);
    fixture.Frames(5);
    ImGui::GetIO().AddFocusEvent(true);
    fixture.Frames(5);
    fixture.Tap(ImGuiKey_S);
    EXPECT(fixture.saves == 0 && fixture.plays == 0 && fixture.quits == 0);
  }
  {
    Fixture fixture(folders);
    fixture.Tap(ImGuiKey_Tab);
    fixture.Tap(ImGuiKey_Tab);
    EXPECT(ImGui::GetIO().NavVisible);
    const int plays = fixture.plays;
    fixture.Tap(ImGuiKey_Enter);
    EXPECT(fixture.plays == plays);
  }
}

void TestTabOrder(isolation::TestSandbox& sandbox) {
  std::printf("Tab and Shift+Tab\n");
  Fixture fixture(MakeFolders(sandbox, ""));
  fixture.Show("Gameplay");
  ImGuiContext& g = *ImGui::GetCurrentContext();
  fixture.Tap(ImGuiKey_Tab);
  std::vector<ImGuiID> forward = {g.NavId};
  bool wrapped = false;
  for (int i = 0; i < 120 && !wrapped; ++i) {
    fixture.Tap(ImGuiKey_Tab);
    wrapped = g.NavId == forward.front();
    if (!wrapped) {
      forward.push_back(g.NavId);
    }
  }
  EXPECT(wrapped && forward.size() >= 3);
  fixture.ShiftTab();
  EXPECT(g.NavId == forward.back());
  fixture.ShiftTab();
  EXPECT(forward.size() >= 2 && g.NavId == forward[forward.size() - 2]);
}

void TestKeyboardPages(isolation::TestSandbox& sandbox) {
  std::printf("every page by keyboard\n");
  const Folders folders = MakeFolders(sandbox, "");
  {
    Fixture fixture(folders);
    const PageWalk walk = ActivatePage(fixture, "Display");
    EXPECT(Changed(walk, {"monitor", "window_width", "fullscreen", kLetterboxSetting, kTearingSetting}));
    EXPECT(!walk.changed.count(std::string(kFrameRateSetting)));
    EXPECT(walk.hidden == 0);
    for (std::string_view key : kVsyncOffSettings) {
      EXPECT(walk.changed.count(std::string(key)));
    }
    EXPECT(!walk.changed.count("resolution_scale") && !walk.changed.count("iron_man_2_aspect_ratio"));
    // PLAY is a Tab stop like any other, pressed once by the walk.
    EXPECT(fixture.saves > 0 && fixture.plays == 1);
  }
  {
    Fixture fixture(folders);
    const PageWalk walk = ActivatePage(fixture, "Graphics");
    EXPECT(Changed(walk, {kGraphicsAdapterSetting, "resolution_scale",
                          "swap_post_effect", "anisotropic_override"}));
    EXPECT(walk.hidden == 0);
    EXPECT(!walk.changed.count("window_width") && !walk.changed.count("fullscreen"));
  }
  {
    Fixture fixture(folders);
    const PageWalk walk = ActivatePage(fixture, "Gameplay");
    EXPECT(Changed(walk, {kLanguageSetting, "iron_man_2_subtitles", kFrameRateSetting,
                          kSkipIntroSetting, "iron_man_2_show_fps", "iron_man_2_show_render_resolution",
                          "iron_man_2_show_frame_counter", "iron_man_2_achievement_notifications"}));
    EXPECT(!walk.changed.count("iron_man_2_modern_button_prompts"));
    EXPECT(walk.hidden == 0);
  }
  {
    Fixture fixture(folders);
    const PageWalk walk = ActivatePage(fixture, "Controls");
    EXPECT(Changed(walk, {"mnk_mode", kKeyboardActions[0].key}));
    EXPECT(walk.captures >= int(std::size(kKeyboardActions)));
    EXPECT(walk.popups >= 1);
    EXPECT(walk.hidden == 0);
    EXPECT(fixture.plays == 1);
  }
  {
    const Folders about = MakeFolders(sandbox, "# settings\n");
    Fixture fixture(about);
    const PageWalk walk = ActivatePage(fixture, "About");
    EXPECT(Changed(walk, {"detailed_logging"}));
    EXPECT(walk.popups >= 1);
    EXPECT(walk.hidden == 0);
    const auto opened = [&](const std::string& target) {
      return std::find(fixture.opened.begin(), fixture.opened.end(), target) != fixture.opened.end();
    };
    EXPECT(opened(Utf8(about.game)));
    EXPECT(opened(Utf8(about.user)));
    EXPECT(opened(Utf8(about.logs)));
    EXPECT(opened(Utf8(about.settings)));
    EXPECT(fs::is_directory(about.logs));
    im2_test::ResetFlag("detailed_logging");
  }
}

void TestCaptureAndModals(isolation::TestSandbox& sandbox) {
  std::printf("key capture, text fields and confirmation pop-ups\n");
  const Folders folders = MakeFolders(sandbox, "");
  {
    Fixture fixture(folders);
    fixture.Show("Controls");
    const std::string action = kKeyboardActions[0].key;
    const std::string before = fixture.settings.Get(action);
    bool captured = false;
    Crawl crawl(fixture);
    crawl.leaf = [&] {
      if (captured) {
        return;
      }
      const auto values = fixture.Snapshot();
      PressAndKeepSections(fixture);
      if (fixture.PopupOpen()) {
        fixture.Tap(ImGuiKey_Escape);
      }
      for (const auto& [key, value] : values) {
        fixture.settings.Set(key, value);
      }
      if (fixture.launcher->page() != fixture.Page("Controls")) {
        fixture.Show("Controls");
      }
      if (fixture.launcher->capturing_key()) {
        captured = true;
        const int plays = fixture.plays;
        const int quits = fixture.quits;
        fixture.Tap(ImGuiKey_Escape);
        EXPECT(!fixture.launcher->capturing_key());
        EXPECT(fixture.settings.Get(action) == before);
        EXPECT(fixture.quits == quits);
        fixture.Tap(ImGuiKey_Space);
        EXPECT(fixture.launcher->capturing_key());
        fixture.Tap(ImGuiKey_Enter);
        EXPECT(fixture.settings.Get(action) != before);
        EXPECT(fixture.plays == plays);
      }
    };
    crawl.Run();
    EXPECT(captured);
  }
  {
    Fixture fixture(folders);
    fixture.settings.Set(std::string(kSkipIntroSetting), "true");
    fixture.settings.Set("iron_man_2_show_fps", "false");
    fixture.Show("About");
    bool tested = false;
    Crawl crawl(fixture);
    crawl.leaf = [&] {
      if (tested) {
        return;
      }
      const auto before = fixture.Snapshot();
      fixture.Tap(ImGuiKey_Space);
      if (!fixture.PopupOpen() || !(fixture.Popup()->Flags & ImGuiWindowFlags_Modal)) {
        for (const auto& [key, value] : before) {
          fixture.settings.Set(key, value);
        }
        return;
      }
      tested = true;
      fixture.Tap(ImGuiKey_Enter);
      EXPECT(!fixture.PopupOpen());
      EXPECT(fixture.settings.GetBool(kSkipIntroSetting, false));
      fixture.Tap(ImGuiKey_Space);
      EXPECT(fixture.PopupOpen());
      EXPECT(fixture.plays == 0);
      const int quits = fixture.quits;
      fixture.Tap(ImGuiKey_Escape);
      EXPECT(!fixture.PopupOpen());
      EXPECT(fixture.quits == quits);
    };
    crawl.Run();
    EXPECT(tested);
  }
  {
    Fixture fixture(folders, {1280, 1800, 1.0f});
    fixture.Show("About");
    ImGuiWindow* body = fixture.Window("##page_body");
    EXPECT(body != nullptr);
    if (!body) {
      return;
    }
    fixture.settings.Set(std::string(kSkipIntroSetting), "true");
    bool cancelled = false;
    bool confirmed = false;
    ImVec2 reset_button;
    for (const ImVec2 target : fixture.Targets(body->InnerClipRect.Min, body->InnerClipRect.Max, 40, 8)) {
      fixture.Click(target);
      if (fixture.PopupOpen()) {
        reset_button = target;
        cancelled = true;
        break;
      }
    }
    EXPECT(cancelled);
    ImGuiWindow* popup = fixture.Popup();
    if (!popup) {
      return;
    }
    std::vector<ImVec2> buttons = fixture.Targets(popup->Rect().Min, popup->Rect().Max, 8, 4);
    EXPECT(buttons.size() >= 2);
    if (buttons.size() < 2) {
      return;
    }
    std::sort(buttons.begin(), buttons.end(), [](ImVec2 a, ImVec2 b) { return a.x < b.x; });
    fixture.Click(buttons.back());
    EXPECT(!fixture.PopupOpen());
    EXPECT(fixture.settings.GetBool(kSkipIntroSetting, false));
    fixture.Click(reset_button);
    EXPECT(fixture.PopupOpen());
    fixture.Click(buttons.front());
    confirmed = !fixture.PopupOpen() && !fixture.settings.GetBool(kSkipIntroSetting, false);
    EXPECT(confirmed);
  }
}

void TestController(isolation::TestSandbox& sandbox) {
  std::printf("controller navigation\n");
  Fixture fixture(MakeFolders(sandbox, ""));
  fixture.Show("Gameplay");
  ImGuiWindow* body = fixture.Window("##page_body");
  EXPECT(body != nullptr);
  if (!body) {
    return;
  }
  ImGuiContext& g = *ImGui::GetCurrentContext();
  for (const ImGuiKey key : {ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadRight}) {
    fixture.Tap(key);
  }
  EXPECT(g.NavWindow == body);
  std::set<std::string> changed;
  int hidden = 0;
  const auto press = [&] {
    const auto before = fixture.Snapshot();
    fixture.Tap(ImGuiKey_GamepadFaceDown);
    if (fixture.PopupOpen()) {
      fixture.Tap(ImGuiKey_GamepadDpadDown);
      fixture.Tap(ImGuiKey_GamepadFaceDown);
      if (fixture.PopupOpen()) {
        fixture.Tap(ImGuiKey_GamepadFaceRight);
      }
    }
    for (const auto& [key, value] : fixture.Snapshot()) {
      if (value != before.at(key)) {
        changed.insert(key);
        fixture.settings.Set(key, before.at(key));
      }
    }
    fixture.Frames(2);
  };
  for (int row = 0; row < 12; ++row) {
    press();
    const ImGuiID left = g.NavId;
    fixture.Tap(ImGuiKey_GamepadDpadRight);
    // Left of a row's only control is the sidebar.
    if (g.NavId != left) {
      press();
      fixture.Tap(ImGuiKey_GamepadDpadLeft);
    }
    hidden += FocusVisible() ? 0 : 1;
    const ImGuiID previous = g.NavId;
    fixture.Tap(ImGuiKey_GamepadDpadDown);
    if (g.NavId == previous || g.NavWindow != body) {
      break;
    }
  }
  EXPECT(changed.count(std::string(kSkipIntroSetting)));
  EXPECT(changed.count("iron_man_2_show_fps"));
  EXPECT(changed.count("iron_man_2_show_frame_counter"));
  EXPECT(hidden == 0);
  EXPECT(fixture.quits == 0 && fixture.plays == 0);
  fixture.Tap(ImGuiKey_GamepadFaceRight);
  EXPECT(fixture.quits == 0 && fixture.plays == 0);
  fixture.Tap(ImGuiKey_GamepadStart);
  EXPECT(fixture.plays == 1);
}

// The items one full Tab cycle visits.
int CountTabStops(Fixture& fixture) {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  fixture.Tap(ImGuiKey_Tab);
  const ImGuiID first = g.NavId;
  std::set<ImGuiID> seen = {first};
  while (seen.size() < 80) {
    fixture.Tap(ImGuiKey_Tab);
    if (g.NavId == first || !seen.insert(g.NavId).second) {
      EXPECT(g.NavId == first);
      break;
    }
  }
  return int(seen.size());
}

// What Enter did to the item it was pressed on.
std::string EnterEffect(Fixture& fixture) {
  const auto before = fixture.Snapshot();
  const int page = fixture.launcher->page();
  const int plays = fixture.plays;
  const int quits = fixture.quits;
  const int saves = fixture.saves;
  const size_t opened = fixture.opened.size();
  fixture.Tap(ImGuiKey_Enter);
  EXPECT(fixture.plays - plays <= 1);
  if (fixture.plays != plays) {
    return "play";
  }
  if (fixture.quits != quits) {
    return "quit";
  }
  if (fixture.saves != saves) {
    return "save";
  }
  if (fixture.opened.size() != opened) {
    return fixture.opened.back();
  }
  if (fixture.launcher->page() != page) {
    return "page " + std::to_string(fixture.launcher->page());
  }
  if (fixture.PopupOpen()) {
    return "pop-up";
  }
  return fixture.Snapshot() == before ? "nothing" : "setting";
}

void TestFocusOrder(isolation::TestSandbox& sandbox) {
  std::printf("focus order and Enter on every Tab stop\n");
  const Folders folders = MakeFolders(sandbox, "");
  int stops = 0;
  {
    Fixture fixture(folders);
    fixture.Show("Gameplay");
    stops = CountTabStops(fixture);
  }
  const int pages = int(kLauncherPages.size());
  EXPECT(stops >= 1 + pages + 4 + 4);
  if (stops < 1 + pages + 4 + 4) {
    return;
  }
  std::vector<std::string> effects;
  for (int stop = 0; stop < stops; ++stop) {
    Fixture fixture(folders);
    fixture.Show("Gameplay");
    for (int i = 0; i <= stop; ++i) {
      fixture.Tap(ImGuiKey_Tab);
    }
    EXPECT(FocusVisible());
    effects.push_back(EnterEffect(fixture));
  }
  // Top to bottom as laid out: the header link, the tabs, the page, then the footer.
  EXPECT(effects[0] == kAuthorUrl);
  for (int i = 0; i < pages; ++i) {
    const bool current = std::string_view(kLauncherPages[size_t(i)].name) == "Gameplay";
    EXPECT(effects[size_t(1 + i)] == (current ? "nothing" : "page " + std::to_string(i)));
  }
  for (int stop = 1 + pages; stop < stops - 4; ++stop) {
    const std::string& effect = effects[size_t(stop)];
    EXPECT(effect == "pop-up" || effect == "setting" || effect == "nothing");
  }
  EXPECT(effects[size_t(stops - 4)] == kSponsorUrl);
  EXPECT(effects[size_t(stops - 3)] == "quit");
  EXPECT(effects[size_t(stops - 2)] == "save");
  EXPECT(effects[size_t(stops - 1)] == "play");
}

void TestPlayButton(isolation::TestSandbox& sandbox) {
  std::printf("PLAY reached by Tab, held keys and the Play gate\n");
  const Folders folders = MakeFolders(sandbox, "");
  {
    Fixture fixture(folders);
    fixture.Show("Display");
    fixture.Tap(ImGuiKey_Tab);
    fixture.ShiftTab();
    for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown}) {
      const int before = fixture.plays;
      fixture.Down(key);
      fixture.Frames(90);
      fixture.Up(key);
      fixture.Frames(3);
      EXPECT(fixture.plays == before + 1);
    }
    EXPECT(fixture.quits == 0 && fixture.saves == 0);
  }
  for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown}) {
    Fixture fixture(folders);
    fixture.files = GameFiles::kMissing;
    fixture.Show("Display");
    fixture.Tap(ImGuiKey_Tab);
    fixture.ShiftTab();
    fixture.Tap(key);
    EXPECT(fixture.plays == 0);
    EXPECT(fixture.launcher->page() == fixture.Page("Play"));
  }
}

// Tabs to the first control of `page` that opens a confirmation and leaves it focused, the pop-up closed.
ImGuiID FocusConfirmation(Fixture& fixture, std::string_view page) {
  fixture.Show(page);
  ImGuiContext& g = *ImGui::GetCurrentContext();
  std::set<ImGuiID> pressed;
  for (int step = 0; step < 200; ++step) {
    fixture.Tap(ImGuiKey_Tab);
    const ImGuiID id = g.NavId;
    // A press may send the focus back, as Preview does to an empty description.
    if (!pressed.insert(id).second) {
      continue;
    }
    const auto before = fixture.Snapshot();
    const bool expanded = fixture.Window("##report_body") != nullptr;
    fixture.Tap(ImGuiKey_Space);
    if (fixture.PopupOpen() && (fixture.Popup()->Flags & ImGuiWindowFlags_Modal)) {
      fixture.Tap(ImGuiKey_Escape);
      return id;
    }
    if (fixture.PopupOpen() || fixture.launcher->capturing_key()) {
      fixture.Tap(ImGuiKey_Escape);
    }
    for (const auto& [key, value] : before) {
      fixture.settings.Set(key, value);
    }
    if (fixture.launcher->page() != fixture.Page(page)) {
      fixture.Show(page);
    }
    if (!expanded && fixture.Window("##report_body")) {
      // The focus follows the toggle, which now closes the report.
      EXPECT(g.NavId != id && g.NavWindow && Has(g.NavWindow->Name, "##report_body"));
      pressed.insert(g.NavId);
    }
  }
  return 0;
}

// The question opens on Cancel; every way out leaves things as they were and puts the focus back.
void CheckConfirmation(Fixture& fixture, ImGuiID opener, const std::function<bool()>& untouched,
                       const std::function<bool()>& done) {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  EXPECT(opener != 0 && g.NavId == opener && !fixture.PopupOpen());
  if (!opener) {
    return;
  }
  const int plays = fixture.plays;
  const int quits = fixture.quits;
  const std::pair<ImGuiKey, ImGuiKey> ways[] = {{ImGuiKey_Enter, ImGuiKey_Enter},
                                                {ImGuiKey_Space, ImGuiKey_Space},
                                                {ImGuiKey_Space, ImGuiKey_Escape},
                                                {ImGuiKey_Space, ImGuiKey_GamepadFaceRight},
                                                {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight},
                                                {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceDown}};
  for (const auto& [open, close] : ways) {
    fixture.Tap(open);
    EXPECT(fixture.PopupOpen());
    fixture.Down(close);
    fixture.Frames(90);
    fixture.Up(close);
    fixture.Frames(3);
    EXPECT(!fixture.PopupOpen());
    EXPECT(untouched());
    EXPECT(g.NavId == opener);
  }
  // With nothing to cancel, Escape or B only drops the focus, and Tab starts over.
  for (const ImGuiKey cancel : {ImGuiKey_GamepadFaceRight, ImGuiKey_Escape}) {
    fixture.Tap(cancel);
    EXPECT(!fixture.PopupOpen() && untouched());
    for (int step = 0; step < 200 && g.NavId != opener; ++step) {
      fixture.Tap(ImGuiKey_Tab);
    }
    EXPECT(g.NavId == opener);
  }
  fixture.Tap(ImGuiKey_Enter);
  EXPECT(fixture.PopupOpen());
  fixture.ShiftTab();
  fixture.Tap(ImGuiKey_Enter);
  EXPECT(!fixture.PopupOpen());
  EXPECT(done());
  EXPECT(fixture.plays == plays && fixture.quits == quits);
}

void TestConfirmations(isolation::TestSandbox& sandbox) {
  std::printf("confirmations by keyboard and controller\n");
  {
    Fixture fixture(MakeFolders(sandbox, ""));
    const std::string action = kKeyboardActions[0].key;
    const ImGuiID opener = FocusConfirmation(fixture, "Controls");
    fixture.settings.Set(action, "J");
    CheckConfirmation(fixture, opener, [&] { return fixture.settings.Get(action) == "J"; },
                      [&] { return fixture.settings.Get(action) != "J"; });
  }
  {
    Fixture fixture(MakeFolders(sandbox, ""));
    const ImGuiID opener = FocusConfirmation(fixture, "About");
    fixture.settings.Set(std::string(kSkipIntroSetting), "true");
    CheckConfirmation(fixture, opener, [&] { return fixture.settings.GetBool(kSkipIntroSetting, false); },
                      [&] { return !fixture.settings.GetBool(kSkipIntroSetting, false); });
  }
  {
    const Folders folders = MakeFolders(sandbox, "");
    const fs::path file = folders.user / kReportHistoryFile;
    ReportHistory history(file);
    TrackedReport report;
    report.ticket = "IM2-ABCDEF";
    report.receipt = std::string(64, 'a');
    report.submitted_at = 1700000000;
    report.description = "Test trophy report";
    EXPECT(history.Add(report));
    const auto kept = [&] { return Has(isolation::ReadText(file), "IM2-ABCDEF"); };
    Fixture fixture(folders);
    const ImGuiID opener = FocusConfirmation(fixture, "Bug Report");
    CheckConfirmation(fixture, opener, kept, [&] { return !kept(); });
  }
}

void TestKeyCaptureFocus(isolation::TestSandbox& sandbox) {
  std::printf("key capture keeps the focus and is cancelled by Escape or B\n");
  Fixture fixture(MakeFolders(sandbox, ""));
  fixture.Show("Controls");
  ImGuiContext& g = *ImGui::GetCurrentContext();
  const std::string action = kKeyboardActions[0].key;
  ImGuiID row = 0;
  for (int step = 0; step < 60 && !row; ++step) {
    fixture.Tap(ImGuiKey_Tab);
    const auto before = fixture.Snapshot();
    PressAndKeepSections(fixture);
    if (fixture.launcher->capturing_key()) {
      row = g.NavId;
      break;
    }
    if (fixture.PopupOpen()) {
      fixture.Tap(ImGuiKey_Escape);
    }
    for (const auto& [key, value] : before) {
      fixture.settings.Set(key, value);
    }
    if (fixture.launcher->page() != fixture.Page("Controls")) {
      fixture.Show("Controls");
    }
  }
  EXPECT(row != 0);
  if (!row) {
    return;
  }
  const std::string bound = fixture.settings.Get(action);
  for (const ImGuiKey cancel : {ImGuiKey_GamepadFaceRight, ImGuiKey_Escape}) {
    if (!fixture.launcher->capturing_key()) {
      fixture.Tap(ImGuiKey_GamepadFaceDown);
    }
    EXPECT(fixture.launcher->capturing_key());
    fixture.Tap(ImGuiKey_GamepadDpadDown);
    EXPECT(fixture.launcher->capturing_key() && g.NavId == row);
    fixture.Down(cancel);
    fixture.Frames(90);
    fixture.Up(cancel);
    fixture.Frames(3);
    EXPECT(!fixture.launcher->capturing_key());
    EXPECT(g.NavId == row);
    EXPECT(fixture.settings.Get(action) == bound);
  }
  fixture.Tap(ImGuiKey_Space);
  EXPECT(fixture.launcher->capturing_key());
  fixture.Tap(ImGuiKey_K);
  EXPECT(!fixture.launcher->capturing_key());
  EXPECT(fixture.settings.Get(action) != bound);
  EXPECT(g.NavId == row);
  EXPECT(fixture.plays == 0 && fixture.quits == 0);
}

void TestPlayAndAchievementPages(isolation::TestSandbox& sandbox) {
  std::printf("Play and Achievements pages\n");
  const Folders folders = MakeFolders(sandbox, "");
  for (const GameFiles::State files :
       {GameFiles::kReady, GameFiles::kMissing, GameFiles::kIncomplete, GameFiles::kUnsupported}) {
    Fixture fixture(folders);
    fixture.files = files;
    const InstallMessage failure = DescribeInstall(InstallStatus::kWrongVersion);
    fixture.install_failure = failure.title;
    fixture.install_failure_text = failure.text;
    const PageWalk walk = ActivatePage(fixture, "Play");
    EXPECT(walk.hidden == 0);
    EXPECT(fixture.image_installs > 0 && fixture.folder_installs > 0);
    EXPECT(Changed(walk, {"iron_man_2_launcher"}));
  }
  {
    Fixture fixture(folders);
    fixture.achievements = TestAchievements(40);
    fixture.Show("Achievements");
    EXPECT(fixture.icon_requests >= 40);
    Crawl crawl(fixture);
    crawl.Run();
    EXPECT(crawl.visited >= 40 + int(kLauncherPages.size()));
    EXPECT(crawl.hidden == 0);
    EXPECT(fixture.plays == 0 && fixture.quits == 0);
  }
  {
    Fixture fixture(folders);
    fixture.achievements = TestAchievements(40);
    fixture.Show("Achievements");
    ImGuiWindow* body = fixture.Window("##page_body");
    EXPECT(body != nullptr && body->ScrollMax.y > 0.0f);
    if (!body) {
      return;
    }
    ImGui::FocusWindow(body);
    ImGui::NavInitWindow(body, true);
    fixture.Frames(3);
    for (int i = 0; i < 20; ++i) {
      fixture.Tap(ImGuiKey_GamepadDpadDown);
    }
    EXPECT(body->Scroll.y > 0.0f && FocusVisible());
  }
  for (const bool installed : {false, true}) {
    Fixture fixture(folders);
    fixture.files = installed ? GameFiles::kReady : GameFiles::kMissing;
    fixture.achievements_readable = false;
    fixture.Show("Achievements");
    EXPECT(fixture.icon_requests == 0);
  }
}

void TestUpdateBannerFocus(isolation::TestSandbox& sandbox) {
  std::printf("update banner by keyboard\n");
  Fixture fixture(MakeFolders(sandbox, ""));
  trg::update::UpdateSnapshot snapshot;
  snapshot.state = trg::update::UpdateState::kAvailable;
  snapshot.current_version = "0.0.1";
  snapshot.latest_version = "9.9.9";
  snapshot.release_url = "https://example.invalid/release";
  snapshot.install_supported = true;
  fixture.banner = snapshot;
  fixture.Show("Gameplay");
  fixture.Tap(ImGuiKey_Tab);
  fixture.ShiftTab();
  fixture.Tap(ImGuiKey_Enter);
  EXPECT(fixture.banner_actions.size() == 1 && fixture.banner_actions[0] == trg::update::UpdateUiAction::kDownload);
  EXPECT(fixture.plays == 0);
  fixture.ShiftTab();
  fixture.Tap(ImGuiKey_Enter);
  EXPECT(!fixture.opened.empty() && fixture.opened.back() == snapshot.release_url);
  EXPECT(fixture.plays == 0);
  fixture.ShiftTab();
  fixture.Tap(ImGuiKey_Enter);
  EXPECT(fixture.plays == 1);
}

void TestSizes(isolation::TestSandbox& sandbox) {
  std::printf("100%%, 150%% and 225%% display scaling\n");
  const Folders folders = MakeFolders(sandbox, "");
  struct Work {
    int width, height;
  };
  for (const float scale : {1.0f, 1.5f, 2.25f}) {
    for (const Work work : {Work{1920, 1040}, Work{1280, 752}, Work{3840, 2100}}) {
      const DpiWindowSize size = FitWindowToWorkArea(1280, 720, work.width, work.height, scale, 0.9);
      EXPECT(size.width * scale <= work.width && size.height * scale <= work.height);
      const Screen screen{float(size.width), float(size.height), scale};
      std::printf("  %dx%d at %.0f%%\n", size.width, size.height, scale * 100);
      Fixture fixture(folders, screen);
      EXPECT(fixture.icon_sizes.count(int(trg::layout::kSidebarIcon * scale + 0.5f)));

      const int pages = int(kLauncherPages.size());
      for (int i = 0; i < pages; ++i) {
        fixture.launcher->GoToPage(i);
        fixture.Frames(4);
        ImGuiWindow* sidebar = fixture.Window("##sidebar");
        EXPECT(sidebar != nullptr);
        if (!sidebar) {
          break;
        }
        const float row = trg::layout::SidebarRowFor(pages, sidebar->Size.y);
        const float top = trg::layout::kSidebarPadding + float(i) * (row + trg::layout::kSidebarGap) - sidebar->Scroll.y;
        EXPECT(top >= -1.0f && top + row <= sidebar->Size.y + 1.0f);
      }

      const float footer = trg::layout::kFooterHeight;
      const float y = screen.height - footer * 0.5f;
      fixture.Show("Display");
      const std::vector<ImVec2> buttons = fixture.Targets({0, y}, {screen.width, y + 1}, 3, 1);
      EXPECT(buttons.size() >= 3);
      for (const ImVec2 button : buttons) {
        EXPECT(button.x > 0 && button.x < screen.width);
        fixture.Click(button);
        fixture.Show("Display");
      }
      EXPECT(fixture.saves == 1);
      EXPECT(fixture.quits == 1);
      EXPECT(fixture.plays == 1);
      if (screen.width >= 1100) {
        EXPECT(std::find(fixture.opened.begin(), fixture.opened.end(), kSponsorUrl) != fixture.opened.end());
      }

      for (const LauncherPageSpec& spec : kLauncherPages) {
        const char* page = spec.name;
        Fixture view(folders, screen);
        view.Show(page);
        Crawl crawl(view);
        crawl.Run();
        // No panel has to be entered first: Tab alone reaches it.
        EXPECT(crawl.visited > 0);
        if (std::string_view(page) != "Bug Report") {
          EXPECT(crawl.children == 0);
        }
        if (crawl.hidden) {
          std::printf("  %s\n", page);
        }
        EXPECT(crawl.hidden == 0);
      }

      // The Gameplay page, with Frame rate, stays reachable at every scaling.
      {
        Fixture scaled(folders, screen);
        const PageWalk walk = ActivatePage(scaled, "Gameplay");
        EXPECT(walk.hidden == 0);
        EXPECT(walk.changed.count("iron_man_2_subtitles") == 1);
        EXPECT(walk.changed.count(std::string(kFrameRateSetting)) == 1);
      }
    }
  }
}

void TestAboutLinks(isolation::TestSandbox& sandbox) {
  std::printf("About links and sponsor card\n");
  Fixture fixture(MakeFolders(sandbox, ""), {1280, 1800, 1.0f});
  fixture.Show("About");
  ImGuiWindow* body = fixture.Window("##page_body");
  EXPECT(body != nullptr);
  if (!body) {
    return;
  }
  EXPECT(body->ScrollMax.y == 0.0f);
  for (const ImVec2 target : fixture.Targets(body->InnerClipRect.Min, body->InnerClipRect.Max, 24, 6)) {
    fixture.Click(target);
    if (fixture.PopupOpen()) {
      fixture.Tap(ImGuiKey_Escape);
    }
  }
  for (const char* url : {kSponsorUrl, kRepositoryUrl, kAuthorUrl}) {
    EXPECT(std::find(fixture.opened.begin(), fixture.opened.end(), url) != fixture.opened.end());
  }
  EXPECT(std::string_view(kRepositoryUrl) == "https://github.com/saulob/iron-man-2-recompiled");
  EXPECT(std::string_view(kSponsorUrl) == "https://github.com/sponsors/saulob");
  EXPECT(fixture.quits == 0);
}

// Names, versions, paths and numbers read the same in every language.
bool NeedsNoTranslation(const std::string& text) {
  if (text.size() <= 2 || std::none_of(text.begin(), text.end(), [](unsigned char c) { return std::isalpha(c); })) {
    return true;
  }
  if (text.size() > 4 && text.ends_with(" FPS") &&
      std::all_of(text.begin(), text.end() - 4, [](unsigned char c) { return std::isdigit(c); })) {
    return true;
  }
  for (const GraphicsAdapter& card : kCards) {
    if (text == card.name) {
      return true;
    }
  }
  for (const char* part : {"github.com", "im2_launcher_parity", "ReXGlue SDK ", " \xC3\x97 ", "aaaaaaaaaaaa", "Test trophy",
                           "BY SAULOB", "Original \xE2\x80\x94 1280x720", "x \xE2\x80\x94 2560x1440",
                           "x \xE2\x80\x94 3840x2160", "x \xE2\x80\x94 5120x2880"}) {
    if (Has(text, part)) {
      return true;
    }
  }
  for (const char* same : {"IRON MAN 2", "English", "Portugu\xC3\xAAs Brasil", "Direct3D 12", "Vulkan", "FXAA", "Xbox",
                           "PlayStation", "Options", "Share", "Windows x64", "Linux x86-64", "Xbox 360 \xC2\xB7 0.0.0.1"}) {
    if (text == same) {
      return true;
    }
  }
  return false;
}

void TestLocalization(isolation::TestSandbox& sandbox) {
  std::printf("English and Portuguese (Brazil)\n");
  const auto& table = localization::PortugueseBrazilUiText();
  EXPECT(table.errors.empty());
  std::set<std::string> translated_rows;
  for (const localization::UiTextRow& row : table.rows) {
    EXPECT(translated_rows.insert(row.english).second);
    // A fragment keeps its surrounding spaces, or the composed message runs words together.
    const bool joined = !row.english.empty() && !row.text.empty() &&
                        ((row.english.front() == ' ' && row.text.front() != ' ' && row.text.front() != ',') ||
                         (row.english.back() == ' ' && row.text.back() != ' '));
    if (joined) {
      std::printf("  spacing: '%s'\n", row.english.c_str());
    }
    EXPECT(!joined);
  }
  g_translated.clear();
  const Folders folders = MakeFolders(sandbox, "iron_man_2_language = \"pt-BR\"\n");
  im2_test::SetFlag(kLanguageSetting, kPortugueseBrazilKey);
  {
    Fixture fixture(folders);
    for (const LauncherPageSpec& spec : kLauncherPages) {
      fixture.Show(spec.name);
    }
    for (const char* page : {"Play", "Display", "Graphics", "Gameplay", "Controls", "Achievements", "About"}) {
      ActivatePage(fixture, page);
    }
    fixture.Tap(ImGuiKey_Escape);
    fixture.Down(ImGuiKey_LeftCtrl);
    fixture.Tap(ImGuiKey_S);
    fixture.Up(ImGuiKey_LeftCtrl);
    fixture.Frames(3);
    for (const GameFiles::State files : {GameFiles::kMissing, GameFiles::kReady}) {
      fixture.files = files;
      fixture.guest = false;
      fixture.launcher->RequestPlay();
      fixture.Frames(3);
    }
    fixture.installing = true;
    fixture.launcher->RequestPlay();
    fixture.Frames(3);
    EXPECT(std::string_view(Tr("Skip intro")) != "Skip intro");
    EXPECT(std::string_view(Tr("Subtitles")) != "Subtitles");
    EXPECT(std::string_view(Tr("Shows subtitles during dialogue and cutscenes.")) !=
           "Shows subtitles during dialogue and cutscenes.");
  }
  std::set<std::string> translations;
  for (const localization::UiTextRow& row : table.rows) {
    translations.insert(row.text);
  }
  localization::SetActiveLanguage(kPortugueseBrazilKey);
  GameSettings defaults;
  defaults.Capture(folders.settings, folders.shipped);
  for (const KeyboardAction& action : kKeyboardActions) {
    translations.insert(TrMessage(KeyboardBindingLabel(SavedKeyboardBinding(defaults, action))));
  }
  localization::SetActiveLanguage(kLanguageDefault);
  EXPECT(g_translated.size() > 80);
  for (const char* removed : {"Aspect Ratio", "16:9. True Ultrawide is not available yet.", "Launcher language",
                              "Button prompts", "Button names shown on these pages. Auto follows the controller in use."}) {
    EXPECT(!g_translated.count(removed));
  }
  EXPECT(g_translated.count("Language") && g_translated.count("Presentation") && g_translated.count("Display mode"));
  for (const std::string& text : g_translated) {
    const bool known = translated_rows.count(text) || translations.count(text) || NeedsNoTranslation(text);
    if (!known) {
      std::printf("  untranslated: %s\n", text.c_str());
    }
    EXPECT(known);
  }
  const std::string pages = isolation::ReadText(fs::path(IM2_REPO_ROOT) / "src/launcher_pages.cpp");
  for (size_t at = pages.find("Tr(\""); at != std::string::npos; at = pages.find("Tr(\"", at + 1)) {
    const std::string text = pages.substr(at + 4, pages.find('"', at + 4) - at - 4);
    if (!translated_rows.count(text)) {
      std::printf("  untranslated: %s\n", text.c_str());
    }
    EXPECT(translated_rows.count(text));
  }
  im2_test::ResetFlag(kLanguageSetting);
}

// Choosing a language switches the launcher at once, on the same page, without saving or losing other choices.
void TestLanguageSwitch(isolation::TestSandbox& sandbox) {
  std::printf("the Language choice switches the launcher at once\n");
  const Folders folders = MakeFolders(sandbox, "");
  Fixture fixture(folders);
  fixture.Show("Gameplay");
  EXPECT(fixture.settings.Get(kLanguageSetting, kLanguageDefault) == kLanguageDefault);
  EXPECT(!localization::PortugueseBrazilSelected());
  fixture.settings.Set("iron_man_2_show_fps", "false");
  const int saves = fixture.saves;
  fixture.settings.Set(kLanguageSetting, kPortugueseBrazilKey);
  fixture.Frames(2);
  EXPECT(localization::PortugueseBrazilSelected());
  EXPECT(std::string_view(Tr("Skip intro")) != "Skip intro");
  EXPECT(fixture.settings.Get("iron_man_2_show_fps") == "false");
  EXPECT(fixture.saves == saves);
  for (const char* other : {"fr", "de", "it", "es", "en"}) {
    fixture.settings.Set(kLanguageSetting, other);
    fixture.Frames(2);
    EXPECT(!localization::PortugueseBrazilSelected());
  }
  EXPECT(fixture.settings.Get("iron_man_2_show_fps") == "false");
  localization::SetActiveLanguage(kLanguageDefault);
}

void TestSettings(isolation::TestSandbox& sandbox) {
  std::printf("saving, migration, reset and unknown keys\n");
  const Folders folders = MakeFolders(sandbox,
                                      "# my notes\n"
                                      "vsync = true\n"
                                      "some_future_setting = \"kept\"\n"
                                      "iron_man_2_launcher_x = 42\n"
                                      "iron_man_2_show_fps = false\n");
  LogSkipIntroState();
  LoadPlayerSettings(folders.settings);
  GameSettings settings;
  settings.Capture(folders.settings, folders.shipped);
  EXPECT(!settings.GetBool("iron_man_2_show_fps", true));
  EXPECT(!settings.GetBool(kSkipIntroSetting, false));
  const std::string untouched = isolation::ReadText(folders.settings);
  EXPECT(settings.Save());
  EXPECT(isolation::ReadText(folders.settings) == untouched);

  settings.Set(std::string(kSkipIntroSetting), "true");
  settings.Set("iron_man_2_show_frame_counter", "true");
  settings.Set(kLanguageSetting, "de");
  EXPECT(!(im2_test::GetFlag("iron_man_2_show_frame_counter") == "true"));
  EXPECT(settings.Save());
  std::string saved = isolation::ReadText(folders.settings);
  std::printf("DBG2<<%s>>\n", saved.c_str());
  EXPECT(Has(saved, "iron_man_2.skip_intro = true"));
  EXPECT(Has(saved, "iron_man_2.language = \"de\""));
  for (const char* line : {"# my notes", "gpu.vsync = true", "some_future_setting = \"kept\"", "iron_man_2.launcher_x = 42"}) {
    EXPECT(Has(saved, line));
  }
  settings.Apply();
  EXPECT(im2_test::GetFlag(kSkipIntroSetting) == "true");
  EXPECT((im2_test::GetFlag("iron_man_2_show_frame_counter") == "true"));
  EXPECT(im2_test::GetFlag("kernel.user_language") == "3");

  im2_test::ResetFlag(kSkipIntroSetting);
  LoadPlayerSettings(folders.settings);
  EXPECT(im2_test::GetFlag(kSkipIntroSetting) == "true");

  settings.ResetToDefaults();
  EXPECT(!settings.GetBool(kSkipIntroSetting, false));
  EXPECT(settings.GetBool("iron_man_2_show_fps", false));
  EXPECT(settings.Get("mnk_mode") == "true");
  EXPECT(settings.Get("window_width") == "1280");
  EXPECT(isolation::ReadText(folders.settings) == saved);
  EXPECT(settings.Save());
  saved = isolation::ReadText(folders.settings);
  for (const char* line : {"# my notes", "gpu.vsync = true", "some_future_setting = \"kept\"", "iron_man_2.launcher_x = 42",
                           "iron_man_2.skip_intro = false"}) {
    EXPECT(Has(saved, line));
  }
  settings.Apply();
  for (const char* key : {"iron_man_2_skip_intro", "iron_man_2_show_frame_counter", "iron_man_2_language",
                          "iron_man_2_show_fps", "kernel.user_language"}) {
    im2_test::ResetFlag(key);
  }
}

void TestRemovedSdkOverlayBinds(isolation::TestSandbox& sandbox) {
  std::printf("legacy F3, F4 and Backtick overlay binds are dropped; F2 and F7 stay\n");
  const Folders folders = MakeFolders(sandbox,
                                      "ui.bind.debug = \"F3\"\n"
                                      "ui.bind.console = \"Backtick\"\n"
                                      "ui.bind.settings = \"F4\"\n"
                                      "bind_debug_overlay = \"F3\"\n"
                                      "ui.bind.achievements = \"F7\"\n"
                                      "iron_man_2_show_frame_counter = true\n");
  LoadPlayerSettings(folders.settings);
  const std::string loaded = isolation::ReadText(folders.settings);
  for (const std::string_view key : kRemovedSdkBinds) {
    EXPECT(!Has(loaded, std::string(key) + " ="));
  }
  EXPECT(Has(loaded, "ui.bind.achievements = \"F7\""));
  EXPECT(Has(loaded, "iron_man_2.show_frame_counter = true"));
  EXPECT(im2_test::GetFlag("iron_man_2_show_frame_counter") == "true");
  im2_test::ResetFlag("iron_man_2_show_frame_counter");

  const std::string sdk_ui = isolation::ReadText(fs::path(IM2_SDK_SOURCE_DIR) / "src/ui/ui_system.cpp");
  for (const char* entry : {"{\"debug\", {}, nullptr}", "{\"console\", {}, nullptr}", "{\"settings\", {}, nullptr}",
                            "{\"achievements\", {VirtualKey::kF7}, nullptr}"}) {
    EXPECT(Has(sdk_ui, entry));
  }
  for (const char* chord : {"{VirtualKey::kF3}", "{VirtualKey::kF4}", "{VirtualKey::kOem3}"}) {
    EXPECT(!Has(sdk_ui, chord));
  }
}

void TestGameWindowFit(isolation::TestSandbox& sandbox) {
  std::printf("game window fits the display\n");
  constexpr DpiWindowSize kSaved{1280, 720};
  EXPECT(FitGameWindowToWorkArea(kSaved, 1920, 1032, 1.0f) == kSaved);
  EXPECT(FitGameWindowToWorkArea(kSaved, 3840, 2088, 1.5f) == kSaved);
  EXPECT((FitGameWindowToWorkArea(kSaved, 1920, 1032, 1.5f) == DpiWindowSize{1152, 648}));
  EXPECT((FitGameWindowToWorkArea(kSaved, 1920, 1032, 2.25f) == DpiWindowSize{744, 418}));
  EXPECT((FitGameWindowToWorkArea({1920, 1080}, 1920, 1032, 1.0f) == DpiWindowSize{1763, 992}));
  EXPECT(FitGameWindowToWorkArea(kSaved, 0, 0, 1.0f) == kSaved);
  EXPECT((FitGameWindowToWorkArea({0, 0}, 1920, 1032, 1.5f) == DpiWindowSize{0, 0}));

  const Folders folders = MakeFolders(sandbox, kWindowUnits + "window_width = 1920\nwindow_height = 1080\n");
  LoadPlayerSettings(folders.settings);
  GameSettings settings;
  settings.Capture(folders.settings, folders.shipped);
  settings.MarkWindowCreated();
  MonitorInfo display;
  display.work_width = 1920;
  display.work_height = 1032;
  display.scale = 1.5f;
  EXPECT(im2_test::SetFlag("fullscreen", "true"));
  FitGameWindow(display);
  EXPECT(im2_test::GetFlag("window_width") == "1920");
  EXPECT(im2_test::SetFlag("fullscreen", "false"));
  FitGameWindow(display);
  EXPECT(im2_test::GetFlag("window_width") == "1728");
  EXPECT(im2_test::GetFlag("window_height") == "972");
  EXPECT(settings.Get("window_width") == "1920" && !settings.WindowChanged());
  const std::string before = isolation::ReadText(folders.settings);
  EXPECT(settings.Save());
  EXPECT(isolation::ReadText(folders.settings) == before);
  for (const char* key : {"fullscreen", "window_width", "window_height"}) {
    im2_test::ResetFlag(key);
  }
}

void TestGraphicsCardIdentity() {
  std::printf("graphics card identity\n");
  EXPECT(ParseGraphicsAdapter("0") == 0 && ParseGraphicsAdapter("12") == 12);
  for (const char* invalid : {"", "auto", "-1", "1x", "Intel"}) {
    EXPECT(!ParseGraphicsAdapter(invalid));
    EXPECT(!ParseGraphicsAdapterKey(invalid));
  }
  for (const char* invalid : {"10de:2684:1001:0:", "10de:2684:1001:-1:A", "zz:1:2:0:A", "1:2:3:A"}) {
    EXPECT(!ParseGraphicsAdapterKey(invalid));
  }
  const auto parsed = ParseGraphicsAdapterKey("10de:2684:1001:1:Card: with colon");
  EXPECT(parsed && parsed->vendor_id == 0x10de && parsed->ordinal == 1 && parsed->name == "Card: with colon");

  const std::string beta = GraphicsAdapterKey(kCards[1], kCards);
  EXPECT(beta == "8086:a780:2002:0:Test Card Beta");
  std::vector<GraphicsAdapter> reordered = {kCards[1], kCards[0]};
  reordered[0].index = 0;
  reordered[1].index = 1;
  auto choice = ResolveGraphicsAdapter(beta, reordered);
  EXPECT(choice && choice->adapter.index == 0 && choice->adapter.name == "Test Card Beta" && !choice->saved_missing);

  choice = ResolveGraphicsAdapter(beta, {kCards[0]});
  EXPECT(choice && choice->adapter.index == 0 && choice->saved_missing);
  choice = ResolveGraphicsAdapter("9", kCards);
  EXPECT(choice && choice->adapter.index == 0 && choice->saved_missing);
  for (const char* none : {"", "auto"}) {
    choice = ResolveGraphicsAdapter(none, kCards);
    EXPECT(choice && choice->adapter.index == 0 && !choice->saved_missing);
  }
  choice = ResolveGraphicsAdapter("1", kCards);
  EXPECT(choice && choice->adapter.index == 1);
  EXPECT(!ResolveGraphicsAdapter(beta, {}));

  const std::vector<GraphicsAdapter> twins = {{0, "Twin", 1, 2, 3}, {2, "Twin", 1, 2, 3}};
  const std::string second = GraphicsAdapterKey(twins[1], twins);
  choice = ResolveGraphicsAdapter(second, twins);
  EXPECT(choice && choice->adapter.index == 2);
  choice = ResolveGraphicsAdapter(second, {twins[0]});
  EXPECT(choice && choice->adapter.index == 0 && !choice->saved_missing);
  const auto options = GraphicsAdapterOptions(twins);
  EXPECT(options.size() == 2 && options[0].second == "Twin (1)" && options[1].second == "Twin (2)");
  EXPECT(options[0].first != options[1].first);

  // Identical cards with a reported place keep their identity when their order changes.
  const std::vector<GraphicsAdapter> placed = {{0, "Twin", 1, 2, 3, "pci-1.0.0"}, {1, "Twin", 1, 2, 3, "pci-2.0.0"}};
  const std::string slotted = GraphicsAdapterKey(placed[1], placed);
  EXPECT(slotted == "1:2:3:1@pci-2.0.0:Twin");
  const auto located = ParseGraphicsAdapterKey("1:2:3:1@pci-2.0.0:Card: with colon");
  EXPECT(located && located->ordinal == 1 && located->location == "pci-2.0.0" && located->name == "Card: with colon");
  for (const char* invalid : {"1:2:3:0@:A", "1:2:3:@x:A", "1:2:3:0@pci-1.0.0", "1:2:3:0@pci-1.0.0:", "1:2:3:x@y:A"}) {
    EXPECT(!ParseGraphicsAdapterKey(invalid));
  }
  const std::vector<GraphicsAdapter> swapped = {{0, "Twin", 1, 2, 3, "pci-2.0.0"}, {1, "Twin", 1, 2, 3, "pci-1.0.0"}};
  choice = ResolveGraphicsAdapter(slotted, swapped);
  EXPECT(choice && choice->adapter.index == 0 && !choice->saved_missing);
  choice = ResolveGraphicsAdapter("1:2:3:1@pci-9.0.0:Twin", placed);
  EXPECT(choice && choice->adapter.index == 1);
  choice = ResolveGraphicsAdapter(second, placed);
  EXPECT(choice && choice->adapter.index == 1);
  choice = ResolveGraphicsAdapter("1:2:3:0@pci-2.0.0:Old name", placed);
  EXPECT(choice && choice->adapter.index == 1);
  choice = ResolveGraphicsAdapter(slotted, twins);
  EXPECT(choice && choice->adapter.index == 2);
  for (const auto& [value, label] : GraphicsAdapterOptions(kCards)) {
    EXPECT(!Has(label, "Automatic") && value != "auto");
  }
}

void TestGraphicsCardStartup(isolation::TestSandbox& sandbox) {
  std::printf("saved graphics card at startup\n");
  const auto list = [] { return kCards; };
  const std::string beta = GraphicsAdapterKey(kCards[1], kCards);
  const auto start = [&](std::string_view line) {
    const Folders folders = MakeFolders(sandbox, line);
    im2_test::ResetFlag(kGraphicsAdapterSetting);
    im2_test::SetFlag(kBackendAdapterCvar, "-1");
    LoadPlayerSettings(folders.settings);
    ApplyGraphicsAdapter(folders.settings, list);
    return isolation::ReadText(folders.settings);
  };
  std::string file = start("iron_man_2_graphics_adapter = \"1\"\nresolution_scale = 2\n");
  EXPECT(im2_test::GetFlag(kBackendAdapterCvar) == "1");
  EXPECT(Has(file, "iron_man_2.graphics_adapter = \"" + beta + "\""));
  EXPECT(Has(file, "iron_man_2.resolution_scale = 2"));
  EXPECT(im2_test::GetFlag(kGraphicsAdapterSetting) == beta);

  file = start("iron_man_2_graphics_adapter = \"8086:a780:2002:0:Test Card Beta\"\n");
  EXPECT(im2_test::GetFlag(kBackendAdapterCvar) == "1");

  const std::string gone = "iron_man_2_graphics_adapter = \"1002:1:1:0:Removed Card\"\n";
  file = start(gone);
  EXPECT(im2_test::GetFlag(kBackendAdapterCvar) == "0");
  EXPECT(file == "iron_man_2.graphics_adapter = \"1002:1:1:0:Removed Card\"\n" + kWindowUnits);

  file = start("resolution_scale = 2\n");
#if defined(_WIN32)
  EXPECT(im2_test::GetFlag(kBackendAdapterCvar) == "0");
#else
  EXPECT(im2_test::GetFlag(kBackendAdapterCvar) == "-1");
#endif
  EXPECT(file == "iron_man_2.resolution_scale = 2\n" + kWindowUnits);

  const std::vector<GraphicsAdapter> placed = {{0, "Twin", 1, 2, 3, "pci-1.0.0"}, {1, "Twin", 1, 2, 3, "pci-2.0.0"}};
  const auto start_with = [&](const std::string& line, const std::vector<GraphicsAdapter>& cards) {
    const Folders folders = MakeFolders(sandbox, line);
    im2_test::ResetFlag(kGraphicsAdapterSetting);
    LoadPlayerSettings(folders.settings);
    ApplyGraphicsAdapter(folders.settings, [&] { return cards; });
    return isolation::ReadText(folders.settings);
  };
  file = start_with("iron_man_2_graphics_adapter = \"1:2:3:1:Twin\"\n", placed);
  EXPECT(Has(file, "\"1:2:3:1@pci-2.0.0:Twin\""));
  const std::string saved_place = "iron_man_2.graphics_adapter = \"1:2:3:1@pci-2.0.0:Twin\"\n";
  file = start_with(saved_place, {{0, "Twin", 1, 2, 3}, {1, "Twin", 1, 2, 3}});
  EXPECT(file == saved_place + kWindowUnits && im2_test::GetFlag(kBackendAdapterCvar) == "1");

  im2_test::ResetFlag(kGraphicsAdapterSetting);
  im2_test::SetFlag(kBackendAdapterCvar, "-1");
  const Folders folders = MakeFolders(sandbox, "resolution_scale = 2\n");
  ApplyGraphicsAdapter(folders.settings, [] { return std::vector<GraphicsAdapter>(); });
  EXPECT(im2_test::GetFlag(kBackendAdapterCvar) == "-1");
  im2_test::ResetFlag(kBackendAdapterCvar);
}

#if defined(_WIN32)
// ReXGlue opens d3d12_adapter = N as the Nth adapter of EnumAdapters1.
void TestGraphicsCardBoundary() {
  std::printf("graphics cards against the Direct3D 12 adapter order\n");
  const std::vector<GraphicsAdapter> adapters = ListGraphicsAdapters();
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  EXPECT(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
  if (!factory) {
    return;
  }
  size_t hardware = 0;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, &adapter) == S_OK; ++index, adapter.Reset()) {
    DXGI_ADAPTER_DESC1 desc;
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
      continue;
    }
    EXPECT(hardware < adapters.size());
    if (hardware < adapters.size()) {
      const GraphicsAdapter& listed = adapters[hardware];
      EXPECT(listed.index == int(index) && listed.vendor_id == desc.VendorId && listed.device_id == desc.DeviceId &&
             listed.subsystem_id == desc.SubSysId);
      const GraphicsAdapterDetails used = EffectiveGraphicsAdapter(listed.index);
      EXPECT(used.known && used.name == listed.name);
      const auto saved = ResolveGraphicsAdapter(GraphicsAdapterKey(listed, adapters), adapters);
      EXPECT(saved && saved->adapter.index == listed.index);
      EXPECT(listed.location.empty() || listed.location.starts_with("pci-"));
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      EXPECT(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
      D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
      D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT addresses{};
      if (device) {
        EXPECT(SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))));
        EXPECT(SUCCEEDED(
            device->CheckFeatureSupport(D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &addresses, sizeof(addresses))));
      }
      EXPECT(listed.max_resolution_scale ==
             MaxD3D12ResolutionScale(options.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_1,
                                     addresses.MaxGPUVirtualAddressBitsPerResource));
      std::printf("  %d  %s  [%s]  up to %dx\n", listed.index, listed.name.c_str(),
                  listed.location.empty() ? "no location" : listed.location.c_str(), listed.max_resolution_scale);
    }
    ++hardware;
  }
  EXPECT(hardware == adapters.size());
}
#else
void TestGraphicsCardBoundary() {
  std::printf("graphics cards through a stand-in Vulkan driver\n");
  const char* driver = IM2_FAKE_VULKAN_LIBRARY;
  isolation::SetEnvironment("IM2_FAKE_VULKAN_FAIL", nullptr);
  isolation::SetEnvironment("IM2_FAKE_VULKAN",
                            "integrated:8086:a780:Intel UHD;cpu:10005:0:llvmpipe;discrete:10de:2684:NVIDIA RTX");
  std::vector<GraphicsAdapter> adapters = ListVulkanAdapters(driver);
  EXPECT(adapters.size() == 2 && adapters[0].index == 2 && adapters[1].index == 0);
  if (adapters.size() != 2) {
    return;
  }
  const std::string intel = GraphicsAdapterKey(adapters[1], adapters);
  EXPECT(EffectiveVulkanAdapter(driver, 0).name == "Intel UHD");
  EXPECT(EffectiveVulkanAdapter(driver, -1).index == 2);
  EXPECT(!EffectiveVulkanAdapter(driver, 1).known);
  isolation::SetEnvironment("IM2_FAKE_VULKAN", "discrete:10de:2684:NVIDIA RTX;integrated:8086:a780:Intel UHD");
  adapters = ListVulkanAdapters(driver);
  const auto choice = ResolveGraphicsAdapter(intel, adapters);
  EXPECT(choice && choice->adapter.index == 1 && !choice->saved_missing);
  isolation::SetEnvironment("IM2_FAKE_VULKAN_FAIL", "create");
  EXPECT(ListVulkanAdapters(driver).empty());
  isolation::SetEnvironment("IM2_FAKE_VULKAN_FAIL", nullptr);
  isolation::SetEnvironment("IM2_FAKE_VULKAN", "cpu:10005:0:llvmpipe");
  EXPECT(ListVulkanAdapters(driver).empty());
  EXPECT(adapters.size() == 2 && adapters[0].location.empty() && adapters[0].max_resolution_scale == 4);
  isolation::SetEnvironment("IM2_FAKE_VULKAN", "discrete:10de:1:Twin@a1;discrete:10de:1:Twin@b2");
  adapters = ListVulkanAdapters(driver);
  EXPECT(adapters.size() == 2 && adapters[0].location == "uuid-a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1");
  if (adapters.size() == 2) {
    const std::string twin = GraphicsAdapterKey(adapters[1], adapters);
    isolation::SetEnvironment("IM2_FAKE_VULKAN", "discrete:10de:1:Twin@b2;discrete:10de:1:Twin@a1");
    const auto moved = ResolveGraphicsAdapter(twin, ListVulkanAdapters(driver));
    EXPECT(moved && moved->adapter.index == 0 && !moved->saved_missing);
  }
  isolation::SetEnvironment("IM2_FAKE_VULKAN", "small:10de:1:Small card");
  adapters = ListVulkanAdapters(driver);
  EXPECT(adapters.size() == 1 && adapters[0].max_resolution_scale == 2);
  isolation::SetEnvironment("IM2_FAKE_VULKAN", "limited:10de:1:Old card;integrated:8086:a780:Intel UHD");
  adapters = ListVulkanAdapters(driver);
  EXPECT(adapters.size() == 1 && adapters[0].index == 1);
  EXPECT(EffectiveVulkanAdapter(driver, -1).index == 1);
  EXPECT(!EffectiveVulkanAdapter(driver, 0).known);
  EXPECT(ListVulkanAdapters("libim2-no-such-vulkan.so.1").empty());
  isolation::SetEnvironment("IM2_FAKE_VULKAN", nullptr);
}
#endif

void TestReadouts() {
  std::printf("window title, frame counter and measured frame rate\n");
  using Clock = FrameSampler::Clock;
  const auto at = [](double seconds) {
    return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(100 + seconds)));
  };
  FrameSampler sampler;
  int samples = 0;
  for (int i = 0; i <= 120; ++i) {
    samples += sampler.Count(at(i / 60.0));
  }
  GuestFrameStats stats = sampler.Stats(at(2.0));
  EXPECT(samples >= 1 && samples <= 2);
  EXPECT(std::abs(stats.fps - 60.0) < 0.6);
  EXPECT(std::abs(stats.frame_time_ms - 1000.0 / 60.0) < 0.2);
  EXPECT(std::abs(sampler.Stats(at(2.5)).fps - 60.0) < 0.6);
  EXPECT(sampler.Stats(at(12.0)).fps < 7.0);
  EXPECT(sampler.Stats(at(1000.0)).fps < 0.1);
  for (int i = 1; i <= 90; ++i) {
    sampler.Count(at(1000.0 + i / 30.0));
  }
  stats = sampler.Stats(at(1003.0));
  EXPECT(std::abs(stats.fps - 30.0) < 0.6);

  const GuestFrameStats measured{29.97, 33.4, 100};
  const std::string name = "Iron Man 2 Recompiled";
  EXPECT(ComposeWindowTitle({false, 29.97, false, 1}) == name);
  EXPECT(ComposeWindowTitle({true, 29.97, false, 3}) == name + " | FPS: 29.97");
  EXPECT(ComposeWindowTitle({false, 29.97, true, 3}) == name + " | 3840x2160");
  EXPECT(ComposeWindowTitle({true, 60.0, true, 1}) == name + " | 1280x720 | FPS: 60.00");
  EXPECT(ComposeWindowTitle({true, 60.0, true, 2}) == name + " | 2560x1440 | FPS: 60.00");
  EXPECT(ComposeWindowTitle({true, 60.0, true, 3}) == name + " | 3840x2160 | FPS: 60.00");
  EXPECT(ComposeWindowTitle({true, 21.33, true, 4}) == name + " | 5120x2880 | FPS: 21.33");
  EXPECT(ComposeWindowTitle({true, std::nullopt, true, 2}) == name + " | 2560x1440");
  // An invalid setting never reaches the title as a dimension.
  for (const int scale : {std::numeric_limits<int>::min(), -1, 0}) {
    EXPECT(ComposeWindowTitle({false, std::nullopt, true, scale}) == name + " | 1280x720");
  }
  for (const int scale : {5, 8, 7625, std::numeric_limits<int>::max()}) {
    EXPECT(ComposeWindowTitle({false, std::nullopt, true, scale}) == name + " | 5120x2880");
  }
  // VdSwap's width and height travel on the guest stack, so the hook must not read them out of registers.
  const std::string hook = isolation::ReadText(fs::path(IM2_REPO_ROOT) / "src/window_host.cpp");
  EXPECT(Has(hook, "REX_HOOK_RAW(__imp__VdSwap)") && !Has(hook, "ctx.r11") && !Has(hook, "ctx.r12"));

  EXPECT(FrameCounterText(measured) == "30 FPS  33.4 ms");
  EXPECT(!FrameCounterVisible(false, measured));
  EXPECT(!FrameCounterVisible(true, GuestFrameStats{}));
  EXPECT(FrameCounterVisible(true, measured));
  for (const float scale : {1.0f, 1.5f, 2.25f}) {
    const float font = 18.0f * scale;
    const CornerPanel panel = CornerPanelAt(800.0f, font, font * 8, font, FrameCounterSlot());
    EXPECT(panel.x0 > 0 && panel.x1 < 800.0f && panel.y0 > 0 && panel.text_x > panel.x0);
  }
}

void TestFrameCounterKey() {
  std::printf("F2 and key repeat\n");
  const std::string overlay = isolation::ReadText(fs::path(IM2_REPO_ROOT) / "src/frame_counter.cpp");
  EXPECT(Has(overlay, "event.key != rex::VirtualKey::kF2"));
  EXPECT(Has(overlay, "event.modifiers != rex::KeyModifiers::kNone"));
  EXPECT(Has(overlay, "event.handled = true;"));
  EXPECT(Has(overlay, "if (!event.repeat) {"));
  EXPECT(Has(overlay, "Settings().show_frame_counter.Get() ? \"false\" : \"true\""));
  im2_test::SetFlag("iron_man_2_show_frame_counter", "false");
  EXPECT(im2_test::SetFlag("iron_man_2_show_frame_counter", "true") && im2_test::GetFlag("iron_man_2_show_frame_counter") == "true");
  EXPECT(im2_test::SetFlag("iron_man_2_show_frame_counter", "false") && im2_test::GetFlag("iron_man_2_show_frame_counter") == "false");
}

void TestLauncherTheme() {
  std::printf("status colors and the red and gold theme\n");
  const trg::Theme theme = LauncherTheme();
  const trg::Theme stock = trg::Theme::Midnight();
  const auto same = [](const ImVec4& a, const ImVec4& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; };
  EXPECT(same(theme.good, stock.good) && same(theme.good_dot, stock.good_dot));
  EXPECT(same(theme.warn, stock.warn) && same(theme.warn_dot, stock.warn_dot));
  EXPECT(theme.good.y > theme.good.x && theme.good.y > theme.good.z);
  EXPECT(!same(theme.accent, stock.accent) && theme.accent.x > theme.accent.z);
  const std::string pages = isolation::ReadText(fs::path(IM2_REPO_ROOT) / "src/launcher_pages.cpp");
  EXPECT(Has(pages, "ui.StatusCard(trg::Status::kReady, info.can_start ? \"Ready to play\""));
  const std::string launcher = isolation::ReadText(fs::path(IM2_REPO_ROOT) / "src/launcher.cpp");
  EXPECT(Has(launcher, "c.theme = LauncherTheme();"));
}

void TestRenderScales() {
  std::printf("render resolution choices\n");
  constexpr const char* kRecommended = " \xE2\x80\x94 Recommended for 1440p";
  EXPECT(ResolutionScaleLabel(1, "Original", kRecommended) == "Original \xE2\x80\x94 1280x720");
  EXPECT(ResolutionScaleLabel(2, "Original", kRecommended) ==
         std::string("2x \xE2\x80\x94 2560x1440") + kRecommended);
  EXPECT(ResolutionScaleLabel(3, "Original", kRecommended) == "3x \xE2\x80\x94 3840x2160");
  EXPECT(ResolutionScaleLabel(4, "Original", kRecommended) == "4x \xE2\x80\x94 5120x2880");
  EXPECT(kMaxResolutionScale == 4);
  EXPECT(SupportedResolutionScale(0) == 1 && SupportedResolutionScale(8) == 4);
  EXPECT(SupportedResolutionScale(5, 3) == 3 && SupportedResolutionScale(3, 0) == 1);
  EXPECT(SupportedResolutionScale(8, 12) == 4);
  constexpr uint64_t kMiB = uint64_t(1) << 20;
  const std::pair<uint64_t, int> buffers[] = {{0, 1},           {2048 * kMiB, 2}, {4096 * kMiB, 2},
                                              {4608 * kMiB, 3}, {8192 * kMiB, 4}, {~uint64_t(0), 4}};
  for (const auto& [bytes, scale] : buffers) {
    EXPECT(MaxResolutionScaleFor(bytes) == scale);
  }
  EXPECT(MaxD3D12ResolutionScale(false, 40) == 1);
  const std::pair<uint32_t, int> bits[] = {{0, 1}, {31, 2}, {32, 2}, {33, 4}, {40, 4}, {64, 4}};
  for (const auto& [address_bits, scale] : bits) {
    EXPECT(MaxD3D12ResolutionScale(true, address_bits) == scale);
  }
  const fs::path sdk = fs::path(IM2_REPO_ROOT) / "out/rexglue-sdk-src";
  EXPECT(Has(isolation::ReadText(sdk / "include/rex/graphics/pipeline/texture/cache.h"),
             "kMaxDrawResolutionScaleAlongAxis = 7;"));
  EXPECT(Has(isolation::ReadText(sdk / "include/rex/graphics/shared_memory.h"), "kBufferSizeLog2 = 29;"));
  const std::string clamp = isolation::ReadText(sdk / "src/graphics/d3d12/texture_cache.cpp");
  EXPECT(Has(clamp, "provider.GetTiledResourcesTier() < D3D12_TILED_RESOURCES_TIER_1"));
  EXPECT(Has(clamp, "uint64_t(SharedMemory::kBufferSize) * (scale_x * scale_y) - 1"));
}

std::filesystem::path ExecutableFolder() {
#if defined(_WIN32)
  wchar_t path[32768];
  const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
  return std::filesystem::path(std::wstring(path, length)).parent_path();
#else
  return std::filesystem::canonical("/proc/self/exe").parent_path();
#endif
}

void TestResolutionLimit(isolation::TestSandbox& sandbox) {
  std::printf("saved render resolutions above what is drawn\n");
  const Folders early = MakeFolders(sandbox, "# mine\nresolution_scale = 8\n");
  LoadPlayerSettings(early.settings);
  EXPECT(im2_test::GetFlag("resolution_scale") == "8");

  int listed = 0;
  std::vector<GraphicsAdapter> cards = kCards;
  const auto list = [&] {
    ++listed;
    return cards;
  };
  ApplyResolutionLimit(early.settings, list);
  EXPECT(im2_test::GetFlag("resolution_scale") == "4");
  EXPECT(Has(isolation::ReadText(early.settings), "iron_man_2.resolution_scale = 4"));
  EXPECT(Has(isolation::ReadText(early.settings), "# mine"));
  GameSettings settings;
  settings.Capture(early.settings, early.shipped);
  EXPECT(settings.Get("resolution_scale") == "4");

  const auto start = [&](const std::string& lines) {
    for (const char* key : {"resolution_scale", "draw_resolution_scale_x", "draw_resolution_scale_y",
                            kGraphicsAdapterSetting}) {
      im2_test::ResetFlag(key);
    }
    const Folders folders = MakeFolders(sandbox, lines);
    LoadPlayerSettings(folders.settings);
    ApplyResolutionLimit(folders.settings, list);
    return isolation::ReadText(folders.settings);
  };
  std::string file = start("draw_resolution_scale_x = 8\ndraw_resolution_scale_y = 8\n");
  EXPECT(im2_test::GetFlag("draw_resolution_scale_x") == "4");
  EXPECT(Has(file, "gpu.resolution_scale_x = 4") && Has(file, "gpu.resolution_scale_y = 4"));
  for (const char* saved : {"5", "6", "7"}) {
    file = start(std::string("resolution_scale = ") + saved + "\n");
    EXPECT(file == "iron_man_2.resolution_scale = 4\n" + kWindowUnits && im2_test::GetFlag("resolution_scale") == "4");
  }
  file = start("resolution_scale = 4\n");
  EXPECT(file == "iron_man_2.resolution_scale = 4\n" + kWindowUnits && im2_test::GetFlag("resolution_scale") == "4");
  listed = 0;
  file = start("resolution_scale = 1\n");
  EXPECT(listed == 0 && file == "iron_man_2.resolution_scale = 1\n" + kWindowUnits);

  cards[1].max_resolution_scale = 2;
  const std::string weak = "iron_man_2_graphics_adapter = \"" + GraphicsAdapterKey(cards[1], cards) + "\"\n";
  file = start(weak + "resolution_scale = 8\n");
  EXPECT(im2_test::GetFlag("resolution_scale") == "2");
  EXPECT(Has(file, "iron_man_2.resolution_scale = 2"));
  file = start(weak + "resolution_scale = 3\n");
  EXPECT(im2_test::GetFlag("resolution_scale") == "2");
  EXPECT(Has(file, "resolution_scale = 3"));
  cards[0].max_resolution_scale = 3;
  file = start("iron_man_2_graphics_adapter = \"1002:1:1:0:Removed Card\"\nresolution_scale = 8\n");
  EXPECT(im2_test::GetFlag("resolution_scale") == "3");
  EXPECT(Has(file, "iron_man_2.resolution_scale = 4"));
  for (const char* key : {"resolution_scale", "draw_resolution_scale_x", "draw_resolution_scale_y",
                          kGraphicsAdapterSetting}) {
    im2_test::ResetFlag(key);
  }
}

// The dropdown's value is what the player file keeps, what the next process draws and what the title shows.
void TestResolutionChain(isolation::TestSandbox& sandbox) {
  std::printf("render resolution from the dropdown to the renderer and the title\n");
  const auto reset = [] {
    for (const char* key : {"resolution_scale", "draw_resolution_scale_x", "draw_resolution_scale_y"}) {
      im2_test::ResetFlag(key);
    }
  };
  const std::pair<int, const char*> scales[] = {
      {1, "1280x720"}, {2, "2560x1440"}, {3, "3840x2160"}, {4, "5120x2880"}};
  for (const auto& [scale, size] : scales) {
    reset();
    const std::string value = std::to_string(scale);
    EXPECT(Has(ResolutionScaleLabel(scale, "Original", ""), size));
    const Folders folders = MakeFolders(sandbox, "");
    GameSettings chosen;
    chosen.Capture(folders.settings, folders.shipped);
    chosen.Set("resolution_scale", value);
    EXPECT(chosen.Save());
    // Original is the default, which the player file leaves out.
    EXPECT(Has(isolation::ReadText(folders.settings), "iron_man_2.resolution_scale = " + value) == (scale != 1));

    reset();
    LoadPlayerSettings(folders.settings);
    ApplyResolutionScale();
    EXPECT(im2_test::GetFlag("draw_resolution_scale_x") == value);
    EXPECT(im2_test::GetFlag("draw_resolution_scale_y") == value);
    GameSettings restored;
    restored.Capture(folders.settings, folders.shipped);
    EXPECT(restored.Get("resolution_scale") == value);
    EXPECT(ComposeWindowTitle({false, std::nullopt, true, std::stoi(im2_test::GetFlag("resolution_scale"))}) ==
           std::string("Iron Man 2 Recompiled | ") + size);
  }
  reset();
  const std::string pages = isolation::ReadText(fs::path(IM2_REPO_ROOT) / "src/launcher_pages.cpp");
  EXPECT(Has(pages, "options.push_back({std::to_string(scale), ResolutionScaleLabel(scale,"));
}

void TestAntiAliasingChain(isolation::TestSandbox& sandbox) {
  std::printf("anti-aliasing from the dropdown to the renderer setting\n");
  for (const std::string value : {"fxaa", "fxaa_extreme", "none"}) {
    im2_test::ResetFlag("swap_post_effect");
    const Folders folders = MakeFolders(sandbox, "");
    GameSettings chosen;
    chosen.Capture(folders.settings, folders.shipped);
    chosen.Set("swap_post_effect", value);
    EXPECT(chosen.Save());

    im2_test::ResetFlag("swap_post_effect");
    LoadPlayerSettings(folders.settings);
    EXPECT(im2_test::GetFlag("swap_post_effect") == value);
    GameSettings restored;
    restored.Capture(folders.settings, folders.shipped);
    EXPECT(restored.Get("swap_post_effect", "none") == value);
  }
  im2_test::ResetFlag("swap_post_effect");
}

void TestMultisamplingOnPixelShaderPaths(isolation::TestSandbox& sandbox) {
  std::printf("multisampling on host and pixel shader render target paths\n");
  Fixture fixture(MakeFolders(sandbox, ""));
  fixture.cards[1].pixel_shader_edram = true;
#if !defined(_WIN32)
  im2_test::SetFlag("render_target_path_vulkan", "fsi");
#endif
  EXPECT(Changed(ActivatePage(fixture, "Graphics"), {"native_2x_msaa"}));
  fixture.settings.Set(kGraphicsAdapterSetting, GraphicsAdapterKey(fixture.cards[1], fixture.cards));
  const PageWalk fixed = ActivatePage(fixture, "Graphics");
  EXPECT(!fixed.changed.count("native_2x_msaa") && fixed.changed.count("anisotropic_override"));
  EXPECT(fixture.settings.Get("native_2x_msaa") == "true");
  im2_test::ResetFlag("render_target_path_vulkan");
}

void TestTextureFilteringDefault(isolation::TestSandbox& sandbox) {
  std::printf("texture filtering default and saved choices\n");
  const auto start = [&](const std::string& lines) {
    im2_test::ResetFlag("anisotropic_override");
    const Folders folders = MakeFolders(sandbox, lines);
    LoadPlayerSettings(folders.settings);
    GameSettings settings;
    settings.Capture(folders.settings, folders.shipped);
    const std::string loaded = isolation::ReadText(folders.settings);
    EXPECT(settings.Save() && isolation::ReadText(folders.settings) == loaded);
    return settings.Get("anisotropic_override");
  };
  EXPECT(start("") == "3");
  for (const char* saved : {"-1", "0", "2", "5"}) {
    EXPECT(start(std::string("anisotropic_override = ") + saved + "\n") == saved);
  }
  im2_test::ResetFlag("anisotropic_override");
}

void TestGraphicsPageLimit(isolation::TestSandbox& sandbox) {
  std::printf("render resolution on a card that draws less\n");
  Fixture fixture(MakeFolders(sandbox, ""));
  fixture.cards[1].max_resolution_scale = 2;
  fixture.settings.Set("resolution_scale", "7");
  fixture.Show("Graphics");
  EXPECT(fixture.settings.Get("resolution_scale") == "4");
  fixture.settings.Set(kGraphicsAdapterSetting, GraphicsAdapterKey(fixture.cards[1], fixture.cards));
  fixture.Frames(3);
  EXPECT(fixture.settings.Get("resolution_scale") == "2");
}

void TestLanguages() {
  std::printf("one Language: order, default and the English game under Portuguese (Brazil)\n");
  const std::pair<const char*, uint32_t> order[] = {{"en", 1}, {"pt-BR", 1}, {"fr", 4}, {"de", 3}, {"it", 6}, {"es", 5}};
  EXPECT(kLanguages.size() == std::size(order));
  for (size_t i = 0; i < std::size(order); ++i) {
    EXPECT(std::string_view(kLanguages[i].key) == order[i].first);
    EXPECT(LanguageFor(order[i].first).xbox_language == order[i].second);
  }
  EXPECT(std::string_view(kLanguages[1].label) == "Portugu\xC3\xAAs (Brasil)");
  EXPECT(std::string_view(kLanguageDefault) == "en" && std::string_view(LanguageFor("").key) == "en");
  EXPECT(std::string_view(LanguageFor("klingon").key) == "en");
  // The launcher follows the one setting while it changes: Portuguese (Brazil), then any other language is English.
  for (const auto& [key, id] : order) {
    localization::SetActiveLanguage(key);
    EXPECT(localization::PortugueseBrazilSelected() == (std::string_view(key) == kPortugueseBrazilKey));
    EXPECT((std::string_view(Tr("Skip intro")) == "Skip intro") == (std::string_view(key) != kPortugueseBrazilKey));
  }
  localization::SetActiveLanguage(kLanguageDefault);
}

void TestAchievementToast() {
  std::printf("achievement toast switch and heading\n");
  localization::SetActiveLanguage(kLanguageDefault);
  const AchievementToastSettings english = ResolveAchievementToastSettings(true);
  EXPECT(english.enabled && english.heading == "Achievement Unlocked");
  localization::SetActiveLanguage(kPortugueseBrazilKey);
  const AchievementToastSettings portuguese = ResolveAchievementToastSettings(true);
  EXPECT(portuguese.heading == "Conquista Desbloqueada");
  EXPECT(!ResolveAchievementToastSettings(false).enabled);
  localization::SetActiveLanguage(kLanguageDefault);

  // The SDK's Push gates on this function: off never queues, on queues up to the limit.
  namespace overlay = rex::ui;
  EXPECT(!overlay::ShouldQueueAchievementToast(false, 0));
  EXPECT(overlay::ShouldQueueAchievementToast(true, 0));
  EXPECT(overlay::ShouldQueueAchievementToast(true, overlay::kMaxQueuedAchievementToasts - 1));
  EXPECT(!overlay::ShouldQueueAchievementToast(true, overlay::kMaxQueuedAchievementToasts));

  ApplyAchievementToastSettings(false);
  ApplyAchievementToastSettings(true);
}

void TestPlayRelaunchAndWindowMigration(isolation::TestSandbox& sandbox) {
  std::printf("Play relaunch decision, CLI/TOML precedence, player window preservation and DPI migration\n");
  im2_test::RegisterPortSettings();

  const auto reset_launcher_flags = [] {
    ResetSetting("iron_man_2.launcher");
    ResetSetting("iron_man_2.skip_launcher");
    ResetSetting("iron_man_2.relaunch_attempt");
    ClearRememberedPlayerWindow();
  };

  const auto cli_from = [](std::initializer_list<std::string> items) {
    const std::vector<std::string> vec(items);
    return ResolveLauncherCliOverrides(vec);
  };

  // First run without skip_launcher opens the launcher when game files are ready.
  reset_launcher_flags();
  EXPECT(DecideShowLauncher(true, cli_from({}), false));

  // Child process receiving canonical --iron_man_2.skip_launcher=true skips the launcher even if player TOML has
  // iron_man_2.launcher = true and iron_man_2.skip_launcher = false.
  {
    const Folders folders = MakeFolders(sandbox, "iron_man_2.launcher = true\niron_man_2.skip_launcher = false\n");
    LoadPlayerSettings(folders.settings);
    const LauncherCliOverrides cli = cli_from({"--iron_man_2.skip_launcher=true", "--iron_man_2.relaunch_attempt=1"});
    EXPECT(cli.skip_launcher.has_value() && *cli.skip_launcher);
    EXPECT(cli.relaunch_attempt == 1);
    EXPECT(!DecideShowLauncher(true, cli, false));
    // Transient flag is reset after consumption so a later check does not skip unexpectedly.
    EXPECT(!Settings().skip_launcher.Get());
    EXPECT(DecideShowLauncher(true, cli_from({}), false));
    // Missing game files always open the launcher even with skip_launcher=true.
    EXPECT(ShouldShowLauncher(folders.game, cli));
  }

  // Legacy alias --iron_man_2_skip_launcher=true and bare --iron_man_2_skip_launcher are accepted.
  reset_launcher_flags();
  EXPECT(!DecideShowLauncher(true, cli_from({"--iron_man_2_skip_launcher=true"}), false));
  EXPECT(!DecideShowLauncher(true, cli_from({"--iron_man_2_skip_launcher"}), false));

  // Duplicate/conflicting CLI flags follow last-wins precedence; CLI --iron_man_2.launcher=true beats TOML false.
  {
    const Folders folders = MakeFolders(sandbox, "iron_man_2.launcher = false\n");
    LoadPlayerSettings(folders.settings);
    EXPECT(!DecideShowLauncher(true, cli_from({}), false));
    EXPECT(DecideShowLauncher(true, cli_from({"--iron_man_2.launcher=true"}), false));
    const LauncherCliOverrides dup_skip =
        cli_from({"--iron_man_2_skip_launcher=true", "--iron_man_2.skip_launcher=false", "--iron_man_2.skip_launcher=true"});
    EXPECT(dup_skip.skip_launcher.has_value() && *dup_skip.skip_launcher);
    EXPECT(!DecideShowLauncher(true, dup_skip, false));
    const LauncherCliOverrides dup_show = cli_from({"--iron_man_2.skip_launcher=true", "--no-iron_man_2.skip_launcher"});
    EXPECT(dup_show.skip_launcher.has_value() && !*dup_show.skip_launcher);
    EXPECT(DecideShowLauncher(true, cli_from({"--iron_man_2.launcher=true", "--no-iron_man_2.skip_launcher"}), false));
  }

  // RememberPlayerWindow preserves the player's 1280x720/monitor=1 settings across PrepareLauncherWindow, while
  // MarkWindowCreated records the live created window so WindowChanged distinguishes unchanged vs changed windows.
  reset_launcher_flags();
  {
    const Folders folders = MakeFolders(sandbox, "ui.window_width = 1280\nui.window_height = 720\nui.monitor = 1\n"
                                                 "ui.fullscreen = false\n" + kWindowUnits);
    LoadPlayerSettings(folders.settings);
    RememberPlayerWindow();
    SetSettingText("ui.window_width", "1600");
    SetSettingText("ui.window_height", "900");
    SetSettingText("ui.monitor", "0");
    SetSettingText("ui.fullscreen", "false");
    GameSettings settings;
    settings.Capture(folders.settings, folders.shipped);
    settings.CaptureLateRegistered();
    settings.MarkWindowCreated();
    EXPECT(settings.Get("window_width") == "1280" && settings.Get("window_height") == "720");
    EXPECT(settings.Get("monitor") == "1" && settings.Get("fullscreen") == "false");
    EXPECT(settings.WindowChanged());
    settings.Set("window_width", "1600");
    settings.Set("window_height", "900");
    EXPECT(!settings.WindowChanged());
    ClearRememberedPlayerWindow();
  }

  // Window-size units migration: legacy files convert once at 125% DPI, write canonical iron_man_2.window_size_units,
  // and stay idempotent on repeated runs (whether marked with legacy or canonical key).
  {
    const std::string logical = "ui.window_width = 1280\nui.window_height = 720\n";
    const std::string migrated = MigrateWindowSizeUnits(logical, 1.25);
    EXPECT(Has(migrated, "ui.window_width = 1600") && Has(migrated, "ui.window_height = 900"));
    EXPECT(Has(migrated, "iron_man_2.window_size_units = \"physical\""));
    EXPECT(MigrateWindowSizeUnits(migrated, 1.25) == migrated);
    const std::string legacy_marked = "iron_man_2_window_size_units = \"physical\"\nui.window_width = 1600\nui.window_height = 900\n";
    EXPECT(MigrateWindowSizeUnits(legacy_marked, 1.25) == legacy_marked);
  }

  reset_launcher_flags();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  isolation::ClearSessionLogEnvironment();
  isolation::TestSandbox sandbox;
  TestResolutionLimit(sandbox);
  TestResolutionChain(sandbox);
  TestAntiAliasingChain(sandbox);
  TestPageList();
  TestLauncherTheme();
  TestRenderScales();
  TestLanguages();
  TestAchievementToast();
  TestReadouts();
  TestFrameCounterKey();
  TestGraphicsCardIdentity();
  TestGraphicsCardStartup(sandbox);
  TestGraphicsCardBoundary();
  TestSettings(sandbox);
  TestRemovedSdkOverlayBinds(sandbox);
  TestGameWindowFit(sandbox);
  TestPlayGateAndHotkeys(sandbox);
  TestGraphicsPageLimit(sandbox);
  TestMultisamplingOnPixelShaderPaths(sandbox);
  TestTextureFilteringDefault(sandbox);
  TestTabOrder(sandbox);
  TestFocusOrder(sandbox);
  TestPlayButton(sandbox);
  TestKeyboardPages(sandbox);
  TestCaptureAndModals(sandbox);
  TestConfirmations(sandbox);
  TestKeyCaptureFocus(sandbox);
  TestPlayAndAchievementPages(sandbox);
  TestUpdateBannerFocus(sandbox);
  TestController(sandbox);
  TestAboutLinks(sandbox);
  TestSizes(sandbox);
  TestLocalization(sandbox);
  TestLanguageSwitch(sandbox);
  TestPlayRelaunchAndWindowMigration(sandbox);
  EXPECT(sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
