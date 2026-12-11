#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <rex/app/title_app.h>
#include <rex/hid/input_system.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/logging/logger.h>
#include <rex/path_settings.h>
#include <rex/platform/file.h>
#include <rex/ppc/image.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/ui_system.h>
#include <rex/version.h>

#if IM2_HAS_GUEST
#include <rex/ppc/recompiled_code.h>

#include "guest_functions.h"

extern const rex::ppc::PPCImage kPPCImageConfig;
#endif

#include "achievement_toast_settings.h"
#include "achievements_overlay.h"
#include "active_log.h"
#include "app_settings.h"
#include "controller_db.h"
#include "diagnostics.h"
#include "display_configuration.h"
#include "flight_telemetry.h"
#include "frame_counter.h"
#include "game_files.h"
#include "game_manifest.h"
#include "gameplay_qol.h"
#include "graphics_adapters.h"
#include "graphics_detection.h"
#include "graphics_failure.h"
#include "hang_watchdog.h"
#include "input_summary.h"
#include "language.h"
#include "launcher.h"
#include "localization/achievement_text.h"
#include "localization/game_text.h"
#include "log_filter.h"
#include "dev_gpu_diagnostics.h"
#include "log_path.h"
#include "modal_dialog.h"
#include "platform.h"
#include "port_version.h"
#include "relaunch_command.h"
#include "session_lifecycle.h"
#include "session_log.h"
#include "setting_access.h"
#include "settings.h"
#include "sha256.h"
#include "skip_intro.h"
#include "subtitles.h"
#include "system_info.h"
#include "ultrawide_diagnostics.h"
#include "vulkan_layer_policy.h"
#include "window_host.h"

