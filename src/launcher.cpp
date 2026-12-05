#include "launcher.h"

#include <algorithm>
#include <cfloat>
#include <map>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/ui/image_decode.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/version.h>

#include "trg/headers.h"
#include "trg/launcher.h"
#include "trg/platform.h"

#include "aspect_ratio.h"
#include "dpi.h"
#include "frame_rate.h"
#include "internal_render_scale.h"
#include "game_files.h"
#include "graphics_adapters.h"
#include "imgui_gamepad.h"
#include "incident_page.h"
#include "keybinds.h"
#include "language.h"
#include "launcher_achievements.h"
#include "launcher_assets.h"
#include "launcher_quit.h"
#include "localization/active_language.h"
#include "localization/ui_text.h"
#include "log_filter.h"
#include "active_log.h"
#include "page_icons.h"
#include "platform.h"
#include "play_gate.h"
#include "port_version.h"
#include "session_lifecycle.h"
#include "settings.h"
#include "update_config.h"
#include "updater/update_ui.h"
#include "window_host.h"

namespace iron_man_2 {
namespace {

// Logical pixels.
constexpr std::pair<int, int> kLauncherWindowSize = {1280, 720};
// Share of the primary display's work area the launcher may take.
constexpr double kLauncherMaxShare = 0.9;
// How long the saved message stays on screen before the game starts.
constexpr double kPlayFeedbackSeconds = 0.4;
constexpr ImGuiConfigFlags kNavFlags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;

const ImVec4 kAccent = ImVec4(0.98f, 0.72f, 0.33f, 1.0f);
const ImVec4 kGood = ImVec4(0.23f, 0.14f, 0.07f, 1.0f);
const ImVec4 kAction = ImVec4(0.65f, 0.18f, 0.20f, 1.0f);
const ImVec4 kActionLink = ImVec4(1.0f, 0.74f, 0.39f, 1.0f);

constexpr const char* kAuthorUrl = "https://github.com/saulob";
constexpr const char* kRepositoryUrl = "https://github.com/saulob/iron-man-2-recompiled";
constexpr const char* kSponsorUrl = "https://github.com/sponsors/saulob";

trg::Theme LauncherTheme() {
  trg::Theme theme = trg::Theme::Midnight().WithAccent(kAccent).WithAction(kAction, kAccent, kActionLink);
  theme.good = kGood;
  theme.good_dot = kAccent;
  return theme;
}

trg::HeaderPainter LauncherHeader(ImTextureID art, float aspect) {
  return [art, aspect](const trg::HeaderContext& c) {
    c.draw->AddRectFilledMultiColor(c.min, c.max, IM_COL32(16, 18, 28, 255), IM_COL32(103, 29, 36, 255),
                                    IM_COL32(49, 24, 28, 255), IM_COL32(8, 10, 18, 255));
    const float width = c.max.x - c.min.x;
    const float height = c.max.y - c.min.y;
    c.draw->AddQuadFilled({c.min.x + width * 0.69f, c.min.y}, {c.max.x, c.min.y},
                         {c.max.x, c.max.y}, {c.min.x + width * 0.61f, c.max.y}, IM_COL32(132, 43, 38, 86));
    c.draw->AddQuadFilled({c.min.x + width * 0.82f, c.min.y}, {c.min.x + width * 0.84f, c.min.y},
                         {c.min.x + width * 0.78f, c.max.y}, {c.min.x + width * 0.76f, c.max.y},
                         IM_COL32(241, 159, 75, 38));
    const ImU32 clear = trg::Col(c.theme.bg, 0.0f), solid = trg::Col(c.theme.bg);
    c.draw->AddRectFilledMultiColor(ImVec2(c.min.x, c.max.y - height * 0.35f), c.max, clear, clear, solid, solid);
    if (art == ImTextureID{}) {
      return;
    }
    const float bottom = c.max.y + trg::layout::kBodyGap * c.scale;
    const float art_height = std::ceil(std::max(bottom - c.min.y,
        std::clamp(ImGui::GetMainViewport()->Size.y * 0.2f, 120.0f * c.scale, 190.0f * c.scale) * 1.15f));
    const float top_crop = std::min(art_height - (bottom - c.min.y), art_height * 0.12f);
    const float left = c.max.x - std::round(art_height * aspect);
    c.draw->PushClipRect(c.min, ImVec2(c.max.x, bottom), false);
    c.draw->AddImage(ImTextureRef(art), ImVec2(left, c.min.y), ImVec2(c.max.x, bottom),
                     ImVec2(0.0f, top_crop / art_height), ImVec2(1.0f, (bottom - c.min.y + top_crop) / art_height));
    c.draw->PopClipRect();
  };
}

std::unique_ptr<rex::ui::ImmediateTexture> LoadLauncherImage(rex::ui::ImmediateDrawer* drawer, const char* file,
                                                             bool whiten_transparent = false) {
  if (!drawer) {
    return nullptr;
  }
  const std::filesystem::path path = LauncherImagePath(rex::filesystem::GetExecutableFolder(), file);
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    REXLOG_WARN("Launcher image not found: {}", file);
    return nullptr;
  }
  const std::vector<uint8_t> encoded((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  int width = 0;
  int height = 0;
  std::vector<uint8_t> pixels = rex::ui::DecodeImageRGBA(encoded.data(), encoded.size(), width, height);
  if (pixels.empty() || width <= 0 || height <= 0) {
    REXLOG_WARN("Launcher image could not be decoded: {}", file);
    return nullptr;
  }
  if (whiten_transparent) {
    // Transparent texels are white too, so linear filtering does not darken the icon edge.
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
      if (pixels[i + 3] == 0) pixels[i] = pixels[i + 1] = pixels[i + 2] = 255;
    }
  }
  return drawer->CreateTexture(uint32_t(width), uint32_t(height), rex::ui::ImmediateTextureFilter::kLinear, false,
                               pixels.data());
}

trg::Fonts g_fonts;
float g_font_density = 1.0f;

GameFiles::State CheckAndLogGameFiles(const std::filesystem::path& game_dir) {
  const GameFiles check = CheckGameFiles(game_dir);
  if (check.state == GameFiles::kUnsupported || check.state == GameFiles::kIncomplete) {
    REXLOG_WARN("Game data: {}", check.detail);
  }
  return check.state;
}

// Written by the install job, read once the Task has finished.
struct InstallOutcome {
  InstallResult result;
  GameFiles::State files = GameFiles::kMissing;
};

const char* TranslateLauncherText(const char* english) { return Tr(english); }

std::string Size(int width, int height) {
  return std::to_string(width) + " \xC3\x97 " + std::to_string(height);
}

std::string DisplayUrl(const char* url) {
  const std::string text = url;
  const size_t scheme = text.find("://");
  return scheme == std::string::npos ? text : text.substr(scheme + 3);
}

std::vector<trg::Option> RenderResolutionOptions() {
  std::vector<trg::Option> options;
  for (int scale = 1; scale <= 4; ++scale) {
    std::string label = scale == 1 ? std::string(Tr("Original")) : std::to_string(scale) + "x";
    options.push_back({std::to_string(scale), label});
  }
  return options;
}

std::vector<trg::Option> AspectRatioOptions() {
  std::vector<trg::Option> options;
  for (const AspectRatioInfo& info : kAspectRatios) {
    if (info.supported) {
      options.push_back({info.key, info.label});
    }
  }
  return options;
}

std::vector<trg::Option> FrameRateOptions() {
  std::vector<trg::Option> options;
  for (const auto& [value, label] : FrameRateChoices()) {
    options.push_back({value, label});
  }
  return options;
}

std::vector<trg::Option> LanguageOptions() {
  std::vector<trg::Option> options;
  for (const LanguageSetting& language : kLanguages) {
    options.push_back({language.key, language.label});
  }
  return options;
}

class LauncherDialog;
LauncherDialog* g_dialog = nullptr;

class LauncherDialog final : public rex::ui::ImGuiDialog {
 public:
  LauncherDialog(rex::ui::ImGuiDrawer* drawer, LauncherPaths paths, GameSettings& settings,
                 LauncherCallbacks callbacks)
      : ImGuiDialog(drawer),
        paths_(std::move(paths)),
        cb_(std::move(callbacks)),
        settings_(settings),
        monitors_(ListMonitors()),
        graphics_adapters_(ListGraphicsAdapters()) {
    g_dialog = this;
    RecoverInterruptedInstall(paths_.game_dir);
    game_files_ = CheckAndLogGameFiles(paths_.game_dir);
    header_art_ = LoadLauncherImage(paths_.immediate_drawer, "header-art.png");
    sponsor_icon_ = LoadLauncherImage(paths_.immediate_drawer, "sponsor-heart.png", true);
    trg::SetTranslator(&TranslateLauncherText);
    localization::SetActiveLanguage(settings_.Get(kUiLanguageSetting, kLanguageDefault));
    incident_page_ = std::make_unique<IncidentPage>(IncidentPlaces());
    incident_page_->CheckReports(ConfiguredIncidentService());
    launcher_ = std::make_unique<trg::Launcher>(MakeConfig());
    updater_ = std::make_unique<trg::update::UpdateController>(MakeUpdateConfig(PortFolder()));
    updater_->StartCheck();
    if (WindowFullscreen()) {
      restore_when_windowed_ = true;
      RequestFullscreen(false);
    } else {
      StartInSavedState();
    }
  }

