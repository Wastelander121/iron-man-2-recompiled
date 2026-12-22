#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <string_view>

#include <rex/settings_registry.h>

#include "app_settings.h"
#if __has_include(<trg/settings.h>)
#include "keybinds.h"
#define IM2_SDK_STAND_IN 1
#endif
#include "setting_access.h"

namespace im2_test {

#ifdef IM2_SDK_STAND_IN
// The SDK settings the port reads and writes, as the SDK modules register them when they load. A headless test does
// not load them; the types, ranges and defaults mirror the v0.13.1 headers.
class SdkStandIn {
 public:
  SdkStandIn()
      : keys_("hid"),
        sdl_("hid.sdl"),
        input_("hid"),
        ui_("ui"),
        gpu_("gpu"),
        xenos_("gpu.xenos"),
        d3d12_("gpu.d3d12"),
        vulkan_("gpu.vulkan"),
        kernel_("kernel"),
        mappings_(&sdl_, "mappings_file", std::filesystem::path(), "Mappings file"),
        mnk_mode_(&input_, "mnk_mode", false, "Keyboard and mouse act as a pad"),
        mnk_mouse_(&input_, "mnk_mouse", false, "The mouse moves the right stick"),
        mnk_sensitivity_(&input_, "mnk_sensitivity", 1.0, "Mouse to stick sensitivity", rex::Range{0.01, 100.0}),
        mnk_passthrough_(&input_, "mnk_passthrough", false, "Keys reach the title as keystrokes"),
        fullscreen_(&ui_, "fullscreen", true, "Fullscreen"),
        window_width_(&ui_, "window_width", 0, "Window width", rex::Range{0, 16384}),
        window_height_(&ui_, "window_height", 0, "Window height", rex::Range{0, 16384}),
        monitor_(&ui_, "monitor", 0, "Display to open on", rex::Range{0, 16}),
        video_mode_width_(&ui_, "video_mode_width", 1280, "Video mode width", rex::Range{640, 4095}),
        video_mode_height_(&ui_, "video_mode_height", 720, "Video mode height", rex::Range{480, 4095}),
        vsync_(&gpu_, "vsync", true, "Wait for vertical blank"),
        scale_x_(&gpu_, "resolution_scale_x", 1, "Draw resolution scale X", rex::Range{1, 8}),
        scale_y_(&gpu_, "resolution_scale_y", 1, "Draw resolution scale Y", rex::Range{1, 8}),
        letterbox_(&xenos_, "present_letterbox", true, "Keep the title's aspect ratio"),
        safe_x_(&xenos_, "present_safe_area_x", 90, "Horizontal safe area", rex::Range{50, 100}),
        safe_y_(&xenos_, "present_safe_area_y", 90, "Vertical safe area", rex::Range{50, 100}),
        internal_scale_(&xenos_, "internal_render_scale", 100, "Internal render scale", rex::Range{50, 100}),
        allow_tearing_(&d3d12_, "allow_tearing", true, "Allow tearing"),
        allow_immediate_(&vulkan_, "allow_present_mode_immediate", true, "Allow immediate"),
        allow_mailbox_(&vulkan_, "allow_present_mode_mailbox", true, "Allow mailbox"),
        allow_relaxed_(&vulkan_, "allow_present_mode_fifo_relaxed", true, "Allow relaxed FIFO"),
        d3d12_adapter_(&d3d12_, "adapter", -1, "Adapter index", rex::Range{-2, 15}),
        vulkan_device_(&vulkan_, "device", -1, "Physical device index", rex::Range{-1, 15}),
        user_language_(&kernel_, "user_language", 1u, "XLanguage ID", rex::Range{0u, 14u}),
        anisotropic_(&gpu_, "anisotropic_override", 3, "Anisotropic filtering", rex::Range{-1, 5}),
        shadow_resolution_(&xenos_, "shadow_resolution", 1, "Shadow resolution", rex::Range{1, 4}),
        native_2x_msaa_(&xenos_, "native_2x_msaa", true, "Native 2x MSAA"),
        swap_post_effect_(&xenos_, "swap_post_effect", std::string("none"), "Swap post effect",
                          rex::Allowed("none", "fxaa", "fxaa_extreme")),
        d3d12_path_(&d3d12_, "render_target_path", std::string(), "Render target path", rex::Allowed("", "rtv", "rov")),
        vulkan_path_(&vulkan_, "render_target_path", std::string(), "Render target path",
                     rex::Allowed("", "fbo", "fsi")) {
    for (const iron_man_2::KeyboardAction& action : iron_man_2::kKeyboardActions) {
      bindings_.push_back(std::make_unique<rex::Setting<std::string>>(&keys_, action.key,
                                                                      std::string(action.default_binding), "Keys"));
    }
  }

