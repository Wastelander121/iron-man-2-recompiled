#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/windowed_app_context.h>
#include <rex/version.h>

#if IM2_HAS_GUEST
#include <rex/input/device_assignment.h>
#include <rex/input/input_system.h>
#include <rex/ppc/func.h>
#include <rex/runtime.h>
#include <rex/system/interfaces/input.h>

#include "guest_functions.h"

extern const rex::PPCImageInfo PPCImageConfig;
#endif

#include "achievement_toast.h"
#include "achievements_overlay.h"
#include "active_log.h"
#include "controller_db.h"
#include "diagnostics.h"
#include "frame_counter.h"
#include "game_files.h"
#include "game_manifest.h"
#include "graphics_adapters.h"
#include "graphics_detection.h"
#include "graphics_failure.h"
#include "hang_watchdog.h"
#include "input_focus.h"
#include "input_summary.h"
#include "internal_render_scale.h"
#include "launcher.h"
#include "launcher_frame_rate.h"
#include "log_filter.h"
#include "log_path.h"
#include "modal_dialog.h"
#include "platform.h"
#include "port_version.h"
#include "retained_resources.h"
#include "session_lifecycle.h"
#include "session_log.h"
#include "settings.h"
#include "sha256.h"
#include "skip_intro.h"
#include "system_info.h"
#include "ultrawide_diagnostics.h"
#include "vulkan_layer_policy.h"
#include "window_host.h"

namespace iron_man_2 {
namespace {

namespace fs = std::filesystem;

std::string RuntimeFingerprint() {
  const auto stamp = rex::filesystem::GetExecutableFolder() / "rexruntime-patch.txt";
  std::ifstream file(stamp);
  std::string line;
  constexpr std::string_view key = "inputs_sha256=";
  while (std::getline(file, line)) {
    if (line.starts_with(key)) {
      line.erase(0, key.size());
      if (line.size() == 64 && std::all_of(line.begin(), line.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
          })) {
        return line;
      }
    }
  }
  return "unavailable";
}

rex::PPCImageInfo GuestImage() {
#if IM2_HAS_GUEST
  return PPCImageConfig;
#else
  return {};
#endif
}

bool HasVerifiedGuest([[maybe_unused]] std::string_view fingerprint) {
#if IM2_HAS_GUEST
  const auto* mapping = PPCImageConfig.func_mappings;
  if (!mapping || PPCImageConfig.image_base != manifest::kImageBase || fingerprint != IM2_RUNTIME_FINGERPRINT) {
    return false;
  }
  for (; mapping->guest != 0; ++mapping) {
    if (mapping->guest == manifest::kEntryPoint && mapping->host) {
      return true;
    }
  }
#endif
  return false;
}

class LauncherHost final : public rex::ReXApp {
 public:
  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& ctx) {
    layer_policy_changes_ = ApplyVulkanLayerPolicy();
    SetApplicationId();
    return std::unique_ptr<LauncherHost>(new LauncherHost(ctx));
  }

 private:
  static inline std::string layer_policy_changes_;

  explicit LauncherHost(rex::ui::WindowedAppContext& ctx) : ReXApp(ctx, "iron_man_2", GuestImage()) {}

  void OnConfigurePaths(rex::PathConfig& paths) override {
    EnterStartupPhase(StartupPhase::kPathConfig);
    const fs::path port_folder = PortFolder();
    shipped_config_ = paths.config_path;
    paths.game_data_root = paths.game_data_root.empty() ? port_folder / "game" : fs::absolute(paths.game_data_root);
    user_data_ = SelectUserData({port_folder, paths.user_data_root, !REXCVAR_GET(user_data_root).empty()});
    paths.user_data_root = user_data_.root;
    if (REXCVAR_GET(cache_root).empty()) {
      paths.cache_root = user_data_.root / "cache";
    }
    const bool appimage = port_folder != rex::filesystem::GetExecutableFolder();
    logs_dir_ = LogsFolder(port_folder, paths.user_data_root, {}, appimage);
    if (const auto inherited = TakeInheritedSessionLog({port_folder / "logs", paths.user_data_root / "logs"})) {
      rex::cvar::SetFlagFromCommandLine("log_file", Utf8(*inherited));
    } else if (REXCVAR_GET(log_file).empty()) {
      auto file = NextLogFile(logs_dir_, "iron_man_2");
      if (file.empty() && logs_dir_ != paths.user_data_root / "logs") {
        logs_dir_ = paths.user_data_root / "logs";
        file = NextLogFile(logs_dir_, "iron_man_2");
      }
      if (!file.empty()) {
        rex::cvar::SetFlagFromCommandLine("log_file", Utf8(file));
      }
    }
  }

