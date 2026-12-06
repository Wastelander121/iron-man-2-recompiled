#include "launcher_pages.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <system_error>

#include <imgui.h>
#include <imgui_internal.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/version.h>

#include "trg/platform.h"

#include "aspect_ratio.h"
#include "controller_glyphs.h"
#include "frame_rate.h"
#include "hdr_capability.h"
#include "internal_render_scale.h"
#include "keybinds.h"
#include "language.h"
#include "localization/ui_text.h"
#include "log_filter.h"
#include "multisampling.h"
#include "port_version.h"
#include "presentation_setting.h"
#include "settings.h"
#include "skip_intro.h"
#include "user_data.h"

namespace iron_man_2 {
namespace {

#if defined(_WIN32)
constexpr const char* kPlatformName = "Windows x64";
#else
constexpr const char* kPlatformName = "Linux x86-64";
#endif

std::string Size(int width, int height) {
  return std::to_string(width) + " \xC3\x97 " + std::to_string(height);
}

std::string DisplayUrl(const char* url) {
  const std::string text = url;
  const size_t scheme = text.find("://");
  return scheme == std::string::npos ? text : text.substr(scheme + 3);
}

std::vector<trg::Option> RenderResolutionOptions(int max_scale) {
  std::vector<trg::Option> options;
  for (int scale = 1; scale <= max_scale; ++scale) {
    options.push_back({std::to_string(scale), ResolutionScaleLabel(scale, Tr("Original"))});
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

const MonitorInfo* SelectedMonitor(const trg::SettingsStore& settings, const std::vector<MonitorInfo>& monitors) {
  const int index = settings.GetInt("monitor", 0);
  if (index >= 1 && index <= int(monitors.size())) {
    return &monitors[size_t(index - 1)];
  }
  for (const MonitorInfo& m : monitors) {
    if (m.primary) {
      return &m;
    }
  }
  return monitors.empty() ? nullptr : &monitors.front();
}

AspectRatio SelectedAspectRatio(const trg::SettingsStore& settings) {
  return EffectiveAspectRatio(settings.Get("iron_man_2_aspect_ratio", "16:9"));
}

bool WindowSizeFits(int width, int height, const MonitorInfo* monitor) {
  return !monitor || (width * monitor->scale < monitor->width && height * monitor->scale < monitor->height);
}

// Moves Window size to the new aspect ratio's default, unless the current size already belongs to it.
void SelectWindowSizeForAspect(trg::SettingsStore& settings, const std::vector<MonitorInfo>& monitors) {
  const AspectRatio aspect = SelectedAspectRatio(settings);
  const int width = settings.GetInt("window_width", 0);
  const int height = settings.GetInt("window_height", 0);
  for (const WindowSize& size : kWindowSizes) {
    if (size.aspect == aspect && size.width == width && size.height == height) {
      return;
    }
  }
  const AspectRatioInfo& info = InfoFor(aspect);
  const MonitorInfo* monitor = SelectedMonitor(settings, monitors);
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
    settings.SetInt("window_width", chosen->width);
    settings.SetInt("window_height", chosen->height);
  }
}

// window_width/height are logical pixels; display scaling enlarges them.
void WindowSizeCombo(trg::SettingsStore& settings, const std::vector<MonitorInfo>& monitors) {
  const int width = settings.GetInt("window_width", 0);
  const int height = settings.GetInt("window_height", 0);
  const AspectRatio aspect = SelectedAspectRatio(settings);
  const MonitorInfo* monitor = SelectedMonitor(settings, monitors);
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
        settings.SetInt("window_width", size.width);
        settings.SetInt("window_height", size.height);
      }
    }
    ImGui::EndCombo();
  }
}