  bool Register(rex::SettingsRegistry& registry) {
    for (rex::SettingOwner* owner :
         {static_cast<rex::SettingOwner*>(&keys_), static_cast<rex::SettingOwner*>(&sdl_),
          static_cast<rex::SettingOwner*>(&input_), static_cast<rex::SettingOwner*>(&ui_),
          static_cast<rex::SettingOwner*>(&gpu_), static_cast<rex::SettingOwner*>(&xenos_),
          static_cast<rex::SettingOwner*>(&d3d12_),
          static_cast<rex::SettingOwner*>(&vulkan_), static_cast<rex::SettingOwner*>(&kernel_)}) {
      if (!registry.Register(*owner).has_value()) {
        return false;
      }
    }
    return true;
  }

 private:
  class Owner final : public rex::SettingOwner {
   public:
    explicit Owner(std::string_view scope) : rex::SettingOwner(scope) {}
  };
  Owner keys_, sdl_, input_, ui_, gpu_, xenos_, d3d12_, vulkan_, kernel_;
  rex::Setting<std::filesystem::path> mappings_;
  rex::Setting<bool> mnk_mode_, mnk_mouse_;
  rex::Setting<double> mnk_sensitivity_;
  rex::Setting<bool> mnk_passthrough_, fullscreen_;
  rex::Setting<int> window_width_, window_height_, monitor_, video_mode_width_, video_mode_height_;
  rex::Setting<bool> vsync_;
  rex::Setting<int> scale_x_, scale_y_;
  rex::Setting<bool> letterbox_;
  rex::Setting<int> safe_x_, safe_y_, internal_scale_;
  rex::Setting<bool> allow_tearing_, allow_immediate_, allow_mailbox_, allow_relaxed_;
  rex::Setting<int> d3d12_adapter_, vulkan_device_;
  rex::Setting<unsigned> user_language_;
  rex::Setting<int> anisotropic_, shadow_resolution_;
  rex::Setting<bool> native_2x_msaa_;
  rex::Setting<std::string> swap_post_effect_;
  rex::Setting<std::string> d3d12_path_, vulkan_path_;
  std::vector<std::unique_ptr<rex::Setting<std::string>>> bindings_;
};
#endif

// The registry the app builds in OnConfigure: the port's settings and the stored-name aliases, headless.
inline void RegisterPortSettings() {
  static const bool registered = [] {
    rex::SettingsRegistry& registry = rex::GetSettingsRegistry();
    iron_man_2::RegisterSettingAliases(registry);
#ifdef IM2_SDK_STAND_IN
    static SdkStandIn hid;
    if (!hid.Register(registry)) {
      return false;
    }
#endif
    return registry.Register(iron_man_2::Settings()).has_value();
  }();
  (void)registered;
}

inline bool SetFlag(std::string_view name, std::string_view text) {
  RegisterPortSettings();
  return iron_man_2::SetSettingText(name, text);
}

inline std::string GetFlag(std::string_view name) {
  RegisterPortSettings();
  return iron_man_2::SettingText(name);
}

inline bool HasFlag(std::string_view name) {
  RegisterPortSettings();
  return iron_man_2::FindSetting(name) != nullptr;
}

inline bool LoadFile(const std::filesystem::path& file) {
  RegisterPortSettings();
  return rex::GetSettingsRegistry().Load(file).has_value();
}

inline void ResetFlag(std::string_view name) {
  RegisterPortSettings();
  (void)rex::GetSettingsRegistry().Reset(iron_man_2::CanonicalSettingName(name));
}

}  // namespace im2_test