  ~LauncherDialog() override {
    if (g_dialog == this) {
      g_dialog = nullptr;
    }
  }

  void FileDropped(const std::filesystem::path& path) {
    if (done_ || starting_ || install_.running()) {
      return;
    }
    if (const int play = launcher_->FindPage("Play"); play >= 0) {
      launcher_->GoToPage(play);
    }
    StartInstall(path);
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (done_) {
      return;
    }
    localization::SetActiveLanguage(settings_.Get(kUiLanguageSetting, kLanguageDefault));
    PollInstall();
    PollUpdate();
    TrackPlacement();
    if (!nav_taken_) {
      saved_nav_flags_ = io.ConfigFlags & kNavFlags;
      saved_has_gamepad_ = io.BackendFlags & ImGuiBackendFlags_HasGamepad;
      io.ConfigFlags |= kNavFlags;
      nav_taken_ = true;
    }
    gamepad_.Update(io, LocalInputAccepted());
    if (!starting_ && ImGui::IsKeyPressed(ImGuiKey_F11, false) && !fullscreen_gate_.Pending()) {
      ToggleLauncherFullscreen();
    }
    if (starting_ && ImGui::GetTime() - play_started_ >= kPlayFeedbackSeconds && !LeavingFullscreen()) {
      StartGame();
      return;
    }
    if (starting_) {
      // TRG's hotkeys read the same key state, so release it before Frame() runs.
      io.ClearInputKeys();
      io.ClearInputMouse();
    }
    ImGui::BeginDisabled(starting_);
    launcher_->SetRenderScale(g_font_density);
    const trg::Result result = launcher_->Frame();
    ImGui::EndDisabled();
    if (result == trg::Result::kNone && !starting_) {
      HandleUpdateAction(
          trg::update::DrawUpdateBanner(updater_->snapshot(), launcher_->config().theme, g_fonts));
    }
    if (starting_) {
      DrawStartingMessage();
    }
    switch (result) {
      case trg::Result::kPlay:
        RequestPlay();
        break;
      case trg::Result::kQuit:
        if (!starting_ && iron_man_2::LauncherQuitAllowed(ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
          Finish(cb_.quit);
        }
        break;
      case trg::Result::kNone:
        break;
    }
  }

  // Every PLAY (mouse, Enter, Xbox Start) ends here. The one save happens here; StartGame never saves.
  void RequestPlay() {
    if (starting_ || EvaluatePlayGate(install_.running(), game_files_, bool(cb_.play)) != PlayBlock::kNone) {
      return;
    }
    game_files_ = CheckAndLogGameFiles(paths_.game_dir);
    if (game_files_ != GameFiles::kReady || !launcher_->Save()) {
      return;
    }
    starting_ = true;
    play_started_ = ImGui::GetTime();
    launcher_->SetStatus("", 0.0);
  }

  void StartGame() {
    // The game builds its own runtime next; the one that read the achievements must be gone.
    achievements_.reset();
    achievements_tried_ = false;
    if (cb_.window_changed && cb_.window_changed()) {
      if (cb_.restart && cb_.restart()) {
        Finish(nullptr, true);
        return;
      }
      starting_ = false;
      launcher_->SetStatus(Tr("Could not start the game in a new window. Press Play to try again."), 8);
      return;
    }
    RestoreStartupWindow();
    Finish(cb_.play, true);
  }

  // Drawn outside the disabled frame so the message keeps full brightness.
  void DrawStartingMessage() {
    const char* kText = Tr("Settings saved. Starting game...");
    ImFont* font = g_fonts.semibold ? g_fonts.semibold : ImGui::GetFont();
    const float size = g_fonts.size * 1.25f;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 text_size = font->CalcTextSizeA(size, FLT_MAX, 0.0f, kText);
    const ImVec2 pos(vp->Pos.x + (vp->Size.x - text_size.x) * 0.5f,
                     vp->Pos.y + (vp->Size.y - text_size.y) * 0.5f);
    ImGui::GetForegroundDrawList()->AddText(font, size, pos, ImGui::GetColorU32(kAccent), kText);
  }

  // Runs inside the last frame; the in-game overlays share this ImGui context.
  void OnClose() override {
    if (updater_) {
      updater_->Cancel();
      if (updater_->Busy()) {
        updater_.release();
      }
    }
    ImGuiIO& io = GetIO();
    gamepad_.Release(io);
    io.ConfigFlags = (io.ConfigFlags & ~kNavFlags) | saved_nav_flags_;
    io.BackendFlags = (io.BackendFlags & ~ImGuiBackendFlags_HasGamepad) | saved_has_gamepad_;
  }

 private:
  void Finish(std::function<void()> action, bool starting_game = false) {
    done_ = true;
    if (updater_) {
      updater_->Cancel();
      if (updater_->Busy()) {
        // Do not join a network call on the UI thread when the launcher leaves.
        updater_.release();
      }
    }
    if (!skip_finish_save_) {
      SavePlacement(placement_.Flush());
    }
    REXLOG_INFO("{}", starting_game ? "Launcher closed, starting the game" : "Launcher closed");
    Close();
    if (action) {
      action();
    }
  }

  void* WindowHandle() const { return cb_.window_handle ? cb_.window_handle() : nullptr; }

  bool WindowFullscreen() const { return cb_.window_fullscreen && cb_.window_fullscreen(); }

  void StartInSavedState() {
    RestorePlacement();
    if (fullscreen_pref_.wanted()) {
      RequestFullscreen(true);
    }
  }

  void ToggleLauncherFullscreen() {
    const bool fullscreen = !WindowFullscreen();
    RequestFullscreen(fullscreen);
    fullscreen_pref_.UserSet(fullscreen);
    if (!settings_.SaveNow(LauncherFullscreenValues(fullscreen))) {
      REXLOG_WARN("Could not save the launcher fullscreen state");
    }
  }

  void RequestFullscreen(bool fullscreen) {
    fullscreen_gate_.Request(fullscreen);
    if (cb_.set_window_fullscreen) {
      cb_.set_window_fullscreen(fullscreen);
    }
  }

  // The game gets the window out of the launcher's temporary fullscreen.
  bool LeavingFullscreen() {
    if (!WindowFullscreen() || leave_gave_up_) {
      return false;
    }
    if (!leave_requested_) {
      leave_requested_ = true;
      leave_started_ = ImGui::GetTime();
      RequestFullscreen(false);
    }
    leave_gave_up_ = ImGui::GetTime() - leave_started_ >= FullscreenGate::kTimeoutSeconds;
    return !leave_gave_up_;
  }

  void RestorePlacement() {
    if (const auto placed = TakePreShowResult()) {
      startup_ = placed->startup;
      placement_ = PlacementTracker(placed->applied);
      return;
    }
    void* window = WindowHandle();
    const auto state = QueryWindowState(window);
    if (!state || WindowFullscreen()) {
      return;
    }
    const WindowPlacement saved = SavedLauncherPlacement();
    const bool restorable = PlacementIsVisible(saved, WorkAreas());
    startup_ = WindowPlacement{state->rect, state->maximized};
    placement_ = PlacementTracker(restorable ? std::optional<WindowPlacement>(saved) : std::nullopt);
    if (restorable) {
      ApplyWindowPlacement(window, saved);
    }
  }

  void TrackPlacement() {
    const double now = ImGui::GetTime();
    const FullscreenGate::Step step = fullscreen_gate_.Update(WindowFullscreen(), now);
    if (restore_when_windowed_) {
      if (!WindowFullscreen() && !fullscreen_gate_.Pending()) {
        restore_when_windowed_ = false;
        StartInSavedState();
      }
      return;
    }
    if (!startup_) {
      return;
    }
    if (step.restore) {
      if (const auto current = placement_.Current()) {
        ApplyWindowPlacement(WindowHandle(), *current);
      }
    }
    if (!step.observe) {
      return;
    }
    if (const auto state = QueryWindowState(WindowHandle())) {
      placement_.Observe(*state, WindowFullscreen(), now);
      SavePlacement(placement_.TakeSettled(now));
    }
  }

  void SavePlacement(const std::optional<WindowPlacement>& placement) {
    if (placement && !settings_.SaveNow(PlacementValues(*placement))) {
      REXLOG_WARN("Could not save the launcher window placement");
    }
  }

  // The game keeps the window it was created with, not the launcher's saved placement.
  void RestoreStartupWindow() {
    if (startup_ && !WindowFullscreen()) {
      ApplyWindowPlacement(WindowHandle(), *startup_);
    }
  }

  // One page entry with its sidebar icon; the icon is rendered at the exact pixel size the sidebar asks for and
  // cached for the life of the launcher.
  trg::Page MakePage(LauncherPage page, std::string name, std::string blurb,
                     std::function<void(trg::Ui&)> draw, std::function<bool()> needs_attention = nullptr) {
    trg::Page result;
    result.name = std::move(name);
    result.blurb = std::move(blurb);
    result.draw = std::move(draw);
    result.needs_attention = std::move(needs_attention);
    result.icon = [this, page](int pixels) { return PageIconTexture(page, pixels); };
    return result;
  }

  struct PageIconSlot {
    bool tried = false;
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
  };

  ImTextureID PageIconTexture(LauncherPage page, int physical_pixels) {
    if (!paths_.immediate_drawer || physical_pixels <= 0) {
      return ImTextureID{};
    }
    PageIconSlot& slot = page_icons_[std::make_pair(page, physical_pixels)];
    if (!slot.tried) {
      slot.tried = true;
      const std::vector<uint8_t> rgba = RenderPageIcon(page, physical_pixels);
      if (!rgba.empty()) {
        slot.texture = paths_.immediate_drawer->CreateTexture(uint32_t(physical_pixels), uint32_t(physical_pixels),
                                                              rex::ui::ImmediateTextureFilter::kLinear, false,
                                                              rgba.data());
      }
      if (!slot.texture) {
        REXLOG_WARN("Launcher sidebar icon unavailable: page {} at {} px", static_cast<int>(page), physical_pixels);
      }
    }
    return slot.texture ? reinterpret_cast<ImTextureID>(slot.texture.get()) : ImTextureID{};
  }

  trg::LauncherConfig MakeConfig() {
    trg::LauncherConfig c;
    c.settings = &settings_;
    // PLAY saves in RequestPlay, so a failed save keeps the launcher open.
    c.save_on_play = false;
    c.theme = LauncherTheme();
    c.note = "Play applies the changes. Save keeps them without starting.";
    c.hints = "Enter  Play     Alt+F4  Quit     Ctrl+S  Save";
    c.fonts = g_fonts;
    c.render_scale = g_font_density;
    c.on_file_drop = [this](const std::string& path) { FileDropped(PathFromUtf8(path)); };
    c.branding.title = "IRON MAN 2";
    c.branding.fade_into_page = false;
    c.branding.subtitle_segments = {
        {"PC PORT   \xC2\xB7   ", ""},
        {"v" + PortVersion() + "   \xC2\xB7   ", ""},
        {"BY SAULOB", kAuthorUrl},
    };
    c.branding.background = LauncherHeader(header_art_ ? reinterpret_cast<ImTextureID>(header_art_.get())
                                                      : ImTextureID{},
                                           header_art_ ? float(header_art_->width) / float(header_art_->height) : 3.0f);
    c.sponsor = {"Sponsor on GitHub", kSponsorUrl,
                 sponsor_icon_ ? reinterpret_cast<ImTextureID>(sponsor_icon_.get()) : ImTextureID{}};
    c.pages = {
        MakePage(LauncherPage::kPlay, "Play", "Check the game files and start playing.",
                 [this](trg::Ui& ui) { PagePlay(ui); }, [this] { return game_files_ != GameFiles::kReady; }),
        MakePage(LauncherPage::kDisplay, "Display", "Window, monitor and how the picture fits your screen.",
                 [this](trg::Ui& ui) { PageDisplay(ui); }),
        MakePage(LauncherPage::kGraphics, "Graphics", "Render resolution, anti-aliasing and texture filtering.",
                 [this](trg::Ui& ui) { PageGraphics(ui); }),
        MakePage(LauncherPage::kGameplay, "Gameplay",
                 "Language and on-screen information.",
                 [this](trg::Ui& ui) { PageGameplay(ui); }),
        MakePage(LauncherPage::kControls, "Controls", "Controller and keyboard.",
                 [](trg::Ui& ui) { PageControls(ui); }),
        MakePage(LauncherPage::kAchievements, "Achievements", "Your achievements on this PC.",
                 [this](trg::Ui& ui) { PageAchievements(ui); }),
        MakePage(LauncherPage::kBugReport, "Bug Report", "Report a problem and send it with one game log.",
                 [this](trg::Ui& ui) { incident_page_->Draw(ui, CurrentReportFacts()); },
                 [this] { return incident_page_->HasReportUpdates(); }),
        MakePage(LauncherPage::kAbout, "About", "About this port, and where your files and settings live.",
                 [this](trg::Ui& ui) { PageAbout(ui); }),
    };
    c.can_play = [this] {
      switch (EvaluatePlayGate(install_.running(), game_files_, bool(cb_.play))) {
        case PlayBlock::kInstalling:
          return trg::PlayCheck{false, "Wait for the install to finish.", 0};
        case PlayBlock::kFilesNotReady:
          return trg::PlayCheck{false, "The game files are not ready: see the Play page.", 0};
        case PlayBlock::kNoRuntime:
          return trg::PlayCheck{false, "The native game runtime is unavailable.", 0};
        case PlayBlock::kNone:
          break;
      }
      return trg::PlayCheck{};
    };
    return c;
  }

  void PagePlay(trg::Ui& ui) {
    const std::string dir = Utf8(paths_.game_dir);
    if (install_.running()) {
      ui.StatusCard(trg::Status::kBusy, "Installing game files", nullptr, std::max(0.0f, install_.fraction()));
    } else {
      switch (game_files_) {
        case GameFiles::kReady:
          ui.StatusCard(trg::Status::kReady, cb_.play ? "Ready to play" : "Game files verified", dir.c_str());
          break;
        case GameFiles::kUnsupported:
          ui.StatusCard(trg::Status::kAttention, "Different version of the game",
                        DescribeInstall(InstallStatus::kWrongVersion).text.c_str());
          break;
        case GameFiles::kIncomplete:
          ui.StatusCard(trg::Status::kAttention, "Game files missing",
                        DescribeInstall(InstallStatus::kIncomplete).text.c_str());
          break;
        case GameFiles::kMissing:
          ui.StatusCard(trg::Status::kAttention, "Game files needed",
                        "Install the game using your original Xbox 360 disc image or its extracted files.");
          break;
      }
    }
    if (!install_failure_.empty()) {
      DrawFailure(ui, install_failure_, install_failure_text_);
    }
    if (paths_.game_dir.empty()) {
      ui.Help("No game folder was given: start the game with --game_data_root.");
    } else {
      ui.Row("Game files",
             "No game files are included with this port: the installer copies them (about 6 GB) from your own "
             "Iron Man 2 disc image or from a folder with the disc's contents. You can also drop one on this window.");
      if (!ui.TaskProgress(install_)) {
        const bool installed = game_files_ == GameFiles::kReady;
        if (installed ? ImGui::Button(Tr("Reinstall from ISO..."), ImVec2(-FLT_MIN, 0))
                      : ui.AccentButton("Install from ISO...")) {
          BrowseAndInstall(false);
        }
        if (ImGui::Button(Tr("Use extracted folder..."), ImVec2(-FLT_MIN, 0))) {
          BrowseAndInstall(true);
        }
      }
    }
    ui.Info("Supported version", "Xbox 360 disc, Title ID 53450836, Media ID 2DF670B9, version 0.0.0.1");
    ui.LauncherVisibilityRow("iron_man_2_launcher");
    ui.EndRows();
  }

  static void DrawFailure(trg::Ui& ui, const std::string& title, const std::string& text) {
    ui.Spacer(4);
    ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().warn_dot);
    ImGui::TextUnformatted(Tr(title).c_str());
    ImGui::PopStyleColor();
    ui.Help(Tr(text).c_str());
    ui.Spacer(4);
  }