void MonitorCombo(trg::SettingsStore& settings, const std::vector<MonitorInfo>& monitors) {
  const int current = settings.GetInt("monitor", 0);
  auto label = [&monitors](int index) {
    if (index <= 0) {
      return std::string(Tr("Default"));
    }
    if (index > int(monitors.size())) {
      return Tr("Display ") + std::to_string(index) + Tr(" (not connected)");
    }
    const MonitorInfo& m = monitors[size_t(index - 1)];
    return Tr("Display ") + std::to_string(index) + (m.primary ? Tr(" (primary)") : "") + "   " + Size(m.width, m.height);
  };
  if (ImGui::BeginCombo("##monitor", label(current).c_str())) {
    for (int i = 1; i <= int(monitors.size()); ++i) {
      if (ImGui::Selectable(label(i).c_str(), i == current) && i != current) {
        settings.SetInt("monitor", i);
      }
    }
    ImGui::EndCombo();
  }
}

void AspectRatioRow(trg::Ui& ui, const std::vector<MonitorInfo>& monitors) {
  const std::vector<trg::Option> aspect_ratios = AspectRatioOptions();
  if (aspect_ratios.size() == 1) {
    ui.Info("Aspect Ratio", "16:9. True Ultrawide is not available yet.");
  } else if (ui.Combo("Aspect Ratio", "Sets the game's target rendering format and the Window size choices.",
                      "iron_man_2_aspect_ratio", "16:9", aspect_ratios)) {
    SelectWindowSizeForAspect(ui.settings(), monitors);
  }
}

void RenderResolutionRow(trg::Ui& ui, const std::vector<GraphicsAdapter>& adapters) {
  const auto card = ResolveGraphicsAdapter(ui.settings().Get(kGraphicsAdapterSetting), adapters);
  const int max_scale = card ? card->adapter.max_resolution_scale : kMaxResolutionScale;
  if (ui.settings().GetInt("resolution_scale", 1) > max_scale) {
    ui.settings().SetInt("resolution_scale", max_scale);
    ui.SetStatus("Render resolution lowered to what this graphics card supports.");
  }
  ui.Combo("Render resolution",
           "Draws the game at a multiple of its own picture, then scales it to the window. Higher is sharper and "
           "costs more GPU time. Window size is separate.",
           "resolution_scale", "1", RenderResolutionOptions(max_scale));
}

void GraphicsCardRow(trg::Ui& ui, const std::vector<GraphicsAdapter>& adapters, bool detecting) {
  if (detecting && adapters.empty()) {
    ui.Info("Graphics card", "Detecting graphics cards...");
    return;
  }
  const auto choice = ResolveGraphicsAdapter(ui.settings().Get(kGraphicsAdapterSetting), adapters);
  if (!choice) {
    ui.Info("Graphics card", "No compatible graphics card was found.");
    return;
  }
  ui.Row("Graphics card", choice->saved_missing
                              ? "The saved graphics card is not available, so this one is used until it returns."
                              : "Selects which GPU renders the game and restarts the game window.");
  const std::string selected = GraphicsAdapterKey(choice->adapter, adapters);
  if (ImGui::BeginCombo("##graphics_card", GraphicsAdapterLabel(choice->adapter, adapters).c_str())) {
    for (const auto& [key, label] : GraphicsAdapterOptions(adapters)) {
      if (ImGui::Selectable(label.c_str(), key == selected)) {
        ui.settings().Set(kGraphicsAdapterSetting, key);
      }
    }
    ImGui::EndCombo();
  }
}

std::string RuntimeText(const std::string& fingerprint) {
  if (fingerprint.size() != 64) {
    return std::string(Tr("Unavailable"));
  }
  return std::string(Tr("Patched ReXGlue runtime")) + " " + fingerprint.substr(0, 12);
}

void OpenLogsFolder(const std::filesystem::path& logs_dir) {
  std::error_code ec;
  std::filesystem::path folder = logs_dir;
  std::filesystem::create_directories(folder, ec);
  if (!std::filesystem::is_directory(folder, ec)) {
    REXLOG_WARN("Could not create the logs folder: {}", ec.message());
    folder = folder.parent_path();
  }
  trg::OpenInFileManager(Utf8(folder));
}