namespace iron_man_2 {
namespace {

namespace fs = std::filesystem;

constexpr std::chrono::seconds kShutdownWatchdog{15};

std::string RuntimeFingerprint() {
  const auto stamp = rex::platform::GetExecutableFolder() / "rexruntime-patch.txt";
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

rex::ppc::PPCImage GuestImage() {
#if IM2_HAS_GUEST
  return kPPCImageConfig;
#else
  return {};
#endif
}

bool HasVerifiedGuest([[maybe_unused]] std::string_view fingerprint) {
#if IM2_HAS_GUEST
  const auto* mapping = kPPCImageConfig.func_mappings;
  if (!mapping || kPPCImageConfig.image_base != manifest::kImageBase || fingerprint != IM2_RUNTIME_FINGERPRINT) {
    return false;
  }
  for (; mapping->address != 0; ++mapping) {
    if (mapping->address == manifest::kEntryPoint && mapping->host) {
      return true;
    }
  }
#endif
  return false;
}

// F7 toggles the achievements list while the title runs.
class KeyToggle final : public rex::ui::IUIEventListener {
 public:
  KeyToggle(rex::ui::IUISystem& ui, rex::VirtualKey key, std::function<void()> toggle)
      : ui_(ui), key_(key), toggle_(std::move(toggle)), guard_(ui.AddEventListener(*this)) {}

  void OnUIEvent(const rex::ui::UIEvent&) override {}

  void OnInputEvent(rex::InputEvent& e) override {
    if (e.type == rex::InputEvent::Type::kKeyDown && e.key == key_ && !e.repeat) {
      e.handled = true;
      ui_.PostTask([this] { toggle_(); });
    }
  }

 private:
  rex::ui::IUISystem& ui_;
  rex::VirtualKey key_;
  std::function<void()> toggle_;
  rex::ScopeGuard guard_;
};

class LauncherHost final : public rex::app::TitleApp, private rex::ui::IUIEventListener {
 public:
  static int Main(const rex::CLIArgList& args) {
    layer_policy_changes_ = ApplyVulkanLayerPolicy();
    SetApplicationId();
    InitializeProcessUptime();
    ConsumeParentSessionFromEnvironment();
    LauncherHost app(args);
    if (app.Init(args)) {
      app.RunSession();
    }
    return app.Shutdown();
  }

 private:
  enum class LauncherChoice { kNone, kPlay, kRestart, kQuit };

  static inline std::string layer_policy_changes_;

  explicit LauncherHost(const rex::CLIArgList& args) : TitleApp("iron_man_2", GuestImage()), args_(args) {}

  // The launcher runs first, before the title is loaded, and chooses what the process does next.
  void RunSession() {
    if (show_launcher_) {
      OpenLauncher();
      while (launcher_choice_ == LauncherChoice::kNone && RunFrame()) {
      }
      RunFrame();
      launcher_open_ = false;
      SetGameInputGate(false);
      switch (launcher_choice_) {
        case LauncherChoice::kPlay:
          settings_.Apply();
          ApplyLanguage();
          ApplyDetailedLogging();
          break;
        case LauncherChoice::kRestart:
          return;
        default:
          RequestExit(ExitClassification::kLauncherQuit);
          return;
      }
    }
    if (!guest_ready_ || !HasVerifiedGuest(RuntimeFingerprint())) {
      ReportStartupFailure(StartupPhase::kRuntimeFingerprintCheck, "Guest verification failed before boot");
      return;
    }
    const auto check = CheckGameFiles(GameRoot());
    if (check.state != GameFiles::kReady) {
      ReportStartupFailure(StartupPhase::kGameDataValidation, "Game files failed verification: " + check.detail);
      return;
    }
    EnterStartupPhase(StartupPhase::kRuntimeSetup);
    REXLOG_INFO("Title launch: starting guest module (entry {:08X})", manifest::kEntryPoint);
    if (auto launched = LaunchTitle(); launched) {
      relaunch_guard_.MarkSessionSucceeded();
      EnterStartupPhase(StartupPhase::kRunning);
      Run();
    } else {
      ReportStartupFailure(StartupPhase::kRuntimeSetup, launched.error().GetDescription());
    }
  }

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& registry) override {
    EnterStartupPhase(StartupPhase::kPathConfig);
    RegisterSettingAliases(registry);
    REX_TRY_VOID(registry.Register(Settings()));
    settings_registered_ = true;

    const fs::path port_folder = PortFolder();
    REX_TRY_VOID(root.SetText(rex::SettingLayer::kTitle, Utf8(port_folder)));
    shipped_config_ = port_folder / "iron_man_2.toml";
    const std::string explicit_root =
        std::string(args_.Get("user_data_root").value_or(args_.Get("app.user_root").value_or("")));
    user_data_ = SelectUserData({port_folder, explicit_root.empty() ? fs::path() : PathFromUtf8(explicit_root),
                                 !explicit_root.empty()});
    const fs::path user_root = user_data_.root;
    REX_TRY_VOID(REX_PATHS().user_root.SetText(rex::SettingLayer::kTitle, Utf8(user_root)));
    REX_TRY_VOID(REX_PATHS().cache_root.SetText(rex::SettingLayer::kTitle, Utf8(user_root / "cache")));
    const fs::path player_file = PlayerSettingsPath(user_root);
    REX_TRY_VOID(REX_PATHS().config_file.SetText(rex::SettingLayer::kTitle, Utf8(player_file)));
    REX_TRY_VOID(GetTitleRuntime().GetTitlePaths().game_root.SetText(rex::SettingLayer::kTitle,
                                                                       Utf8(port_folder / "game")));
    REX_TRY_VOID(GetInput().GetSettings().shared_pads.SetText(rex::SettingLayer::kTitle, "true"));
    REX_TRY_VOID(GetUI().GetSettings().title.SetText(rex::SettingLayer::kTitle, kWindowTitle));
    // The session log is the app's own file, written through the project's filter.
    REX_TRY_VOID(REX_LOGGER().file.SetText(rex::SettingLayer::kTitle, "false"));

    if (fs::exists(shipped_config_)) {
      MigrateSettingNamesInFile(shipped_config_);
      (void)registry.Load(shipped_config_, rex::SettingLayer::kTitle);
    }
    // DEBUG_SAULO: temporary automatic GPU diagnostics in non-Release builds.
    ApplyDevGpuDiagnostics(registry);
    EnterStartupPhase(StartupPhase::kSettingsLoad);
    LoadPlayerSettings(player_file);
    ConfigureHidMappingsFile(user_root, port_folder);

    derived_settings_ = rex::Bind([this](const auto&...) { ApplyDerivedSettings(); }, Settings().language,
                                  Settings().graphics_adapter, Settings().resolution_scale);

    ApplyDetailedLogging();
    AttachLog(user_root);
    ApplyDevGpuCaptureDirectory(registry, ActiveLogFile());
    InstallCrashReports();
    BeginSession();
    ApplyDerivedSettings();

    logs_dir_ = LogsFolder(port_folder, user_root, ActiveLogFile(), port_folder != rex::platform::GetExecutableFolder());
    const fs::path game_root = GameRoot();
    guest_ready_ = HasVerifiedGuest(RuntimeFingerprint());
    cli_overrides_ = ResolveLauncherCliOverrides(args_.GetAll());
    relaunch_guard_ = RelaunchLoopGuard(cli_overrides_.relaunch_attempt);
    show_launcher_ = !guest_ready_ || ShouldShowLauncher(game_root, cli_overrides_);
    ClearRememberedPlayerWindow();
    if (show_launcher_) {
      RememberPlayerWindow();
      PrepareLauncherWindow();
    } else {
      RequestPreShowStartupCloak(false);
      FitGameWindow(MonitorForSetting(SettingInt("ui.monitor", 1)));
    }
    return rex::Ok();
  }

  rex::Result<void> OnInit() override {
    EnterStartupPhase(StartupPhase::kLoggingInit);
    rex::ui::IUISystem& ui = GetUI();
    if (!ui.HasWindow()) {
      ReportStartupFailure(StartupPhase::kGraphicsInit, "No usable graphical display session");
      RunLauncherWithoutGraphics(DescribeGraphicsFailureInfo());
      error_shown_ = true;
      return std::unexpected(rex::Error(rex::ErrorCategory::kRuntime, "No usable graphical display session"));
    }
#if defined(_WIN32)
    GraphicsAdapters().Start();
#endif
    StartDisplayConfigurationWatch();
    InstallSessionLogCleanup();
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
    REXLOG_INFO("Supported XEX: {} ({} bytes), Title ID {:08X}, Media ID {:08X}, SHA-256 {}", manifest::kXexName,
                manifest::kXexSize, manifest::kTitleId, manifest::kMediaId, ToHex(manifest::kXexSha256));
    EnterStartupPhase(StartupPhase::kRuntimeFingerprintCheck);
    const auto fingerprint = RuntimeFingerprint();
    REXLOG_INFO("Runtime fingerprint: {}", fingerprint);
#if IM2_HAS_GUEST
    if (guest_ready_) {
      InstallGuestFunctionTable(kPPCImageConfig.func_mappings);
      REXLOG_INFO("Verified guest image {:08X}, entry {:08X}", manifest::kImageBase, manifest::kEntryPoint);
    } else {
      REXLOG_ERROR("The compiled guest does not match the staged runtime or entry point. Play is unavailable.");
    }
#endif
    const fs::path player_file = PlayerSettingsPath(UserRoot());
    ApplyResolutionLimit(player_file);
    settings_.Capture(player_file, shipped_config_);
    settings_.CaptureLateRegistered();
    settings_.MarkWindowCreated();
    ApplyWindowIcon();

    void* handle = WindowNativeHandle(ui);
    ResetSetting("iron_man_2.skip_launcher");
    ResetSetting("iron_man_2.relaunch_attempt");
    if (!show_launcher_ && ShiftHeldAfterWindowOpened()) {
      show_launcher_ = true;
    }
    if (!show_launcher_) {
      SetWindowStartupCloak(handle, false);
    }
    listener_guard_ = ui.AddEventListener(*this);
    LoadLauncherFonts(&ui.GetFonts(), WindowContentScale(ui));
    AttachWindowHost(ui, GetInput(), [this] { ToggleWindowMode(); });
    SetFrameTelemetryGraphics(&GetGraphics());
    ModalDialog::AttachEscapeKey(ui);
    CreateFrameCounter(ui);
    const auto display = MonitorForSetting(ui.GetSettings().monitor.Get());
    const auto drawable = CurrentDrawableSize(ui);
    StartupWindowInfo startup;
    startup.selected_width = std::atoi(settings_.Get("window_width", "0").c_str());
    startup.selected_height = std::atoi(settings_.Get("window_height", "0").c_str());
    startup.configured_width = ui.GetSettings().window_width.Get();
    startup.configured_height = ui.GetSettings().window_height.Get();
    startup.output_width = drawable.width;
    startup.output_height = drawable.height;
    startup.fullscreen = WindowIsFullscreen(ui);
    startup.controller = ControllerSummary();
    LogStartupDiagnostics(settings_, display, ui.GetSettings().monitor.Get(), GameRoot(), startup);
    CheckWindowDisplay(handle, ui.GetSettings().monitor.Get());
    StartHangWatchdog(handle, RuntimeFingerprint());
    EnterStartupPhase(StartupPhase::kRunning);
    return rex::Ok();
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    TeardownTitleUi();
    ApplyPortugueseText(title);
    ApplyGameplayQoL(title);
    LogSkipIntroState();
    LogSubtitlesState();
    ApplyAchievementToastSettings(Settings().achievement_notifications.Get());
    LogFlightTelemetryState();
    LogUltrawideDiagnosticsState();
    EnterStartupPhase(StartupPhase::kGuestExecution);
    achievements_key_ =
        std::make_unique<KeyToggle>(GetUI(), rex::VirtualKey::kF7, [this] { ToggleAchievements(); });
    REX_LOGGER().Flush();
    return rex::Ok();
  }

  // Portuguese (Brazil) runs the English game: its string table and achievement catalog are served translated. Any
  // failure keeps the English text and is logged; the game files, saves and profiles are never written.
  void ApplyPortugueseText(rex::kernel::TitleRuntime& title) {
    if (Settings().language.Get() != kPortugueseBrazilKey) {
      return;
    }
    const fs::path cache = UserRoot() / "cache" / "localization" / kPortugueseBrazilKey;
    const localization::GameTextLink text = localization::LinkPortugueseGameText(title.GetFileSystem(), cache);
    if (text.active) {
      REXLOG_INFO("Portuguese (Brazil) game text: {}", text.summary);
    } else {
      REXLOG_WARN("Portuguese (Brazil) game text: English kept, {}", text.summary);
    }
    const localization::AchievementCatalogTranslation achievements = localization::TranslateAchievementCatalog(
        title.GetAchievementManager(), localization::PortugueseBrazilAchievementText());
    if (achievements.failed) {
      REXLOG_WARN("Portuguese (Brazil) achievements: the runtime refused the translated catalog; English kept");
    } else {
      REXLOG_INFO("Portuguese (Brazil) achievements: {} of {} translated", achievements.translated,
                  achievements.total);
    }
  }

  // The overlay adds Exit Game to the game's own menus. A package that differs, a cache that cannot be written or a
  // link the runtime refuses keeps the original menus and is logged; the installed game is never written.
  void ApplyGameplayQoL(rex::kernel::TitleRuntime& title) {
    const fs::path cache = UserRoot() / "cache" / "gameplay_qol" / "im2-qol-b8e521";
    const GameplayQoLLink link =
        LinkGameplayQoLPackage(title.GetFileSystem(), cache, Settings().language.Get());
    if (link.active) {
      REXLOG_INFO("Gameplay QoL: {}", link.summary);
#ifdef IM2_DEV_QOL_DIAGNOSTICS
      REXLOG_INFO("[DEBUG_SAULO][QoL] core package mounted and linked");
#endif
    } else {
      REXLOG_WARN("Gameplay QoL: Exit Game not added, {}", link.summary);
    }
  }

  void OnTitleExit(rex::kernel::TitleExitReason reason) override {
    RequestExit(ExitClassification::kNormalGuestExit);
    TitleApp::OnTitleExit(reason);
  }

  void OnShutdown() override {
    TeardownTitleUi();
    // Joined and released here, on the UI thread between frames, rather than in static destruction.
    GraphicsAdapters().Shutdown();
    StopDisplayConfigurationWatch();
    ModalDialog::DetachEscapeKey();
    SetFrameTelemetryGraphics(nullptr);
    DetachWindowHost();
    launcher_guard_ = {};
    listener_guard_ = {};
    EndSession();
    if (IsNormalExit(GlobalLifecycle().exit_classification())) {
      REXLOG_INFO("{}", FormatCleanExit(ProcessUptimeText()));
    }
  }

  // A graphics driver that cannot start fails while the providers come up, before OnInit: the player gets the graphics
  // error screen with the game files status.
  void ReportError(std::string_view message) override {
    if (error_shown_) {
      return;
    }
    if (GetPhase() == rex::app::AppPhase::kProviders) {
      error_shown_ = true;
      EnterStartupPhase(StartupPhase::kGraphicsInit);
      const GraphicsFailure failure = DescribeGraphicsFailure(GraphicsFailureFactsNow());
      ReportStartupFailure(StartupPhase::kGraphicsInit, failure.component + ": " + failure.reason + " (" +
                                                           std::string(message) + ")");
      for (const std::string& action : failure.actions) {
        REXLOG_ERROR("Graphics recovery: {}", action);
      }
      REX_LOGGER().Flush();
      RunLauncherWithoutGraphics(DescribeGraphicsFailureInfo());
      return;
    }
    TitleApp::ReportError(message);
  }

  void OnRelease() override {
    FinalizeSessionLog();
    derived_settings_ = {};
    if (settings_registered_) {
      REX_SETTINGS().Unregister(Settings());
      settings_registered_ = false;
    }
    TitleApp::OnRelease();
  }

  void OnInputEvent(rex::InputEvent&) override {}

  void OnUIEvent(const rex::ui::UIEvent& event) override {
    using Type = rex::ui::UIEvent::Type;
    switch (event.GetType()) {
      case Type::kDPIChanged:
        UpdateLauncherFonts(WindowContentScale(GetUI()));
        break;
      case Type::kClosing:
        if (launcher_open_) {
          FlushLauncherPlacement();
        }
        if (GetTitleRuntime().IsLoaded()) {
          CloseSessionForWindowClose();
          std::_Exit(0);
        }
        RequestExit(ExitClassification::kWindowClose);
        BeginShutdown();
        break;
      default:
        break;
    }
  }

 private:
  void OpenLauncher() {
    EnterStartupPhase(StartupPhase::kLauncherUi);
    REXLOG_INFO("Launcher shown");
    launcher_open_ = true;
    SetGameInputGate(true);
    const fs::path user_root = UserRoot();
    LauncherCallbacks callbacks;
    if (guest_ready_) {
      callbacks.play = [this] { launcher_choice_ = LauncherChoice::kPlay; };
      callbacks.window_changed = [this] { return settings_.WindowChanged(); };
      callbacks.restart = [this] {
        if (!relaunch_guard_.TryReserveRelaunch()) {
          REXLOG_WARN("Relaunch blocked: bounded relaunch attempt limit ({}) reached", kMaxRelaunchAttempts);
          return false;
        }
        const std::wstring extra = FormatRelaunchExtraWideArgs(relaunch_guard_.attempt());
        if (!RelaunchSession([&extra] { return RelaunchSelf(extra); })) {
          relaunch_guard_.CancelFailedRelaunch();
          return false;
        }
        launcher_choice_ = LauncherChoice::kRestart;
        return true;
      };
    }
    callbacks.quit = [this] { launcher_choice_ = LauncherChoice::kQuit; };
    callbacks.window_handle = [this] { return WindowNativeHandle(GetUI()); };
    callbacks.window_fullscreen = [this] { return WindowIsFullscreen(GetUI()); };
    callbacks.set_window_fullscreen = [](bool fullscreen) { SetWindowFullscreen(fullscreen); };
    GetUI().AddDialog(CreateLauncher(GetUI(),
                                     {GameRoot(), user_root, PlayerSettingsPath(user_root), logs_dir_,
                                      user_data_.outcome, RuntimeFingerprint()},
                                     settings_, std::move(callbacks)));
  }

  // Shutdown runs in the SDK's order. The watchdog only ends the process when a guest thread cannot be stopped.
  void BeginShutdown() {
    if (shutdown_started_.exchange(true)) {
      return;
    }
    REXLOG_INFO("Shutdown requested.");
    std::thread([] {
      std::this_thread::sleep_for(kShutdownWatchdog);
      REXLOG_ERROR("Shutdown did not finish within {} s; exiting.", kShutdownWatchdog.count());
      FinalizeSessionLog();
      REX_LOGGER().Flush();
      std::_Exit(1);
    }).detach();
    rex::app::RequestShutdown(0);
  }

  // The player's choices become the settings the runtime starts from. Runs while the app configures, before any device
  // exists, so the graphics adapter and render resolution are in place.
  void ApplyDerivedSettings() {
    ApplyResolutionScale();
    ApplyLanguage();
    ApplyGraphicsAdapter(PlayerSettingsPath(UserRoot()));
  }

  void AttachLog(const fs::path& user_root) {
    const fs::path port_folder = PortFolder();
    fs::path logs = LogsFolder(port_folder, user_root, {}, port_folder != rex::platform::GetExecutableFolder());
    fs::path file;
    if (const auto inherited = TakeInheritedSessionLog({port_folder / "logs", user_root / "logs"})) {
      file = *inherited;
    } else {
      file = NextLogFile(logs, "iron_man_2");
      if (file.empty() && logs != user_root / "logs") {
        logs = user_root / "logs";
        file = NextLogFile(logs, "iron_man_2");
      }
    }
    if (!file.empty()) {
      AttachSessionLog(file);
    }
  }

  fs::path UserRoot() { return REX_PATHS().user_root.Get(); }

  fs::path GameRoot() {
    if (const auto given = args_.Get("game_data_root")) {
      return fs::absolute(PathFromUtf8(std::string(*given)));
    }
    if (const auto given = args_.Get("title.game_root")) {
      return fs::absolute(PathFromUtf8(std::string(*given)));
    }
    return GetTitleRuntime().GetTitlePaths().game_root.Get();
  }

  GraphicsFailureFacts GraphicsFailureFactsNow() {
    GraphicsFailureFacts facts;
    facts.backend = GraphicsBackendName();
    facts.gpu_plugin = SettingText("gpu");
    facts.config_file = Utf8(shipped_config_.filename());
    std::error_code ec;
    facts.config_found = !shipped_config_.empty() && fs::is_regular_file(shipped_config_, ec);
    if (facts.config_found) {
      std::ifstream config(shipped_config_, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(config)), std::istreambuf_iterator<char>());
      facts.config_names_plugin = text.find("gpu") != std::string::npos;
    }
    facts.saved_card = Settings().graphics_adapter.Get();
    const std::vector<GraphicsAdapter> adapters = CachedGraphicsAdapters();
    facts.usable_cards = int(adapters.size());
    if (const auto choice = ResolveGraphicsAdapter(facts.saved_card, adapters)) {
      facts.selected_card = GraphicsAdapterLabel(choice->adapter, adapters);
    }
    facts.settings_file = Utf8(PlayerSettingsPath(UserRoot()));
    facts.log_file = Utf8(ActiveLogFile());
    return facts;
  }

