#include "launcher.h"
#include "lzx_decoder.h"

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

#include <rex/gpu/overlay_pacing.h>
#include <rex/logging/log_category.h>
#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>
#include <rex/version.h>

#include "trg/headers.h"
#include "trg/launcher.h"
#include "trg/platform.h"

#include "app_settings.h"
#include "display_changes.h"
#include "display_configuration.h"
#include "dpi.h"
#include "build_diagnostics.h"
#include "game_files.h"
#include "game_manifest.h"
#include "graphics_adapters.h"
#include "graphics_detection.h"
#include "imgui_gamepad.h"
#include "incident_page.h"
#include "language.h"
#include "launcher_achievements.h"
#include "launcher_assets.h"
#include "launcher_frame_rate.h"
#include "launcher_pacing.h"
#include "launcher_startup.h"
#include "launcher_pages.h"
#include "launcher_quit.h"
#include "localization/active_language.h"
#include "localization/ui_text.h"
#include "log_filter.h"
#include "active_log.h"
#include "page_icons.h"
#include "platform.h"
#include "play_gate.h"
#include "retained_resources.h"
#include "port_version.h"
#include "session_lifecycle.h"
#include "setting_access.h"
#include "settings.h"
#include "ui_texture.h"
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
// The sidebar may ask for a few sizes at once (collapsed, expanded) besides a display scale change.
constexpr size_t kPageIconSizesKept = 4;
constexpr ImGuiConfigFlags kNavFlags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;

const ImVec4 kAccent = ImVec4(0.98f, 0.72f, 0.33f, 1.0f);
const ImVec4 kGood = ImVec4(0.23f, 0.14f, 0.07f, 1.0f);
const ImVec4 kAction = ImVec4(0.65f, 0.18f, 0.20f, 1.0f);
const ImVec4 kActionLink = ImVec4(1.0f, 0.74f, 0.39f, 1.0f);

trg::Theme LauncherTheme() {
  trg::Theme theme = trg::Theme::Midnight().WithAccent(kAccent).WithAction(kAction, kAccent, kActionLink);
  theme.good = kGood;
  theme.good_dot = kAccent;
  return theme;
}