void KeyboardRow(trg::Ui& ui, const KeyboardAction& action) {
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

void DrawInstallFailure(trg::Ui& ui, const std::string& title, const std::string& text, const std::string& identity) {
  ui.Spacer(4);
  ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().warn_dot);
  ImGui::TextUnformatted(Tr(title).c_str());
  ImGui::PopStyleColor();
  ui.Help(Tr(text).c_str());
  if (!identity.empty()) {
    ui.Help(identity.c_str());
  }
  ui.Spacer(4);
}

void DrawGameFilesStatus(trg::Ui& ui, const PlayPageInfo& info, const trg::Task& install) {
  if (install.running()) {
    ui.StatusCard(trg::Status::kBusy, "Installing game files", nullptr, std::max(0.0f, install.fraction()));
    return;
  }
  switch (info.files) {
    case GameFiles::kReady:
      ui.StatusCard(trg::Status::kReady, info.can_start ? "Ready to play" : "Game files verified",
                    Utf8(info.game_dir).c_str());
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

void DrawAchievementSummary(trg::Ui& ui, const AchievementSummary& summary) {
  ImGui::PushFont(ui.fonts().semibold, 0.0f);
  ImGui::Text(Tr("%d / %d unlocked"), summary.unlocked, summary.total);
  ImGui::SameLine();
  ImGui::TextColored(ui.theme().accent, "%dG / %dG", summary.earned_gamerscore, summary.total_gamerscore);
  ImGui::SameLine();
  ImGui::TextDisabled("%d%%", UnlockPercent(summary));
  ImGui::PopFont();
  const float fraction = summary.total > 0 ? float(summary.unlocked) / float(summary.total) : 0.0f;
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ui.theme().accent);
  ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 6.0f * ui.scale()), "");
  ImGui::PopStyleColor();
  ui.Spacer(8);
}

}  // namespace

PlayPageAction DrawPlayPage(trg::Ui& ui, const PlayPageInfo& info, trg::Task& install) {
  PlayPageAction action = PlayPageAction::kNone;
  DrawGameFilesStatus(ui, info, install);
  if (!info.failure_title.empty()) {
    DrawInstallFailure(ui, info.failure_title, info.failure_text, info.failure_identity);
  }
  if (info.game_dir.empty()) {
    ui.Help("No game folder was given: start the game with --game_data_root.");
  } else {
    ui.Row("Game files",
           "No game files are included with this port: the installer copies them (about 6 GB) from your own "
           "Iron Man 2 disc image or from a folder with the disc's contents. You can also drop one on this window.");
    if (!ui.TaskProgress(install)) {
      const bool installed = info.files == GameFiles::kReady;
      if (installed ? ImGui::Button(Tr("Reinstall from ISO..."), ImVec2(-FLT_MIN, 0))
                    : ui.AccentButton("Install from ISO...")) {
        action = PlayPageAction::kInstallImage;
      }
      if (ImGui::Button(Tr("Use extracted folder..."), ImVec2(-FLT_MIN, 0))) {
        action = PlayPageAction::kUseFolder;
      }
    }
  }
  ui.Info("Supported version", "Xbox 360 disc, Title ID 53450836, Media ID 2DF670B9, version 0.0.0.1");
  ui.LauncherVisibilityRow("iron_man_2_launcher");
  ui.EndRows();
  return action;
}