  void OnPostInitLogging() override {
#if defined(_WIN32)
    // The Graphics card is applied before the window exists; the cards are found while the settings load.
    GraphicsAdapters().Start();
#endif
    InitializeProcessUptime();
    InstallCrashReports();
    BeginSession();
    EnterStartupPhase(StartupPhase::kSettingsLoad);
    LoadPlayerSettings(PlayerSettingsPath(user_data_root()));
    ConfigureHidMappingsFile(user_data_root(), PortFolder());
    ApplyLanguage();
    ApplyDetailedLogging();
    const auto message = DescribeUserData(user_data_);
    if (message.warning) {
      REXLOG_WARN("{}", message.text);
    } else {
      REXLOG_INFO("{}", message.text);
    }
    const ApplicationIdentity identity{
        "Iron Man 2", PortVersion(), BuildConfigurationName(), ArchitectureName(), REXGLUE_VERSION_STRING,
        GraphicsBackendName(),
    };
    REXLOG_INFO("{}", FormatApplicationVersion(identity));
    REXLOG_INFO("{}", FormatBuildIdentity(identity));
    if (!layer_policy_changes_.empty()) {
      REXLOG_INFO("Vulkan layers kept out of this process: {}", layer_policy_changes_);
    }
    REXLOG_INFO("Supported XEX: {} ({} bytes), Title ID {:08X}, Media ID {:08X}, SHA-256 {}",
                manifest::kXexName, manifest::kXexSize, manifest::kTitleId, manifest::kMediaId,
                ToHex(manifest::kXexSha256));
    EnterStartupPhase(StartupPhase::kRuntimeFingerprintCheck);
    const auto fingerprint = RuntimeFingerprint();
    guest_ready_ = HasVerifiedGuest(fingerprint);
    REXLOG_INFO("Runtime fingerprint: {}", fingerprint);
#if IM2_HAS_GUEST
    if (guest_ready_) {
      InstallGuestFunctionTable(PPCImageConfig.func_mappings);
      REXLOG_INFO("Verified guest image {:08X}, entry {:08X}", manifest::kImageBase, manifest::kEntryPoint);
    } else {
      REXLOG_ERROR("The compiled guest does not match the staged runtime or entry point. Play is unavailable.");
    }
#endif
    ApplyGraphicsAdapter(PlayerSettingsPath(user_data_root()));
    ApplyUpscaler();
    ApplyInternalRenderPath();
  }

  void OnPreSetup(rex::RuntimeConfig&) override {
    rex::cvar::SetFlagByName(kShowAfterFirstPresentCvar, "true");
    settings_.Capture(PlayerSettingsPath(user_data_root()), shipped_config_);
    show_launcher_ = !guest_ready_ || ShouldShowLauncher(game_data_root());
    if (show_launcher_) {
      PrepareLauncherWindow();
    }
    settings_.MarkWindowCreated();
    if (!show_launcher_) {
      FitGameWindow(MonitorForSetting(REXCVAR_GET(monitor)));
    }
  }

  bool SetupPresentation() override {
    EnterStartupPhase(StartupPhase::kGraphicsInit);
    if (ReXApp::SetupPresentation() && imgui_drawer()) {
      return true;
    }
    const GraphicsFailure failure = DescribeGraphicsFailure(GraphicsFailureFactsNow());
    ReportStartupFailure(StartupPhase::kGraphicsInit, failure.component + ": " + failure.reason);
    for (const std::string& action : failure.actions) {
      REXLOG_ERROR("Graphics recovery: {}", action);
    }
    const auto check = CheckGameFiles(game_data_root());
    GraphicsFallbackInfo info{Utf8(game_data_root()), check.detail, check.state == GameFiles::kReady,
                              failure.component, GraphicsFailureText(failure)};
    if (!rex::cvar::GetFlagByName(kGraphicsAdapterSetting).empty()) {
      info.reset_graphics_card = [file = PlayerSettingsPath(user_data_root())] { return ResetGraphicsCardChoice(file); };
    }
    RunLauncherWithoutGraphics(info);
    return false;
  }