trg::HeaderPainter LauncherHeader(std::function<ImTextureID()> art_id, float aspect) {
  return [art_id, aspect](const trg::HeaderContext& c) {
    const ImTextureID art = art_id();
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

DecodedImage LoadLauncherImage(const char* file, bool whiten_transparent = false) {
  const std::filesystem::path path = LauncherImagePath(rex::platform::GetExecutableFolder(), file);
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    REXLOG_WARN("Launcher image not found: {}", file);
    return {};
  }
  const std::vector<uint8_t> encoded((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  DecodedImage image = DecodePng(encoded.data(), encoded.size());
  if (!image.ok()) {
    REXLOG_WARN("Launcher image could not be decoded: {}", file);
    return {};
  }
  if (whiten_transparent) {
    // Transparent texels are white too, so linear filtering does not darken the icon edge.
    for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
      if (image.rgba[i + 3] == 0) image.rgba[i] = image.rgba[i + 1] = image.rgba[i + 2] = 255;
    }
  }
  return image;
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

class LauncherDialog;
LauncherDialog* g_dialog = nullptr;

class LauncherDialog final : public rex::ui::DialogBase {
 public:
  LauncherDialog(rex::ui::IUISystem& ui, LauncherPaths paths, GameSettings& settings, LauncherCallbacks callbacks)
      : ui_(ui),
        paths_(std::move(paths)),
        cb_(std::move(callbacks)),
        settings_(settings),
        monitors_(ListMonitors()),
        graphics_(GraphicsAdapters().Poll()) {
    g_dialog = this;
    reveal_.Begin(NowMonotonicNs());
    rex::gpu::ResetOverlayFrameTiming();
    ApplyOverlayRate(kLauncherFrameRate);
    rex::gpu::WakeOverlayPresent();
    RecoverInterruptedInstall(paths_.game_dir);
    game_files_ = CheckAndLogGameFiles(paths_.game_dir);
    header_image_ = LoadLauncherImage("header-art.png");
    sponsor_image_ = LoadLauncherImage("sponsor-heart.png", true);
    trg::SetTranslator(&TranslateLauncherText);
    localization::SetActiveLanguage(settings_.Get(kUiLanguageSetting, kLanguageDefault));
    incident_page_ = std::make_unique<IncidentPage>(IncidentPlaces());
    incident_page_->CheckReports(ConfiguredIncidentService());
    launcher_ = std::make_unique<trg::Launcher>(MakeConfig());
    updater_ = std::make_unique<trg::update::UpdateController>(MakeUpdateConfig(PortFolder()));
    updater_->StartCheck();
    SetLauncherHandlesF11(true);
    SetGameInputGate(true);
    PushCursorOverlay();
    // The first frame is drawn at the size the window is shown at, so showing it does not resize the swap chain.
    if (void* window = WindowHandle(); window && !WindowVisible(window)) {
      PlaceHiddenWindow(window, PlanPreShow(SavedLauncherPlacement(), WorkAreas()));
    }
    PlaceOnceShown();
  }

  ~LauncherDialog() override {
    if (g_dialog == this) {
      g_dialog = nullptr;
    }
    rex::gpu::SetOverlayFrameRateLimit(0.0);
    SetLauncherHandlesF11(false);
    SetGameInputGate(false);
    PopCursorOverlay();
  }

  void NotifyMinimized(bool minimized) {
    minimized_ = minimized;
    if (minimized) {
      ApplyOverlayRate(kLauncherMinimizedFrameRate);
    } else {
      pacer_.WakeUp();
      loop_monitor_.Reset();
      ApplyOverlayRate(kLauncherFrameRate);
      rex::gpu::WakeOverlayPresent();
    }
  }

  void NotifyResized() {
    last_resize_ns_ = NowMonotonicNs();
    pacer_.WakeUp();
    rex::gpu::WakeOverlayPresent();
  }

  void NotifyInputActivity() {
    if (done_ || minimized_) {
      return;
    }
    input_wake_pending_ = true;
    if (applied_overlay_hz_ != kLauncherFrameRate) {
      ApplyOverlayRate(kLauncherFrameRate);
    } else {
      rex::gpu::WakeOverlayPresent();
    }
  }

  // The window is closing from its title bar or Alt+F4, before the last move or resize has settled.
  void FlushPlacementOnClose() {
    if (done_ || skip_finish_save_ || !startup_) {
      return;
    }
    if (!WindowFullscreen() && !fullscreen_gate_.Pending()) {
      if (const auto state = QueryWindowState(WindowHandle())) {
        placement_.Observe(*state, false, ImGui::GetTime());
      }
    }
    SavePlacement(placement_.Flush());
  }

  bool NeedsContinuousPaint() const override { return !minimized_ && !frame_rate_.idle(); }

  bool WantsExclusiveInput() const override { return true; }

  void FileDropped(const std::filesystem::path& path) {
    if (done_ || starting_ || install_.running()) {
      return;
    }
    if (const int play = launcher_->FindPage("Play"); play >= 0) {
      launcher_->GoToPage(play);
    }
    StartInstall(path);
  }

 public:
  // Returns false once the launcher is finished: the UI system then destroys it. The play and quit callbacks run
  // inside the last frame that returns true and only record the choice.
  bool Draw(ImGuiIO& io) override {
    if (done_) {
      if (!closed_) {
        closed_ = true;
        CloseLauncher(io);
      }
      return false;
    }
    graveyard_.clear();
    GateUnfocusedMouse(io);
    EnsureTextures();
    DrawLauncherFrame(io);
    return true;
  }

 private:
  void DrawLauncherFrame(ImGuiIO& io) {
    const int64_t frame_start_ns = NowMonotonicNs();
    const int64_t present_gap_ns =
        last_frame_end_ns_ > 0 && frame_start_ns >= last_frame_end_ns_ ? frame_start_ns - last_frame_end_ns_ : 0;
    if (!reveal_.revealed()) {
      if (submitted_frames_ >= 1 && reveal_.OnFramePresented()) {
        SetWindowStartupCloak(WindowHandle(), false);
        REXLOG_INFO("Launcher startup: window revealed after the first presented frame");
      } else if (reveal_.CheckTimeout(frame_start_ns)) {
        SetWindowStartupCloak(WindowHandle(), false);
        REXLOG_WARN("Launcher startup: window revealed by the safety timeout");
      }
    }
    localization::SetActiveLanguage(settings_.Get(kUiLanguageSetting, kLanguageDefault));
    UpdateFrameRate(io);
    PollInstall();
    PollUpdate();
    PollGraphics();
    WatchDisplays();
    TrackPlacement();
    if (!nav_taken_) {
      saved_nav_flags_ = io.ConfigFlags & kNavFlags;
      saved_has_gamepad_ = io.BackendFlags & ImGuiBackendFlags_HasGamepad;
      io.ConfigFlags |= kNavFlags;
      nav_taken_ = true;
    }
    gamepad_.Update(io, LocalInputAccepted());
    ForwardShiftModifier(io);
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
          Finish(cb_.quit, FinishReason::kQuit);
        }
        break;
      case trg::Result::kNone:
        break;
    }
    const int64_t frame_end_ns = NowMonotonicNs();
    last_frame_end_ns_ = frame_end_ns;
    ++submitted_frames_;
    reveal_.OnFrameSubmitted();
    if (!minimized_) {
      int64_t measured_present_ns = present_gap_ns;
      const rex::gpu::OverlayFrameTiming timing = rex::gpu::GetLastOverlayFrameTiming();
      if (timing.sequence != 0 && timing.sequence != last_timing_seq_) {
        last_timing_seq_ = timing.sequence;
        measured_present_ns = timing.present_ns;
        loop_monitor_.RecordWait(timing.wait_ns);
      }
      const LauncherFrameTimes times{frame_end_ns - frame_start_ns, 0, measured_present_ns};
      const bool resize_active = last_resize_ns_ > 0 && frame_end_ns >= last_resize_ns_ &&
                                 frame_end_ns - last_resize_ns_ < 500 * kLauncherNsPerMs;
      const PresentStallReport stall = stall_tracker_.Observe(
          frame_end_ns, {reveal_.revealed() ? "launcher_interactive" : "first_frame", "launcher",
                         GraphicsBackendName(), WindowFullscreen() ? "fullscreen" : "windowed", measured_present_ns,
                         resize_active, false});
      if (stall.should_log) {
        REXLOG_WARN("{}", stall.line);
      }
      if (const auto sample = loop_monitor_.RecordFrame(frame_end_ns, times, QueryCurrentThreadCpuTimeNs())) {
        if (DetailedLoggingEnabled() || sample->first || sample->excessive_rate || sample->present_stall) {
          REXLOG_INFO("{}", FormatLauncherLoopSample(GraphicsBackendName(), *sample));
        }
      }
    }
  }

  // Textures need the ImGui context, so they are created in Draw rather than the constructor.
  void EnsureTextures() {
    if (!header_tex_ && header_image_.ok()) {
      header_tex_ = UiTexture::Create(header_image_);
    }
    if (!sponsor_tex_ && sponsor_image_.ok()) {
      sponsor_tex_ = UiTexture::Create(sponsor_image_);
    }
    if (launcher_) {
      launcher_->config().sponsor.icon = sponsor_tex_ ? sponsor_tex_->Id() : ImTextureID{};
    }
  }

  // Runs inside the last frame, with the ImGui context current.
  void CloseLauncher(ImGuiIO& io) {
    pacer_.RequestShutdown();
    rex::gpu::SetOverlayFrameRateLimit(0.0);
    reveal_.OnCancel();
    SetWindowStartupCloak(WindowHandle(), false);
    if (updater_) {
      updater_->Cancel();
      if (updater_->Busy()) {
        updater_.release();
      }
    }
    gamepad_.Release(io);
    io.ConfigFlags = (io.ConfigFlags & ~kNavFlags) | saved_nav_flags_;
    io.BackendFlags = (io.BackendFlags & ~ImGuiBackendFlags_HasGamepad) | saved_has_gamepad_;
    header_tex_.reset();
    sponsor_tex_.reset();
    page_icons_.clear();
    graveyard_.clear();
    achievements_.reset();
  }

  // Every PLAY (mouse, Enter, Xbox Start) ends here. The one save happens here; StartGame never saves.
  void RequestPlay() {
    if (starting_ || CurrentPlayBlock() != PlayBlock::kNone) {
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

  enum class FinishReason { kQuit, kRelaunch, kStartTitle };

  void StartGame() {
    // The game builds its own runtime next; the one that read the achievements must be gone.
    achievements_.reset();
    achievements_tried_ = false;
    if (cb_.window_changed && cb_.window_changed()) {
      if (cb_.restart && cb_.restart()) {
        Finish(nullptr, FinishReason::kRelaunch);
        return;
      }
      starting_ = false;
      launcher_->SetStatus(Tr("Could not start the game in a new window. Press Play to try again."), 8);
      return;
    }
    RestoreStartupWindow();
    Finish(cb_.play, FinishReason::kStartTitle);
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

  void Finish(std::function<void()> action, FinishReason reason = FinishReason::kQuit) {
    done_ = true;
    SetLauncherHandlesF11(false);
    rex::gpu::SetOverlayFrameRateLimit(0.0);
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
    switch (reason) {
      case FinishReason::kStartTitle:
        REXLOG_INFO("Launcher closed, starting the game");
        break;
      case FinishReason::kRelaunch:
        REXLOG_INFO("Launcher closed, handing off to relaunched process");
        break;
      case FinishReason::kQuit:
        REXLOG_INFO("Launcher closed");
        break;
    }
    if (action) {
      action();
    }
  }

  void* WindowHandle() const { return cb_.window_handle ? cb_.window_handle() : nullptr; }

  bool WindowFullscreen() const { return cb_.window_fullscreen && cb_.window_fullscreen(); }

  void ApplyOverlayRate(int hz) {
    if (hz == applied_overlay_hz_) {
      return;
    }
    applied_overlay_hz_ = hz;
    rex::gpu::SetOverlayFrameRateLimit(double(hz));
  }

  void UpdateFrameRate(const ImGuiIO& io) {
    bool input = std::exchange(input_wake_pending_, false) || io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f ||
                 io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f || io.InputQueueCharacters.Size > 0 ||
                 ImGui::IsAnyMouseDown();
    for (int key = ImGuiKey_NamedKey_BEGIN; !input && key < ImGuiKey_NamedKey_END; ++key) {
      input = ImGui::IsKeyDown(ImGuiKey(key));
    }
    frame_rate_.Update(ImGui::GetTime(), input, starting_ || install_.running());
    ApplyOverlayRate(minimized_ ? kLauncherMinimizedFrameRate : frame_rate_.rate());
  }

  // A window kept hidden until its first frame is placed once it is shown, when the pre-show placement has run.
  void PlaceOnceShown() {
    void* window = WindowHandle();
    if (window && !WindowVisible(window)) {
      waiting_for_show_ = true;
      return;
    }
    waiting_for_show_ = false;
    if (WindowFullscreen()) {
      restore_when_windowed_ = true;
      RequestFullscreen(false);
    } else {
      StartInSavedState();
    }
  }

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
    if (waiting_for_show_) {
      PlaceOnceShown();
      if (waiting_for_show_) {
        return;
      }
    }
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

  // The sidebar icon is rendered at the exact pixel size asked for and cached for the life of the launcher.
  trg::Page MakePage(const LauncherPageSpec& spec) {
    trg::Page result;
    result.name = spec.name;
    result.blurb = spec.blurb;
    result.icon = [this, page = spec.page](int pixels) { return PageIconTexture(page, pixels); };
    switch (spec.page) {
      case LauncherPage::kPlay:
        result.draw = [this](trg::Ui& ui) { PagePlay(ui); };
        result.needs_attention = [this] { return game_files_ != GameFiles::kReady; };
        result.backdrop = [this](ImDrawList* draw, ImVec2 min, ImVec2 max, float) { DrawPlayBackdrop(draw, min, max); };
        break;
      case LauncherPage::kDisplay:
        result.draw = [this](trg::Ui& ui) { DrawDisplayPage(ui, monitors_); };
        break;
      case LauncherPage::kGraphics:
        result.draw = [this](trg::Ui& ui) { DrawGraphicsPage(ui, graphics_.adapters, graphics_.detecting()); };
        break;
      case LauncherPage::kGameplay:
        result.draw = DrawGameplayPage;
        break;
      case LauncherPage::kControls:
        result.draw = DrawControlsPage;
        break;
      case LauncherPage::kAchievements:
        result.draw = [this](trg::Ui& ui) { PageAchievements(ui); };
        break;
      case LauncherPage::kBugReport:
        result.draw = [this](trg::Ui& ui) { incident_page_->Draw(ui, CurrentReportFacts()); };
        result.needs_attention = [this] { return incident_page_->HasReportUpdates(); };
        break;
      case LauncherPage::kAbout:
        result.draw = [this](trg::Ui& ui) {
          DrawAboutPage(ui, {paths_.game_dir, paths_.user_dir, paths_.settings_file, paths_.logs_dir,
                             UserDataFolderHelp(paths_.user_data_outcome), paths_.runtime_fingerprint});
        };
        break;
    }
    return result;
  }

  void DrawPlayBackdrop(ImDrawList* draw, ImVec2 min, ImVec2 max) const {
    if (!header_tex_) {
      return;
    }
    const float width = std::floor((max.x - min.x) * 0.55f);
    const float height = std::floor(width * float(header_tex_->height()) / float(header_tex_->width()));
    draw->AddImageRounded(header_tex_->Ref(),
                          ImVec2(max.x - width, max.y - height), max, ImVec2(0, 0), ImVec2(1, 1),
                          IM_COL32(255, 255, 255, 22), ImGui::GetStyle().ChildRounding, ImDrawFlags_RoundCornersBottomRight);
  }

  struct PageIconSlot {
    bool tried = false;
    std::unique_ptr<UiTexture> texture;
  };

  ImTextureID PageIconTexture(LauncherPage page, int physical_pixels) {
    if (physical_pixels <= 0) {
      return ImTextureID{};
    }
    if (const auto dropped = page_icon_sizes_.Use(physical_pixels)) {
      for (auto it = page_icons_.begin(); it != page_icons_.end();) {
        if (it->first.second == *dropped) {
          // Possibly already in this frame's draw lists; released with the next frame.
          graveyard_.push_back(std::move(it->second.texture));
          it = page_icons_.erase(it);
        } else {
          ++it;
        }
      }
    }
    PageIconSlot& slot = page_icons_[std::make_pair(page, physical_pixels)];
    if (!slot.tried) {
      slot.tried = true;
      const std::vector<uint8_t> rgba = RenderPageIcon(page, physical_pixels);
      if (!rgba.empty()) {
        DecodedImage image;
        image.rgba = rgba;
        image.width = physical_pixels;
        image.height = physical_pixels;
        slot.texture = UiTexture::Create(image);
      }
      if (!slot.texture) {
        REXLOG_WARN("Launcher sidebar icon unavailable: page {} at {} px", static_cast<int>(page), physical_pixels);
      }
    }
    return slot.texture ? slot.texture->Id() : ImTextureID{};
  }

  trg::LauncherConfig MakeConfig() {
    trg::LauncherConfig c;
    c.settings = &settings_;
    c.theme = LauncherTheme();
    ConfigureLauncherFooter(c);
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
    c.branding.background = LauncherHeader(
        [this] { return header_tex_ ? header_tex_->Id() : ImTextureID{}; },
        header_image_.ok() ? float(header_image_.width) / float(header_image_.height) : 3.0f);
    c.sponsor = {"Sponsor on GitHub", kSponsorUrl, ImTextureID{}};
    for (const LauncherPageSpec& spec : kLauncherPages) {
      c.pages.push_back(MakePage(spec));
    }
    c.can_play = [this] { return PlayCheckFor(CurrentPlayBlock()); };
    return c;
  }

  void PagePlay(trg::Ui& ui) {
    const PlayPageInfo info{game_files_, bool(cb_.play), paths_.game_dir, install_failure_, install_failure_text_,
                            install_failure_identity_};
    switch (DrawPlayPage(ui, info, install_)) {
      case PlayPageAction::kInstallImage:
        BrowseAndInstall(false);
        break;
      case PlayPageAction::kUseFolder:
        BrowseAndInstall(true);
        break;
      case PlayPageAction::kNone:
        break;
    }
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
    install_failure_identity_.clear();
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
          DiagnosticsContext context;
          context.port_version = PortVersion();
          context.lzx = &SdkLzxDecompress;
          outcome->result = ImportGame(source, game_dir, hooks, context);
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

  // Play waits for a card list that matches the hardware; a list found before a change is not trusted.
  PlayBlock CurrentPlayBlock() const {
    return EvaluatePlayGate(install_.running(), game_files_, bool(cb_.play), graphics_.detecting() || graphics_.stale);
  }

  void PollGraphics() {
    if (!graphics_probe_started_ && GraphicsProbeDue(++frames_shown_, double(NowMonotonicNs() - opened_ns_) / double(kLauncherNsPerSecond))) {
      graphics_probe_started_ = true;
      GraphicsAdapters().Start();
    }
    graphics_ = GraphicsAdapters().Poll();
  }

  // Lists the displays again only when the runtime saw them change. The monitor choice keeps naming the same display;
  // when that display is gone the change is shown and left for Save or Play, never saved here.
  void WatchDisplays() {
    if (!display_watch_.Changed(DisplayConfigurationGeneration())) {
      return;
    }
    std::vector<MonitorInfo> monitors = ListMonitors();
    REXLOG_INFO("Displays changed: {} connected", monitors.size());
    if (DisplaysAddedOrRemoved(monitors_, monitors)) {
      GraphicsAdapters().Invalidate();
    }
    const MonitorRemap remap = RemapMonitorSetting(settings_.GetInt("monitor", 0), monitors_, monitors);
    monitors_ = std::move(monitors);
    if (remap.changed) {
      settings_.SetInt("monitor", remap.setting);
    }
    if (remap.lost) {
      REXLOG_WARN("The display chosen for the game was disconnected; the game will open on the primary display");
      launcher_->SetStatus(Tr("The chosen display was disconnected. The game will open on the primary display."), 8.0);
    } else if (remap.changed) {
      REXLOG_INFO("The display chosen for the game is now display {}", remap.setting);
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
      case trg::update::UpdateUiAction::kCancel:
        updater_->Cancel();
        break;
      case trg::update::UpdateUiAction::kRecover:
        if (install_.running()) {
          launcher_->SetStatus("Wait for the current install to finish.", 5.0);
          break;
        }
        if (!launcher_->Save()) {
          break;
        }
        SavePlacement(placement_.Flush());
        if (RestartForUpdate([this] { return updater_->BeginRecovery(); })) {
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
    for (const std::string& line : result.diagnostics) {
      REXLOG_INFO("Build diagnostics: {}", line);
    }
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
    install_failure_identity_ = result.identity;
    launcher_->SetStatus(Tr("Install failed: ") + Tr(install_failure_), 8.0);
  }

  void PageAchievements(trg::Ui& ui) {
    const bool installed = game_files_ == GameFiles::kReady;
    if (installed) {
      // Read again in the chosen language when it changes; otherwise once, even when reading failed.
      const uint32_t language = LanguageFor(settings_.Get(kLanguageSetting, kLanguageDefault)).xbox_language;
      if (achievements_ && achievements_->language() != language) {
        achievements_.reset();
        achievements_tried_ = false;
      }
      if (!achievements_ && !achievements_tried_) {
        achievements_tried_ = true;
        achievements_ = std::make_unique<LauncherAchievements>(paths_.game_dir, paths_.user_dir, language);
      }
    }
    const bool readable = installed && achievements_ && achievements_->ok();
    DrawAchievementsPage(ui, installed, readable ? &achievements_->entries() : nullptr,
                         [this](const rex::Achievement& info) { return achievements_->Icon(info); });
  }

  IncidentPage::Places IncidentPlaces() const {
    const std::filesystem::path running = ActiveLogFile();
    return {paths_.logs_dir, running, paths_.user_dir,
            {PortFolder(), paths_.user_dir.parent_path(), paths_.logs_dir.parent_path()}};
  }

  ReportFacts CurrentReportFacts() const {
    static const std::string operating_system = OperatingSystemText();
    const bool ready = game_files_ == GameFiles::kReady;
    ReportFacts facts{PortVersion(),
                      ready ? "Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)" : "Not installed",
#if defined(_WIN32)
                      "Windows",
#else
                      "Linux",
#endif
                      operating_system, "ReXGlue SDK " REXGLUE_VERSION_STRING};
    // Only an identified game has these; for any other state they stay empty rather than guessed.
    if (ready) {
      constexpr char kHex[] = "0123456789ABCDEF";
      facts.title_id = "53450836";
      facts.media_id = "2DF670B9";
      facts.game_build = "Iron Man 2 (Xbox 360) 0.0.0.1";
      for (const uint8_t byte : manifest::kXexSha256) {
        facts.xex_sha256 += kHex[byte >> 4];
        facts.xex_sha256 += kHex[byte & 15];
      }
    }
    return facts;
  }

  rex::ui::IUISystem& ui_;
  LauncherPaths paths_;
  LauncherCallbacks cb_;
  GameSettings& settings_;
  GameFiles::State game_files_ = GameFiles::kMissing;
  std::vector<MonitorInfo> monitors_;
  DisplayChangeWatch display_watch_{DisplayConfigurationGeneration()};
  GraphicsAdapterSnapshot graphics_;
  bool graphics_probe_started_ = false;
  int frames_shown_ = 0;
  int64_t opened_ns_ = NowMonotonicNs();
  DecodedImage header_image_;
  DecodedImage sponsor_image_;
  std::unique_ptr<UiTexture> header_tex_;
  std::unique_ptr<UiTexture> sponsor_tex_;
  std::vector<std::unique_ptr<UiTexture>> graveyard_;
  WindowRevealController reveal_;
  LauncherFramePacer pacer_;
  LauncherLoopMonitor loop_monitor_;
  PresentStallTracker stall_tracker_;
  int64_t last_frame_end_ns_ = 0;
  int64_t last_resize_ns_ = 0;
  uint64_t last_timing_seq_ = 0;
  int applied_overlay_hz_ = 0;
  int submitted_frames_ = 0;
  bool input_wake_pending_ = false;
  bool minimized_ = false;
  bool closed_ = false;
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
  bool waiting_for_show_ = false;
  LauncherFrameRate frame_rate_;
  bool leave_requested_ = false;
  bool leave_gave_up_ = false;
  double leave_started_ = 0.0;
  std::string install_failure_;
  std::string install_failure_text_;
  std::string install_failure_identity_;
  std::shared_ptr<InstallOutcome> outcome_;
  trg::Task install_;
  std::unique_ptr<LauncherAchievements> achievements_;
  bool achievements_tried_ = false;
  std::unique_ptr<trg::update::UpdateController> updater_;
  std::unique_ptr<IncidentPage> incident_page_;
  std::map<std::pair<LauncherPage, int>, PageIconSlot> page_icons_;
  RecentSizes page_icon_sizes_{kPageIconSizesKept};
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

void UpdateLauncherFonts(float density) {
  if (!g_fonts.regular) {
    return;
  }
  density = ValidDpiScale(density);
  if (std::abs(density - g_font_density) < 0.001f) {
    return;
  }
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
  if (ImFontAtlas* atlas = g_fonts.regular->OwnerAtlas) {
    atlas->TexIsBuilt = false;
  }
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

bool DecideShowLauncher(bool files_ready, const LauncherCliOverrides& cli, bool shift_held) {
  const bool setting_skip = Settings().skip_launcher.Get();
  if (cli.skip_launcher.has_value()) {
    g_skipped_once = *cli.skip_launcher;
  } else {
    g_skipped_once = setting_skip;
  }
  const std::string_view skip_source =
      cli.skip_launcher.has_value() ? std::string_view(cli.skip_source)
                                    : (setting_skip ? std::string_view("setting") : std::string_view("none"));
  const bool launcher_enabled = cli.launcher.value_or(Settings().launcher.Get());
  ResetSetting("iron_man_2.skip_launcher");
  const bool show = LauncherWanted(files_ready, g_skipped_once, shift_held, launcher_enabled);
  REXLOG_INFO("Launcher decision: show={} (files_ready={}, skip_once={} [{}], shift={}, launcher={}, attempt={})",
              show, files_ready, g_skipped_once, skip_source, shift_held, launcher_enabled, cli.relaunch_attempt);
  return show;
}

bool ShouldShowLauncher(const std::filesystem::path& game_dir, const LauncherCliOverrides& cli) {
  RecoverInterruptedInstall(game_dir);
  const bool files_ready = CheckAndLogGameFiles(game_dir) == GameFiles::kReady;
  return DecideShowLauncher(files_ready, cli, ShiftHeld());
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
  const float scale = MonitorForSetting(1).scale;
  SetSettingText("ui.fullscreen", "false");
  SetSettingText("ui.window_width", std::to_string(ScaleLogicalToPhysical(width, scale)));
  SetSettingText("ui.window_height", std::to_string(ScaleLogicalToPhysical(height, scale)));
  // Monitor 0 lets SDL centre the window on the primary display, whatever the display order.
  SetSettingText("ui.monitor", "0");
  RequestPreShowStartupCloak(true);
  const WindowPlacement saved = SavedLauncherPlacement();
  InstallPreShowPlacement(PlanPreShow(saved, WorkAreas()), saved);
}

std::unique_ptr<rex::ui::IDialog> CreateLauncher(rex::ui::IUISystem& ui, LauncherPaths paths,
                                                 GameSettings& settings, LauncherCallbacks callbacks) {
  return std::make_unique<LauncherDialog>(ui, std::move(paths), settings, std::move(callbacks));
}

void NotifyLauncherWindowMinimized(bool minimized) {
  if (g_dialog) {
    g_dialog->NotifyMinimized(minimized);
  }
}

void NotifyLauncherWindowResized() {
  if (g_dialog) {
    g_dialog->NotifyResized();
  }
}

void NotifyLauncherInputActivity() {
  if (g_dialog) {
    g_dialog->NotifyInputActivity();
  }
}

void FlushLauncherPlacement() {
  if (g_dialog) {
    g_dialog->FlushPlacementOnClose();
  }
}

void LauncherFileDropped(const std::filesystem::path& path) {
  if (g_dialog) {
    g_dialog->FileDropped(path);
  }
}

}  // namespace iron_man_2