void DrawAchievementsPage(trg::Ui& ui, bool installed, const std::vector<AchievementEntry>* entries,
                          const AchievementIcon& icon) {
  if (!installed) {
    ui.Paragraph("Install the game to see its achievements.");
    return;
  }
  if (!entries) {
    ui.Paragraph("The achievements could not be read from the game files.");
    return;
  }
  DrawAchievementSummary(ui, Summarize(*entries));
  std::vector<trg::AchievementCard> cards;
  for (const AchievementEntry& entry : *entries) {
    trg::AchievementCard card;
    card.icon = icon(entry.info);
    card.title = entry.info.label;
    card.description = IsSecretLocked(entry) && entry.info.unachieved_description.empty()
                           ? std::string(Tr(kSecretAchievementText))
                           : EntryDescription(entry);
    card.points = static_cast<int>(entry.info.gamerscore);
    card.unlocked = entry.unlocked;
    cards.push_back(std::move(card));
  }
  ui.AchievementGrid(cards, 1);
}

void ForwardShiftModifier(ImGuiIO& io) {
  io.AddKeyEvent(ImGuiMod_Shift, ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift));
}

void ConfigureLauncherFooter(trg::LauncherConfig& config) {
  config.save_on_play = false;
  config.note = "Play applies the changes. Save keeps them without starting.";
  config.hints = "Enter  Play     Alt+F4  Quit     Ctrl+S  Save";
}

trg::PlayCheck PlayCheckFor(PlayBlock block) {
  switch (block) {
    case PlayBlock::kInstalling:
      return {false, "Wait for the install to finish.", 0};
    case PlayBlock::kFilesNotReady:
      return {false, "The game files are not ready: see the Play page.", 0};
    case PlayBlock::kNoRuntime:
      return {false, "The native game runtime is unavailable.", 0};
    case PlayBlock::kDetectingGraphics:
      return {false, "Detecting graphics cards...", 0};
    case PlayBlock::kNone:
      break;
  }
  return {};
}

void DrawDisplayPage(trg::Ui& ui, const std::vector<MonitorInfo>& monitors) {
  trg::SettingsStore& settings = ui.settings();
  ui.Row("Monitor", "The display the game opens on.");
  MonitorCombo(settings, monitors);
  ui.Row("Window size", "The game window's size in Windowed mode.");
  WindowSizeCombo(settings, monitors);
  ui.Toggle("Display mode",
            "How the game starts. Borderless Fullscreen fills the monitor. F11 switches while playing.", "fullscreen",
            false, "Windowed", "Borderless Fullscreen");
  AspectRatioRow(ui, monitors);
  ui.Row("Presentation", "How the picture fits a window or display of another shape. Letterbox keeps the game's "
                         "proportions with bars; Stretch fills the screen.");
  {
    const bool letterbox = settings.GetBool(kLetterboxSetting, true);
    if (int i = ui.Segmented("presentation", {"Letterbox", "Stretch"}, LetterboxSegment(letterbox)); i >= 0) {
      settings.SetBool(kLetterboxSetting, LetterboxFromSegment(i));
    }
  }
  ui.Row("VSync", "On prevents tearing. Off allows it, for the lowest latency and G-Sync/FreeSync.");
  {
    const bool tearing = settings.GetBool(kTearingSetting, true);
    if (int i = ui.Segmented("vsync", {"Off", "On"}, tearing ? 0 : 1); i >= 0) {
      for (std::string_view key : kVsyncOffSettings) {
        settings.SetBool(key, i == 0);
      }
    }
  }
  ui.Combo("Frame rate (experimental)",
           "30 is the game's own pacing. Higher targets are not yet validated in gameplay: the game scales its "
           "updates by the measured frame time, but some effects may still run faster or behave differently.",
           kFrameRateSetting.data(), std::to_string(kFrameRateOriginal).c_str(), FrameRateOptions());
}