  GraphicsFailureFacts GraphicsFailureFactsNow() const {
    GraphicsFailureFacts facts;
    facts.backend = GraphicsBackendName();
    facts.gpu_plugin = rex::cvar::GetFlagByName("gpu_plugin");
    facts.config_file = Utf8(shipped_config_.filename());
    std::error_code ec;
    facts.config_found = !shipped_config_.empty() && fs::is_regular_file(shipped_config_, ec);
    if (facts.config_found) {
      std::ifstream config(shipped_config_, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(config)), std::istreambuf_iterator<char>());
      facts.config_names_plugin = text.find("gpu_plugin") != std::string::npos;
    }
    facts.saved_card = rex::cvar::GetFlagByName(kGraphicsAdapterSetting);
    const std::vector<GraphicsAdapter> adapters = CachedGraphicsAdapters();
    facts.usable_cards = int(adapters.size());
    if (const auto choice = ResolveGraphicsAdapter(facts.saved_card, adapters)) {
      facts.selected_card = GraphicsAdapterLabel(choice->adapter, adapters);
    }
    facts.settings_file = Utf8(PlayerSettingsPath(user_data_root()));
    facts.log_file = Utf8(ActiveLogFile());
    return facts;
  }

  void OnConfigureFonts(ImFontAtlas* atlas) override {
    LoadLauncherFonts(atlas, window() ? float(window()->GetDpi()) / float(window()->GetMediumDpi()) : 1.0f);
  }

  void OnDpiScaleChanged(float scale) override {
    UpdateLauncherFonts(imgui_drawer(), immediate_drawer(), scale);
  }

  void OnCreateDialogs(rex::ui::ImGuiDrawer*) override {
    for (const char* bind : {"bind_debug_overlay", "bind_console", "bind_settings"}) {
      rex::ui::UnregisterBind(bind);
    }
  }

  std::unique_ptr<rex::ui::AchievementNotificationDialog> CreateAchievementNotificationDialog() override {
    if (!imgui_drawer() || !immediate_drawer() || !runtime()) {
      return nullptr;
    }
    return std::make_unique<AchievementToast>(imgui_drawer(), immediate_drawer(), runtime());
  }

  // F7 (bind_achievements) toggles the list. The overlay deletes itself when it closes, so this class owns it
  // rather than ReXApp.
  std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementsOverlay() override {
    if (achievements_) {
      achievements_->RequestClose();
    } else {
      OpenAchievements();
    }
    return nullptr;
  }

  void OpenAchievements() {
    if (achievements_ || ModalDialog::AnyOpen() || !runtime() || !runtime()->kernel_state() || !imgui_drawer() ||
        !immediate_drawer()) {
      return;
    }
    achievements_ = new AchievementsOverlay(imgui_drawer(), immediate_drawer(), runtime(), &achievements(),
                                            [this] { achievements_ = nullptr; });
  }

  void CloseAchievements() {
    // Between frames, so also a closing overlay goes now: its icons must not outlive the immediate drawer.
    delete achievements_;
  }

  std::optional<rex::PathConfig> OnFinalizePaths(const rex::PathConfig& paths,
                                                 std::function<void(rex::PathConfig)> resume) override {
    window()->SetTitle(kWindowTitle);
    ApplyWindowIcon();
    ApplyResolutionLimit(PlayerSettingsPath(user_data_root()));
    settings_.CaptureLateRegistered();
    AttachWindowHost(window(), app_context(), [this] { return imgui_drawer()->GetIO().WantCaptureMouse; });
    CreateCursorSync(imgui_drawer());
    const auto display = MonitorForSetting(REXCVAR_GET(monitor));
    const auto drawable = CurrentDrawableSize(window());
    StartupWindowInfo startup;
    startup.configured_width = int(window()->GetDesiredLogicalWidth());
    startup.configured_height = int(window()->GetDesiredLogicalHeight());
    startup.output_width = drawable.width;
    startup.output_height = drawable.height;
    startup.fullscreen = window()->IsFullscreen();
    startup.controller = ControllerSummary();
    LogStartupDiagnostics(settings_, display, REXCVAR_GET(monitor), paths.game_data_root, startup);
    if (!show_launcher_ && !ShiftHeldAfterWindowOpened()) {
      settings_.Apply();
      return paths;
    }
    EnterStartupPhase(StartupPhase::kLauncherUi);
    LauncherCallbacks callbacks;
    if (guest_ready_) {
      callbacks.play = [this, resume, paths] {
        app_context().CallInUIThreadDeferred([this, resume, paths] {
          settings_.Apply();
          ApplyDetailedLogging();
          resume(paths);
        });
      };
      callbacks.window_changed = [this] { return settings_.WindowChanged(); };
      callbacks.restart = [this] {
        if (!RelaunchSession([] { return RelaunchSelf(L"--iron_man_2_skip_launcher=true"); })) {
          return false;
        }
        app_context().CallInUIThreadDeferred([] {
          PrepareHardExit();
          std::_Exit(0);
        });
        return true;
      };
    }
    callbacks.quit = [this] {
      RequestExit(ExitClassification::kLauncherQuit);
      app_context().CallInUIThreadDeferred([this] { app_context().QuitFromUIThread(); });
    };
    callbacks.window_handle = [this] { return window()->GetNativeWindowHandle(); };
    callbacks.window_fullscreen = [this] { return window()->IsFullscreen(); };
    callbacks.set_window_fullscreen = [this](bool fullscreen) { window()->SetFullscreen(fullscreen); };
    const auto logs = LogsFolder(PortFolder(), user_data_root(), ActiveLogFile(), logs_dir_ == user_data_root() / "logs");
    ShowLauncher(imgui_drawer(), {paths.game_data_root, paths.user_data_root, PlayerSettingsPath(paths.user_data_root),
                                  logs, user_data_.outcome, immediate_drawer(), RuntimeFingerprint()},
                 settings_, std::move(callbacks));
    return std::nullopt;
  }

  void OnFileDrop(rex::ui::FileDropEvent& e) override { LauncherFileDropped(e.filename()); }

  bool ConstructRuntime(const rex::PathConfig& paths) override {
    EnterStartupPhase(StartupPhase::kGameDataValidation);
    if (!guest_ready_ || !HasVerifiedGuest(RuntimeFingerprint())) {
      ReportStartupFailure(StartupPhase::kRuntimeFingerprintCheck, "Guest verification failed before boot");
      return false;
    }
    const auto check = CheckGameFiles(paths.game_data_root);
    if (check.state != GameFiles::kReady) {
      ReportStartupFailure(StartupPhase::kGameDataValidation, "Game files failed verification: " + check.detail);
      return false;
    }
    auto retail = paths;
    retail.update_data_root.clear();
    EnterStartupPhase(StartupPhase::kRuntimeSetup);
    if (!ReXApp::ConstructRuntime(retail)) {
      ReportStartupFailure(StartupPhase::kRuntimeSetup, "Runtime setup failed");
      return false;
    }
#if IM2_HAS_GUEST
    ConfigureGameInput();
#endif
    return true;
  }