  void BrowseAndInstall(bool folder) {
    PollInstall();
    if (install_.running()) {
      return;
    }
    const std::string picked = folder
        ? trg::BrowseForFolder(Tr("Select the extracted Xbox 360 disc folder"))
        : trg::BrowseForFile(Tr("Select the Iron Man 2 disc image"), {{Tr("Xbox 360 disc image"), "*.iso"}});
    if (picked.empty()) {
      if (trg::FileDialogUnavailable()) {
        launcher_->SetStatus("Could not open the file picker. Install xdg-desktop-portal, zenity, or kdialog.", 8.0);
      }
      return;
    }
    StartInstall(PathFromUtf8(picked));
  }

  void StartInstall(const std::filesystem::path& source) {
    install_failure_.clear();
    install_failure_text_.clear();
    achievements_.reset();
    achievements_tried_ = false;
    outcome_ = std::make_shared<InstallOutcome>();
    const bool started = install_.Start(
        Tr("Reading game files..."),
        [outcome = outcome_, source, game_dir = paths_.game_dir](trg::Task& task) {
          InstallHooks hooks;
          hooks.progress = [&task](const InstallProgress& progress) {
            task.SetLabel(Tr(progress.phase));
            task.Progress(static_cast<long long>(progress.done_bytes),
                          static_cast<long long>(progress.total_bytes));
            return !task.cancelled();
          };
          outcome->result = InstallGame(source, game_dir, hooks);
          if (outcome->result.ok()) {
            outcome->files = CheckGameFiles(game_dir).state;
          }
          return outcome->result.ok() ? std::string() : std::string(DescribeInstall(outcome->result.status).title);
        });
    if (started) {
      REXLOG_INFO("Installing game files from {}", Utf8(source.filename()));
    } else {
      outcome_.reset();
    }
  }