namespace {

// The method the pending (unsaved) choice would run, so the rows follow the launcher's own selection.
UpscalerChoice PendingUpscaler(trg::Ui& ui) {
  return ResolveUpscaler(ui.settings().Get(kUpscalerSetting, "off"), RuntimeUpscalers());
}

void UpscalingRows(trg::Ui& ui) {
  const UpscalerMask available = RuntimeUpscalers();
  if (available == UpscalerBit(Upscaler::kOff)) {
    ui.Info("Upscaling", "Not available in this runtime");
    return;
  }
  std::vector<trg::Option> options;
  for (const UpscalerInfo& info : kUpscalers) {
    if (available & UpscalerBit(info.upscaler)) {
      options.push_back({info.key, info.label});
    }
  }
  ui.Choice("Upscaling",
            "Scales the finished picture to your window using the current frame only. Off keeps the picture as it is "
            "today. It is separate from Render resolution (how large the game draws) and Internal render resolution "
            "(a smaller draw size): an upscaler works on the render resolution, so the internal reduction is not used "
            "while it is on. Takes effect after the game restarts.",
            kUpscalerSetting, "off", options);
  const UpscalerChoice choice = PendingUpscaler(ui);
  switch (choice.fallback) {
    case UpscalerFallback::kUnavailable:
      ui.Info("Upscaling in use", "Off: the saved method is not available on this graphics API");
      break;
    case UpscalerFallback::kTemporalNotSupported:
      ui.Info("Upscaling in use", "Off: DLSS and FSR 3 are not supported");
      break;
    case UpscalerFallback::kUnrecognizedValue:
      ui.Info("Upscaling in use", "Off: the saved method is not recognized");
      break;
    default:
      break;
  }
  if (choice.effective == Upscaler::kOff) {
    return;
  }
  ui.Row("Sharpness",
         "How much the upscaler sharpens the image. Higher is crisper and can show halos. The method's own default is "
         "used until you move the slider.");
  int sharpness = SharpnessPercentFor(choice.effective, ParseSharpness(ui.settings().Get(kUpscalerSharpnessSetting, "-1")));
  ImGui::PushID(kUpscalerSharpnessSetting);
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (ImGui::SliderInt("##slider", &sharpness, 0, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) {
    ui.settings().SetInt(kUpscalerSharpnessSetting, sharpness);
  }
  ImGui::PopID();
}

}  // namespace

void DrawGraphicsPage(trg::Ui& ui, const std::vector<GraphicsAdapter>& adapters, bool detecting) {
  GraphicsCardRow(ui, adapters, detecting);
  ui.Info("Renderer", GraphicsBackendName());
  RenderResolutionRow(ui, adapters);
  if (PendingUpscaler(ui).effective == Upscaler::kOff) {
    ui.Combo("Internal render resolution",
             "Renders the game internally at a lower resolution, then scales it to the selected render resolution. "
             "Lower values improve GPU performance but reduce image sharpness.",
             kInternalRenderScaleSetting, "100",
             {{"100", "100% Native"}, {"75", "75% Performance"}, {"50", "50% Low-end"}});
  } else {
    ui.Info("Internal render resolution", "Not used while Upscaling is on");
  }
  UpscalingRows(ui);
  ui.Choice("Anti-aliasing", "Smooths jagged edges after the frame is drawn. Extreme is softer but cleaner.",
            "swap_post_effect", "none", {{"none", "Off"}, {"fxaa", "FXAA"}, {"fxaa_extreme", "FXAA Extreme"}});
  if (rex::cvar::GetFlagInfo("native_2x_msaa")) {
    if (!detecting && !HostRenderTargetsUsed(ActiveRenderTargetPath(adapters))) {
      ui.Info("Multisampling", "Fixed: the pixel shader render target path sets the samples");
    } else {
      ui.Toggle("Multisampling", "Lets the renderer use native 2\xC3\x97 MSAA where supported.",
                "native_2x_msaa", true, "4\xC3\x97 MSAA (Compatibility)", "2\xC3\x97 MSAA");
    }
  }
  ui.Info("HDR", "Off: the game draws in SDR and no HDR output is available");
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

void DrawGameplayPage(trg::Ui& ui) {
  ui.Combo("Launcher language", nullptr, kUiLanguageSetting, kLanguageDefault,
           {{"en", "English"}, {kPortugueseBrazilKey, "Portugu\xC3\xAAs Brasil"}});
  ui.Combo("Language", kLanguageHelp, kLanguageSetting, kLanguageDefault, LanguageOptions());
  ui.Toggle("Skip intro",
            "Skips the logo videos shown while the game starts. Story and gameplay videos still play.",
            kSkipIntroSetting.data(), false, "Off", "On");
  ui.Toggle("Frame rate in title",
            "Shows the game's frame rate in the window title.",
            "iron_man_2_show_fps", true, "Off", "On");
  ui.Toggle("Render resolution in title", "Shows the game's render resolution in the window title.",
            "iron_man_2_show_render_resolution", false, "Off", "On");
  ui.Toggle("Frame counter", "Shows the game's frame rate in the corner. F2 toggles it while playing.",
            "iron_man_2_show_frame_counter", false, "Hidden", "Shown");
  ui.Toggle("Achievement notifications",
            "Shows a notice when an achievement unlocks. F7 opens the achievements list while playing.",
            "iron_man_2_achievement_notifications", true, "Off", "On");
}

void DrawControlsPage(trg::Ui& ui) {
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

void DrawAboutPage(trg::Ui& ui, const AboutPageInfo& info) {
  trg::SettingsStore& settings = ui.settings();
  ui.SponsorCard(
      "This open source PC port is maintained and developed in my free time. If you enjoy the project and would "
      "like to support its continued development, you can sponsor my work on GitHub.",
      "Support is completely optional and helps support ongoing improvements and future projects.");
  ui.Paragraph("Iron Man 2 for Xbox 360. The launcher uses the game files from your original disc.");
  ui.Spacer(4);
  if (!info.game_dir.empty()) {
    ui.FolderRow("Game files", "Where the game data is read from.", "Open game folder", Utf8(info.game_dir));
  }
  ui.FolderRow("Saves and settings", info.user_folder_help, "Open user folder", Utf8(info.user_dir));
  if (ui.ButtonRow("Settings file", "Your launcher choices, as plain text. Loaded after iron_man_2.toml.",
                   "Show settings file") &&
      ui.launcher().Save()) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(info.settings_file, ec);
    trg::OpenInFileManager(Utf8(exists ? info.settings_file : info.user_dir));
  }
  ui.ResetAllRow();
  ui.Heading("Diagnostics");
  if (ui.Toggle("Detailed logging",
                "On keeps the full log. Off keeps startup, warnings and errors. Crash reports are always kept.",
                "detailed_logging", true)) {
    rex::cvar::SetFlagByName("detailed_logging", settings.Get("detailed_logging", "true"));
    ApplyDetailedLogging();
  }
  if (ui.ButtonRow("Logs folder", "Open the folder containing session and crash logs", "Open logs folder")) {
    OpenLogsFolder(info.logs_dir);
  }
  ui.InfoGrid({{"Port version", PortVersion()},
               {"Game", "Xbox 360 \xC2\xB7 0.0.0.1"},
               {"Renderer", GraphicsBackendName()},
               {"Platform", kPlatformName}});
  ui.Info("Supported disc", "Title ID 53450836, Media ID 2DF670B9");
  ui.Info("Libraries",
          ("ReXGlue SDK " REXGLUE_VERSION_STRING "   \xC2\xB7   TRG Launcher " IM2_TRG_VERSION
           "   \xC2\xB7   Dear ImGui " IMGUI_VERSION));
  ui.Info("Runtime", RuntimeText(info.runtime_fingerprint).c_str());
  ui.Info("License", "GNU GPL version 2. Component licenses and credits are listed in the repository.");
  ui.Link(DisplayUrl(kRepositoryUrl).c_str(), kRepositoryUrl);
  ui.Link(DisplayUrl(kAuthorUrl).c_str(), kAuthorUrl);
}

}  // namespace iron_man_2