  GraphicsFallbackInfo DescribeGraphicsFailureInfo() {
    const GraphicsFailure failure = DescribeGraphicsFailure(GraphicsFailureFactsNow());
    const auto check = CheckGameFiles(GameRoot());
    GraphicsFallbackInfo info{Utf8(GameRoot()), check.detail, check.state == GameFiles::kReady, failure.component,
                              GraphicsFailureText(failure)};
    if (!Settings().graphics_adapter.Get().empty()) {
      info.reset_graphics_card = [file = PlayerSettingsPath(UserRoot())] { return ResetGraphicsCardChoice(file); };
    }
    return info;
  }

  // F11 changes the window at once and keeps the choice for the next start.
  void ToggleWindowMode() {
    const bool fullscreen = !WindowIsFullscreen(GetUI());
    SetWindowFullscreen(fullscreen);
  }

  void ToggleAchievements() {
    if (launcher_open_ || !GetTitleRuntime().IsLoaded()) {
      return;
    }
    if (achievements_open_) {
      if (achievements_) {
        achievements_->RequestClose();
      }
      return;
    }
    OpenAchievements();
  }

  // The overlay is owned by the UI system and closes itself; `closed` runs as it goes.
  void OpenAchievements() {
    if (ModalDialog::AnyOpen() || !GetTitleRuntime().IsLoaded()) {
      return;
    }
    auto overlay = std::make_unique<AchievementsOverlay>(GetUI(), GetTitleRuntime(), [this] {
      achievements_ = nullptr;
      achievements_open_ = false;
    });
    achievements_ = overlay.get();
    achievements_open_ = true;
    GetUI().AddDialog(std::move(overlay));
  }

  void TeardownTitleUi() {
    if (achievements_) {
      achievements_->RequestClose();
    }
    achievements_key_.reset();
  }

  rex::CLIArgList args_;
  LauncherCliOverrides cli_overrides_;
  RelaunchLoopGuard relaunch_guard_;
  GameSettings settings_;
  fs::path shipped_config_;
  fs::path logs_dir_;
  UserDataSelection user_data_;
  rex::ScopeGuard derived_settings_;
  rex::ScopeGuard listener_guard_;
  rex::ScopeGuard launcher_guard_;
  std::unique_ptr<KeyToggle> achievements_key_;
  AchievementsOverlay* achievements_ = nullptr;
  std::atomic<bool> shutdown_started_{false};
  LauncherChoice launcher_choice_ = LauncherChoice::kNone;
  bool achievements_open_ = false;
  bool guest_ready_ = false;
  bool show_launcher_ = true;
  bool launcher_open_ = false;
  bool settings_registered_ = false;
  bool error_shown_ = false;
};

}  // namespace
}  // namespace iron_man_2

REX_DETAIL_ENTRY_POINTS(iron_man_2::LauncherHost::Main)