  void PollUpdate() {
    if (updater_) {
      updater_->Poll();
    }
  }

  void HandleUpdateAction(trg::update::UpdateUiAction action) {
    switch (action) {
      case trg::update::UpdateUiAction::kDownload:
        updater_->StartDownload();
        break;
      case trg::update::UpdateUiAction::kRetry:
        if (updater_->RetryNeedsInstall()) {
          if (install_.running()) {
            launcher_->SetStatus("Wait for the current install to finish.", 5.0);
            break;
          }
          if (!launcher_->Save()) {
            break;
          }
          SavePlacement(placement_.Flush());
          if (RestartForUpdate([this] { return updater_->Retry(); })) {
            skip_finish_save_ = true;
            Finish(cb_.quit);
          }
        } else {
          updater_->Retry();
        }
        break;
      case trg::update::UpdateUiAction::kRestart:
        if (install_.running()) {
          launcher_->SetStatus("Wait for the current install to finish.", 5.0);
          break;
        }
        if (!launcher_->Save()) {
          break;
        }
        SavePlacement(placement_.Flush());
        if (RestartForUpdate([this] { return updater_->BeginInstall(); })) {
          skip_finish_save_ = true;
          Finish(cb_.quit);
        }
        break;
      case trg::update::UpdateUiAction::kNone:
        break;
    }
  }