#if IM2_HAS_GUEST
  // The game plays as user 0 only, so every pad and the keyboard feed it. Input is read only while this window
  // has focus and no overlay is open, so a second instance in the background stays idle.
  void ConfigureGameInput() {
    auto* input = static_cast<rex::input::InputSystem*>(runtime()->input_system());
    if (!input) {
      return;
    }
    input->SetDeviceAssignment(std::make_unique<rex::input::SharedAssignment>());
    input->SetActiveCallback([] { return GameReadsInput(LocalInputAccepted(), ModalDialog::AnyOpen()); });
    REXLOG_INFO("Input: all controllers and the keyboard feed player 1; input follows window focus");
  }
#endif

  void OnPreLaunchModule() override {
    REXLOG_INFO("{}", DescribeInternalRenderResolution(
                          SupportedResolutionScale(std::atoi(rex::cvar::GetFlagByName("resolution_scale").c_str())),
                          std::atoi(rex::cvar::GetFlagByName(kInternalRenderScaleSetting).c_str())));
    LogSkipIntroState();
    LogUltrawideDiagnosticsState();
    EnterStartupPhase(StartupPhase::kGuestExecution);
  }

  void OnPostLaunchModule(rex::system::XThread*) override {
    EnterStartupPhase(StartupPhase::kRunning);
    CreateFrameCounter(imgui_drawer());
    ModalDialog::AttachEscapeKey(window());
    StartHangWatchdog(window()->GetNativeWindowHandle(), RuntimeFingerprint());
  }

  void OnGuestThreadExit(rex::system::XThread*) override { RequestExit(ExitClassification::kNormalGuestExit); }

  void OnClosing(rex::ui::UIEvent&) override {
    if (runtime()) {
      CloseSessionForWindowClose();
      std::_Exit(0);
    }
    RequestExit(ExitClassification::kWindowClose);
    app_context().QuitFromUIThread();
  }

  void OnShutdown() override {
#if IM2_HAS_GUEST
    if (runtime() && runtime()->input_system()) {
      runtime()->input_system()->Shutdown();
    }
#endif
    // Joined and released here, on the UI thread between frames, rather than in static destruction.
    GraphicsAdapters().Shutdown();
    LauncherResources().ReleaseNow();
    ModalDialog::DetachEscapeKey();
    CloseAchievements();
    DetachWindowHost();
    EndSession();
    if (IsNormalExit(GlobalLifecycle().exit_classification())) {
      REXLOG_INFO("{}", FormatCleanExit(ProcessUptimeText()));
    }
  }

  fs::path shipped_config_;
  fs::path logs_dir_;
  UserDataSelection user_data_;
  GameSettings settings_;
  AchievementsOverlay* achievements_ = nullptr;
  bool guest_ready_ = false;
  bool show_launcher_ = true;
};

}  // namespace
}  // namespace iron_man_2

REX_DEFINE_APP(iron_man_2, iron_man_2::LauncherHost::Create)