  // Runs every frame so a finished install is picked up whichever page is open.
  void PollInstall() {
    std::string error;
    if (install_.Finish(&error) == trg::Task::State::kIdle) {
      return;
    }
    const std::shared_ptr<InstallOutcome> outcome = std::move(outcome_);
    if (!outcome) {
      return;
    }
    const InstallResult& result = outcome->result;
    const InstallMessage message = DescribeInstall(result.status);
    if (result.ok() || result.status == InstallStatus::kCancelled) {
      if (result.ok()) {
        game_files_ = outcome->files;
        REXLOG_INFO("Game files installed");
        if (!result.detail.empty()) {
          REXLOG_WARN("Game install: {}", result.detail);
        }
      } else {
        REXLOG_INFO("Game install cancelled");
      }
      launcher_->SetStatus(std::string(Tr(message.title)) + ". " + Tr(message.text), 6.0);
      return;
    }
    REXLOG_WARN("Game install failed: {} ({})", message.title, result.detail);
    install_failure_ = message.title;
    install_failure_text_ = message.text;
    launcher_->SetStatus(Tr("Install failed: ") + Tr(install_failure_), 8.0);
  }

  void PageDisplay(trg::Ui& ui) {
    ui.Toggle("Display mode",
              "How the game starts. Borderless Fullscreen fills the monitor. F11 switches while playing.", "fullscreen",
              false, "Windowed", "Borderless Fullscreen");
    ui.Row("Window size", "The game window's size in Windowed mode.");
    WindowSizeCombo();
    ui.Row("Monitor", "The display the game opens on.");
    MonitorCombo();
    if (const std::vector<trg::Option> aspect_ratios = AspectRatioOptions();
        aspect_ratios.size() > 1 && ui.Combo("Aspect Ratio",
                                             "Sets the game's target rendering format and the Window size choices.",
                                             "iron_man_2_aspect_ratio", "16:9", aspect_ratios)) {
      SelectWindowSizeForAspect();
    }
    ui.Row("VSync", "On prevents tearing. Off allows it, for the lowest latency and G-Sync/FreeSync.");
    {
      const bool tearing = settings_.GetBool(kTearingSetting, true);
      if (int i = ui.Segmented("vsync", {"Off", "On"}, tearing ? 0 : 1); i >= 0) {
        for (std::string_view key : kVsyncOffSettings) {
          settings_.SetBool(key, i == 0);
        }
      }
    }
    ui.Row("Presentation", "How the picture fits a window or display of another shape. Letterbox keeps the game's "
                           "proportions with bars; Stretch fills the screen.");
    {
      const bool letterbox = settings_.GetBool(kLetterboxSetting, true);
      if (int i = ui.Segmented("presentation", {"Letterbox", "Stretch"}, LetterboxSegment(letterbox)); i >= 0) {
        settings_.SetBool(kLetterboxSetting, LetterboxFromSegment(i));
      }
    }
    ui.Combo("Frame rate (experimental)",
             "30 is the game's own pacing. Higher targets are not yet validated in gameplay: the game scales its "
             "updates by the measured frame time, but some effects may still run faster or behave differently.",
             kFrameRateSetting.data(), std::to_string(kFrameRateOriginal).c_str(), FrameRateOptions());
  }

  const MonitorInfo* SelectedMonitor() const {
    const int index = settings_.GetInt("monitor", 0);
    if (index >= 1 && index <= int(monitors_.size())) {
      return &monitors_[size_t(index - 1)];
    }
    for (const MonitorInfo& m : monitors_) {
      if (m.primary) {
        return &m;
      }
    }
    return monitors_.empty() ? nullptr : &monitors_.front();
  }

  AspectRatio SelectedAspectRatio() const {
    return EffectiveAspectRatio(settings_.Get("iron_man_2_aspect_ratio", "16:9"));
  }

  static bool WindowSizeFits(int width, int height, const MonitorInfo* monitor) {
    return !monitor || (width * monitor->scale < monitor->width && height * monitor->scale < monitor->height);
  }

  // Moves Window size to the new aspect ratio's default, unless the current size already belongs to it.
  void SelectWindowSizeForAspect() {
    const AspectRatio aspect = SelectedAspectRatio();
    const int width = settings_.GetInt("window_width", 0);
    const int height = settings_.GetInt("window_height", 0);
    for (const WindowSize& size : kWindowSizes) {
      if (size.aspect == aspect && size.width == width && size.height == height) {
        return;
      }
    }
    const AspectRatioInfo& info = InfoFor(aspect);
    const MonitorInfo* monitor = SelectedMonitor();
    const WindowSize* chosen = nullptr;
    for (const WindowSize& size : kWindowSizes) {
      if (size.aspect != aspect || !WindowSizeFits(size.width, size.height, monitor)) {
        continue;
      }
      if (size.width == info.default_width && size.height == info.default_height) {
        chosen = &size;
        break;
      }
      if (!chosen || size.width > chosen->width) {
        chosen = &size;
      }
    }
    if (chosen) {
      settings_.SetInt("window_width", chosen->width);
      settings_.SetInt("window_height", chosen->height);
    }
  }

  // window_width/height are logical pixels; display scaling enlarges them.
  void WindowSizeCombo() {
    const int width = settings_.GetInt("window_width", 0);
    const int height = settings_.GetInt("window_height", 0);
    const AspectRatio aspect = SelectedAspectRatio();
    const MonitorInfo* monitor = SelectedMonitor();
    const float scale = monitor ? monitor->scale : 1.0f;
    auto label = [scale](int w, int h) {
      if (w <= 0 || h <= 0) {
        return std::string(Tr("Default"));
      }
      std::string text = Size(w, h);
      if (scale != 1.0f) {
        text += "   (" + Size(int(std::lround(w * scale)), int(std::lround(h * scale))) + Tr(" on screen)");
      }
      return text;
    };
    if (ImGui::BeginCombo("##window_size", label(width, height).c_str())) {
      for (const WindowSize& size : kWindowSizes) {
        if (size.aspect != aspect) {
          continue;
        }
        const bool current = size.width == width && size.height == height;
        if (!current && !WindowSizeFits(size.width, size.height, monitor)) {
          continue;
        }
        if (ImGui::Selectable(label(size.width, size.height).c_str(), current) && !current) {
          settings_.SetInt("window_width", size.width);
          settings_.SetInt("window_height", size.height);
        }
      }
      ImGui::EndCombo();
    }
  }

  void MonitorCombo() {
    const int current = settings_.GetInt("monitor", 0);
    auto label = [this](int index) {
      if (index <= 0) {
        return std::string(Tr("Default"));
      }
      if (index > int(monitors_.size())) {
        return Tr("Display ") + std::to_string(index) + Tr(" (not connected)");
      }
      const MonitorInfo& m = monitors_[size_t(index - 1)];
      return Tr("Display ") + std::to_string(index) + (m.primary ? Tr(" (primary)") : "") + "   " + Size(m.width, m.height);
    };
    if (ImGui::BeginCombo("##monitor", label(current).c_str())) {
      for (int i = 1; i <= int(monitors_.size()); ++i) {
        if (ImGui::Selectable(label(i).c_str(), i == current) && i != current) {
          settings_.SetInt("monitor", i);
        }
      }
      ImGui::EndCombo();
    }
  }

  void PageGraphics(trg::Ui& ui) {
    if (const std::optional<int> adapter =
            ResolveGraphicsAdapter(settings_.Get("iron_man_2_graphics_adapter"), graphics_adapters_)) {
      const std::string value = std::to_string(*adapter);
      std::vector<trg::Option> adapters;
      for (const auto& [option_value, label] : GraphicsAdapterOptions(graphics_adapters_)) {
        adapters.push_back({option_value, label});
      }
      ui.Combo("Graphics card", "Selects which GPU renders the game and restarts the game window.",
               "iron_man_2_graphics_adapter", value.c_str(), adapters);
    }
    ui.Combo("Render resolution",
             "Draws the game at a multiple of its own picture, then scales it to the window. Higher is sharper and "
             "costs more GPU time. Window size is separate.",
             "resolution_scale", "1", RenderResolutionOptions());
    ui.Combo("Internal render resolution",
             "Renders the game internally at a lower resolution, then scales it to the selected render resolution. "
             "Lower values improve GPU performance but reduce image sharpness.",
             kInternalRenderScaleSetting, "100",
             {{"100", "100% Native"}, {"75", "75% Performance"}, {"50", "50% Low-end"}});
    ui.Choice("Anti-aliasing", "Smooths jagged edges after the frame is drawn. Extreme is softer but cleaner.",
              "swap_post_effect", "none", {{"none", "Off"}, {"fxaa", "FXAA"}, {"fxaa_extreme", "FXAA Extreme"}});
    if (rex::cvar::GetFlagInfo("native_2x_msaa")) {
      ui.Toggle("Multisampling", "Lets the renderer use native 2x MSAA where supported.",
                "native_2x_msaa", true, "4x MSAA (Compatibility)", "2x MSAA");
    }
    ui.Choice("Texture filtering", "Anisotropic filtering keeps textures sharp at oblique angles. Game leaves it to the game.",
              "anisotropic_override", "-1",
              {{"-1", "Game"},
               {"0", "Off"},
               {"2", "2\xC3\x97"},
               {"3", "4\xC3\x97"},
               {"4", "8\xC3\x97"},
               {"5", "16\xC3\x97"}},
              6);
  }

  void PageGameplay(trg::Ui& ui) {
    ui.Combo("Launcher language", nullptr, kUiLanguageSetting, kLanguageDefault,
             {{"en", "English"}, {kPortugueseBrazilKey, "Portugu\xC3\xAAs Brasil"}});
    ui.Combo("Language", kLanguageHelp, kLanguageSetting, kLanguageDefault, LanguageOptions());
    ui.Toggle("Frame rate in title",
              "Shows the game's frame rate in the window title.",
              "iron_man_2_show_fps", true, "Off", "On");
    ui.Toggle("Render resolution in title", "Shows the game's render resolution in the window title.",
              "iron_man_2_show_render_resolution", false, "Off", "On");
    ui.Toggle("Frame counter", "Shows the game's frame rate in the corner. F2 toggles it while playing.",
              "iron_man_2_show_frame_counter", false, "Hidden", "Shown");
  }

  void PageAchievements(trg::Ui& ui) {
    if (game_files_ != GameFiles::kReady) {
      ui.Paragraph("Install the game to see its achievements.");
      return;
    }
    // Read again in the chosen language when it changes; otherwise once, even when reading failed.
    const uint32_t language = LanguageFor(settings_.Get(kLanguageSetting, kLanguageDefault)).xbox_language;
    if (achievements_ && achievements_->language() != language) {
      achievements_.reset();
      achievements_tried_ = false;
    }
    if (!achievements_ && !achievements_tried_) {
      achievements_tried_ = true;
      achievements_ = std::make_unique<LauncherAchievements>(paths_.game_dir, paths_.user_dir, language,
                                                             paths_.immediate_drawer);
    }
    if (!achievements_ || !achievements_->ok()) {
      ui.Paragraph("The achievements could not be read from the game files.");
      return;
    }
    DrawAchievementSummary(ui, Summarize(achievements_->entries()));
    std::vector<trg::AchievementCard> cards;
    for (const AchievementEntry& entry : achievements_->entries()) {
      trg::AchievementCard card;
      card.icon = achievements_->Icon(entry.info);
      card.title = entry.info.label;
      card.description = EntryDescription(entry);
      card.points = static_cast<int>(entry.info.gamerscore);
      card.unlocked = entry.unlocked;
      cards.push_back(std::move(card));
    }
    ui.AchievementGrid(cards, 1);
  }

  static void DrawAchievementSummary(trg::Ui& ui, const AchievementSummary& summary) {
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::Text(Tr("%d / %d unlocked"), summary.unlocked, summary.total);
    ImGui::SameLine();
    ImGui::TextColored(kAccent, "%dG / %dG", summary.earned_gamerscore, summary.total_gamerscore);
    ImGui::PopFont();
    const float fraction = summary.total > 0 ? float(summary.unlocked) / float(summary.total) : 0.0f;
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, kAccent);
    ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 6.0f * ui.scale()), "");
    ImGui::PopStyleColor();
    ui.Spacer(8);
  }

  static void PageControls(trg::Ui& ui) {
    ui.Info("Controller",
            "Automatic: Xbox controllers work without setup. In game, PlayStation and other SDL controllers work too.");
    if (ui.Choice("Button prompts", "Button names shown on these pages. Auto follows the controller in use.",
                  kButtonPromptsSetting.data(), "auto",
                  {{"auto", "Auto"}, {"xbox", "Xbox"}, {"playstation", "PlayStation"}})) {
      SetButtonPromptPreference(ParseButtonPromptPreference(ui.settings().Get(kButtonPromptsSetting.data())));
    }
    ui.Toggle("Keyboard", "Use the keyboard for gameplay controls together with the controller.", "mnk_mode", true,
              "Off", "On");
    if (ui.ConfirmRow("Keyboard defaults", "Puts the keyboard controls back to their standard layout.",
                      "Reset to defaults", "Put every key back to its default?", "Reset")) {
      ResetKeyboardDefaults(ui.settings());
      ui.SetStatus("Keyboard controls reset to defaults.");
    }
    if (ui.Section(Tr("Keyboard controls"), true)) {
      ui.Help("Click a key, then press the new one. Esc cancels.");
      const bool enabled = ui.settings().GetBool("mnk_mode", true);
      if (!enabled) {
        ImGui::BeginDisabled();
      }
      for (const KeyboardAction& action : kKeyboardActions) {
        KeyboardRow(ui, action);
      }
      if (!enabled) {
        ImGui::EndDisabled();
      }
    }
  }

  static void KeyboardRow(trg::Ui& ui, const KeyboardAction& action) {
    const std::string shown = TrMessage(KeyboardBindingLabel(SavedKeyboardBinding(ui.settings(), action)));
    const char* label = KeyboardActionLabel(action, CurrentButtonPromptStyle());
    const std::optional<ImGuiKey> key = ui.KeyBindRow(label, nullptr, shown);
    if (!key) {
      return;
    }
    if (*key == ImGuiKey_Enter || *key == ImGuiKey_KeypadEnter) {
      // The launcher's Play hotkey reads Enter later in this frame.
      ImGui::SetKeyOwner(*key, ImGuiKeyOwner_Any, ImGuiInputFlags_LockThisFrame);
    }
    const ImGuiIO& io = ImGui::GetIO();
    const std::string binding = KeyboardBindingFor(*key, io.KeyShift, io.KeyCtrl, io.KeyAlt);
    if (binding.empty()) {
      ui.SetStatus("That key cannot be used.");
      return;
    }
    const KeyboardAction* conflict = FindConflictingKeyboardAction(ui.settings(), action.key, binding);
    ui.settings().Set(action.key, binding);
    if (conflict) {
      ui.SetStatus(std::string(Tr(label)) + ": " + TrMessage(KeyboardBindingLabel(binding)) + ". " +
                       Tr("That key is also used by") + " " +
                       Tr(KeyboardActionLabel(*conflict, CurrentButtonPromptStyle())) + ".",
                   6.0);
    }
  }

  IncidentPage::Places IncidentPlaces() const {
    const std::filesystem::path running = ActiveLogFile();
    return {paths_.logs_dir, running, paths_.user_dir,
            {PortFolder(), paths_.user_dir.parent_path(), paths_.logs_dir.parent_path()}};
  }

  ReportFacts CurrentReportFacts() const {
    static const std::string operating_system = OperatingSystemText();
    const bool ready = game_files_ == GameFiles::kReady;
    return {PortVersion(),
            ready ? "Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)" : "Not installed",
#if defined(_WIN32)
            "Windows",
#else
            "Linux",
#endif
            operating_system, "ReXGlue SDK " REXGLUE_VERSION_STRING};
  }

  void PageAbout(trg::Ui& ui) {
    ui.SponsorCard(
        "This open source PC port is maintained and developed in my free time. If you enjoy the project and would "
        "like to support its continued development, you can sponsor my work on GitHub.",
        "Support is completely optional and helps support ongoing improvements and future projects.");
    ui.Paragraph("Iron Man 2 for Xbox 360. The launcher uses the game files from your original disc.");
    ui.Spacer(4);
    if (!paths_.game_dir.empty()) {
      ui.FolderRow("Game files", "Where the game data is read from.", "Open game folder", Utf8(paths_.game_dir));
    }
    ui.FolderRow("Saves and settings", UserDataFolderHelp(paths_.user_data_outcome), "Open data folder",
                 Utf8(paths_.user_dir));
    if (ui.ButtonRow("Settings file", "Your launcher choices, as plain text. Loaded after iron_man_2.toml.",
                     "Show settings file") &&
        launcher_->Save()) {
      std::error_code ec;
      const bool exists = std::filesystem::exists(paths_.settings_file, ec);
      trg::OpenInFileManager(Utf8(exists ? paths_.settings_file : paths_.user_dir));
    }
    ui.ResetAllRow();
    ui.Heading("Diagnostics");
    if (ui.Toggle("Detailed logging",
                  "On keeps the full log. Off keeps startup, warnings and errors. Crash reports are always kept.",
                  "detailed_logging", true)) {
      rex::cvar::SetFlagByName("detailed_logging", settings_.Get("detailed_logging", "true"));
      iron_man_2::ApplyDetailedLogging();
    }
    if (ui.ButtonRow("Logs folder", "Open the folder containing session and crash logs", "Open logs folder")) {
      OpenLogsFolder();
    }
    ui.Info("Port version", PortVersion().c_str());
    ui.Info("Libraries", "ReXGlue SDK " REXGLUE_VERSION_STRING "   \xC2\xB7   TRG Launcher " IM2_TRG_VERSION);
    ui.Info("Game", "Xbox 360, title 53450836, media 2DF670B9, version 0.0.0.1");
    ui.Info("License", "GNU GPL version 2");
    ui.Link(DisplayUrl(kRepositoryUrl).c_str(), kRepositoryUrl);
  }

  void OpenLogsFolder() {
    std::error_code ec;
    std::filesystem::path folder = paths_.logs_dir;
    std::filesystem::create_directories(folder, ec);
    if (!std::filesystem::is_directory(folder, ec)) {
      REXLOG_WARN("Could not create the logs folder: {}", ec.message());
      folder = folder.parent_path();
    }
    trg::OpenInFileManager(Utf8(folder));
  }

  LauncherPaths paths_;
  LauncherCallbacks cb_;
  GameSettings& settings_;
  GameFiles::State game_files_ = GameFiles::kMissing;
  std::vector<MonitorInfo> monitors_;
  std::vector<GraphicsAdapter> graphics_adapters_;
  std::unique_ptr<rex::ui::ImmediateTexture> header_art_;
  std::unique_ptr<rex::ui::ImmediateTexture> sponsor_icon_;
  std::unique_ptr<trg::Launcher> launcher_;
  ImGuiGamepad gamepad_;
  bool nav_taken_ = false;
  bool starting_ = false;
  double play_started_ = 0.0;
  ImGuiConfigFlags saved_nav_flags_ = 0;
  ImGuiBackendFlags saved_has_gamepad_ = 0;
  bool done_ = false;
  std::optional<WindowPlacement> startup_;
  PlacementTracker placement_;
  FullscreenGate fullscreen_gate_;
  LauncherFullscreenPreference fullscreen_pref_{SavedLauncherFullscreen()};
  bool restore_when_windowed_ = false;
  bool leave_requested_ = false;
  bool leave_gave_up_ = false;
  double leave_started_ = 0.0;
  std::string install_failure_;
  std::string install_failure_text_;
  std::shared_ptr<InstallOutcome> outcome_;
  trg::Task install_;
  std::unique_ptr<LauncherAchievements> achievements_;
  bool achievements_tried_ = false;
  std::unique_ptr<trg::update::UpdateController> updater_;
  std::unique_ptr<IncidentPage> incident_page_;
  std::map<std::pair<LauncherPage, int>, PageIconSlot> page_icons_;
  bool skip_finish_save_ = false;
};

}  // namespace

void LoadLauncherFonts(ImFontAtlas* atlas, float density) {
  // Latin-1 plus General Punctuation.
  static const ImWchar kRanges[] = {0x0020, 0x00FF, 0x2010, 0x205E, 0};
  g_fonts.size = trg::layout::kTextBody;
  density = ValidDpiScale(density);
  g_font_density = density;
  ImFontConfig config;
  config.RasterizerDensity = density;
  auto load = [&](const std::filesystem::path& path) -> ImFont* {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
      return nullptr;
    }
    return atlas->AddFontFromFileTTF(Utf8(path).c_str(), g_fonts.size, &config, kRanges);
  };
  const UiFontFiles fonts = FindUiFonts();
  g_fonts.regular = load(fonts.regular);
  g_fonts.semibold = load(fonts.semibold);
  g_fonts.bold = load(fonts.bold);
}

void UpdateLauncherFonts(rex::ui::ImGuiDrawer* drawer, rex::ui::ImmediateDrawer* immediate_drawer, float density) {
  if (!drawer || !immediate_drawer || !g_fonts.regular) {
    return;
  }
  density = ValidDpiScale(density);
  if (std::abs(density - g_font_density) < 0.001f) {
    return;
  }

  ImGuiIO& io = drawer->GetIO();
  for (ImFont* font : {g_fonts.regular, g_fonts.semibold, g_fonts.bold}) {
    if (!font) {
      continue;
    }
    const ImWchar fallback = font->FallbackChar;
    const ImWchar ellipsis = font->EllipsisChar;
    font->ClearOutputData();
    font->FallbackChar = fallback;
    font->EllipsisChar = ellipsis;
    font->CurrentRasterizerDensity = density;
    for (ImFontConfig* source : font->Sources) {
      source->RasterizerDensity = density;
    }
  }
  io.Fonts->TexIsBuilt = false;
  // The drawer holds the uploaded atlas until the immediate drawer is replaced.
  drawer->SetImmediateDrawer(nullptr);
  drawer->SetImmediateDrawer(immediate_drawer);
  g_font_density = density;
}

ImFont* LauncherRegularFont() {
  return g_fonts.regular;
}

ImFont* LauncherSemiboldFont() {
  return g_fonts.semibold;
}

namespace {
bool g_skipped_once = false;
}  // namespace

bool ShouldShowLauncher(const std::filesystem::path& game_dir) {
  RecoverInterruptedInstall(game_dir);
  g_skipped_once = REXCVAR_GET(iron_man_2_skip_launcher);
  rex::cvar::ResetToDefault("iron_man_2_skip_launcher");
  return LauncherWanted(CheckAndLogGameFiles(game_dir) == GameFiles::kReady, g_skipped_once, ShiftHeld(),
                        REXCVAR_GET(iron_man_2_launcher));
}

bool ShiftHeldAfterWindowOpened() {
#if defined(_WIN32)
  return false;
#else
  return !g_skipped_once && ShiftHeld();
#endif
}

namespace {

std::pair<int, int> LauncherWindowSize() {
  const MonitorInfo primary = MonitorForSetting(1);
  if (primary.width == 0) {
    return kLauncherWindowSize;
  }
  const DpiWindowSize size =
      FitWindowToWorkArea(kLauncherWindowSize.first, kLauncherWindowSize.second, primary.work_width,
                          primary.work_height, primary.scale, kLauncherMaxShare);
  return {size.width, size.height};
}

}  // namespace

void PrepareLauncherWindow() {
  const auto [width, height] = LauncherWindowSize();
  rex::cvar::SetFlagByName("fullscreen", "false");
  rex::cvar::SetFlagByName("window_width", std::to_string(width));
  rex::cvar::SetFlagByName("window_height", std::to_string(height));
  // Monitor 0 lets SDL centre the window on the primary display, whatever the display order.
  rex::cvar::SetFlagByName("monitor", "0");
  const WindowPlacement saved = SavedLauncherPlacement();
  InstallPreShowPlacement(PlanPreShow(saved, WorkAreas()), saved);
}

void ShowLauncher(rex::ui::ImGuiDrawer* drawer, LauncherPaths paths, GameSettings& settings,
                  LauncherCallbacks callbacks) {
  new LauncherDialog(drawer, std::move(paths), settings, std::move(callbacks));
}

void LauncherFileDropped(const std::filesystem::path& path) {
  if (g_dialog) {
    g_dialog->FileDropped(path);
  }
}

}  // namespace iron_man_2
