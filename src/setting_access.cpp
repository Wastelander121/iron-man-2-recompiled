#include "setting_access.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>

#include <rex/result.h>

namespace iron_man_2 {
namespace {

constexpr auto kAliases = std::to_array<SettingAlias>({
    // The port's own settings.
    {"iron_man_2_launcher", "iron_man_2.launcher"},
    {"iron_man_2_skip_launcher", "iron_man_2.skip_launcher"},
    {"iron_man_2_skip_intro", "iron_man_2.skip_intro"},
    {"iron_man_2_show_fps", "iron_man_2.show_fps"},
    {"iron_man_2_show_render_resolution", "iron_man_2.show_render_resolution"},
    {"iron_man_2_show_frame_counter", "iron_man_2.show_frame_counter"},
    {"iron_man_2_achievement_notifications", "iron_man_2.achievement_notifications"},
    {"iron_man_2_aspect_ratio", "iron_man_2.aspect_ratio"},
    {"iron_man_2_language", "iron_man_2.language"},
    {"iron_man_2_ui_language", "iron_man_2.ui_language"},
    {"iron_man_2_graphics_adapter", "iron_man_2.graphics_adapter"},
    {"iron_man_2_upscaler", "iron_man_2.upscaler"},
    {"iron_man_2_upscaler_sharpness", "iron_man_2.upscaler_sharpness"},
    {"iron_man_2_launcher_x", "iron_man_2.launcher_x"},
    {"iron_man_2_launcher_y", "iron_man_2.launcher_y"},
    {"iron_man_2_launcher_width", "iron_man_2.launcher_width"},
    {"iron_man_2_launcher_height", "iron_man_2.launcher_height"},
    {"iron_man_2_launcher_maximized", "iron_man_2.launcher_maximized"},
    {"iron_man_2_launcher_fullscreen", "iron_man_2.launcher_fullscreen"},
    {"iron_man_2_window_size_units", "iron_man_2.window_size_units"},
    {"iron_man_2_relaunch_attempt", "iron_man_2.relaunch_attempt"},
    {"iron_man_2_button_prompts", "iron_man_2.button_prompts"},
    {"iron_man_2_frame_rate", "iron_man_2.frame_rate"},
    {"iron_man_2_ultrawide_diagnostics", "iron_man_2.ultrawide_diagnostics"},
    {"iron_man_2_discard_normal_logs", "iron_man_2.discard_normal_logs"},
    {"detailed_logging", "iron_man_2.detailed_logging"},
    {"resolution_scale", "iron_man_2.resolution_scale"},

    // Window, video mode and presentation. The SDK carries some of these names; the port needs them to look settings up
    // by the name its launcher uses and to rewrite its files.
    {"fullscreen", "ui.fullscreen"},
    {"window_width", "ui.window_width"},
    {"window_height", "ui.window_height"},
    {"monitor", "ui.monitor"},
    {"video_mode_width", "ui.video_mode_width"},
    {"video_mode_height", "ui.video_mode_height"},
    {"mnk_mode", "hid.mnk_mode"},
    {"mnk_mouse", "hid.mnk_mouse"},
    {"mnk_sensitivity", "hid.mnk_sensitivity"},
    {"mnk_passthrough", "hid.mnk_passthrough"},
    {"vsync", "gpu.vsync"},
    {"anisotropic_override", "gpu.anisotropic_override"},
    {"present_letterbox", "gpu.xenos.present_letterbox"},
    {"swap_post_effect", "gpu.xenos.swap_post_effect"},
    {"native_2x_msaa", "gpu.xenos.native_2x_msaa"},
    {"internal_render_scale", "gpu.xenos.internal_render_scale"},
    {"draw_resolution_scale_x", "gpu.resolution_scale_x"},
    {"draw_resolution_scale_y", "gpu.resolution_scale_y"},
    {"present_safe_area_x", "gpu.xenos.present_safe_area_x"},
    {"present_safe_area_y", "gpu.xenos.present_safe_area_y"},
    {"present_effect", "gpu.xenos.present_effect"},
    {"present_cas_additional_sharpness", "gpu.xenos.present_cas_additional_sharpness"},
    {"present_fsr_max_upsampling_passes", "gpu.xenos.present_fsr_max_upsampling_passes"},
    {"present_fsr_sharpness_reduction", "gpu.xenos.present_fsr_sharpness_reduction"},
    {"present_nis_sharpness", "gpu.xenos.present_nis_sharpness"},

    // Graphics backends and the port's renderer patches.
    {"gpu", "gpu.driver"},
    {"d3d12_adapter", "gpu.d3d12.adapter"},
    {"vulkan_device", "gpu.vulkan.device"},
    {"render_target_path_d3d12", "gpu.d3d12.render_target_path"},
    {"render_target_path_vulkan", "gpu.vulkan.render_target_path"},
    {"d3d12_allow_variable_refresh_rate_and_tearing", "gpu.d3d12.allow_tearing"},
    {"vulkan_allow_present_mode_immediate", "gpu.vulkan.allow_present_mode_immediate"},
    {"vulkan_allow_present_mode_mailbox", "gpu.vulkan.allow_present_mode_mailbox"},
    {"vulkan_allow_present_mode_fifo_relaxed", "gpu.vulkan.allow_present_mode_fifo_relaxed"},
    {"im2_d3d12_transfer_short_circuit", "gpu.d3d12.transfer_short_circuit"},
    {"im2_d3d12_sampler_memo", "gpu.d3d12.sampler_memo"},
    {"gpu_draw_state_memo", "gpu.xenos.gpu_draw_state_memo"},
    {"gpu_skip_unchanged_constant_writes", "gpu.xenos.gpu_skip_unchanged_constant_writes"},
    {"render_target_diagnostics", "gpu.xenos.render_target_diagnostics"},
    {"vulkan_2_10_10_10_exact", "gpu.vulkan.exact_2_10_10_10"},
    {"half_pixel_offset", "gpu.xenos.half_pixel_offset"},
    {"resolve_resolution_scale_fill_half_pixel_offset", "gpu.xenos.resolve_resolution_scale_fill_half_pixel_offset"},
    {"clear_memory_page_state", "gpu.xenos.clear_memory_page_state"},

    // Logging, paths and players. The SDK ignores its retired path and language names (retired_settings.h rewrites
    // them in the stored files).
    {"xex_patch", "runtime.xex_patch"},
    {"log_level", "log.level"},
    {"log_file", "log.file_name"},
    {"local_player_1_name", "kernel.local_player_1_name"},
    {"local_player_2_name", "kernel.local_player_2_name"},
    {"local_player_3_name", "kernel.local_player_3_name"},
    {"local_player_4_name", "kernel.local_player_4_name"},

    // Audio and input.
    {"apu", "apu.driver"},
    {"apu_max_queued_frames", "apu.max_queued_frames"},

    // Removed by v0.12: gpu.driver picks the one Xenos driver. Old files that still name it load and ignore it.
    {"gpu_plugin", ""},
});

bool IsKeybind(std::string_view key) { return key.starts_with("keybind_"); }

std::string KeybindName(std::string_view key) { return "hid." + std::string(key); }

}  // namespace

std::span<const SettingAlias> SettingAliases() { return kAliases; }

std::string_view CanonicalSettingName(std::string_view key) {
  const auto found = std::ranges::find(kAliases, key, &SettingAlias::legacy);
  return found == kAliases.end() ? key : found->name;
}

void RegisterSettingAliases(rex::SettingsRegistry& registry) {
  for (const SettingAlias& alias : kAliases) {
    if (!registry.IsAlias(alias.legacy)) {
      registry.AddAlias(alias.legacy, alias.name);
    }
  }
}

std::optional<std::string> RenamedSetting(std::string_view key) {
  if (IsKeybind(key)) {
    return KeybindName(key);
  }
  const auto found = std::ranges::find(kAliases, key, &SettingAlias::legacy);
  if (found != kAliases.end()) {
    return std::string(found->name);
  }
  return std::nullopt;
}

rex::SettingBase* FindSetting(std::string_view key) {
  std::string keybind;
  std::string_view name = CanonicalSettingName(key);
  if (name == key && IsKeybind(key)) {
    keybind = KeybindName(key);
    name = keybind;
  }
  if (name.empty()) {
    return nullptr;
  }
  const auto found = rex::GetSettingsRegistry().Find(name);
  return found ? *found : nullptr;
}

bool SettingInfoFor(std::string_view key, SettingInfo& info) {
  const rex::SettingBase* setting = FindSetting(key);
  if (!setting) {
    return false;
  }
  info.default_text = setting->GetDefaultText();
  info.allowed = setting->GetConstraints().allowed;
  info.text = setting->GetType() == rex::SettingType::kString || setting->GetType() == rex::SettingType::kPath;
  return true;
}

std::string SettingText(std::string_view key) {
  const rex::SettingBase* setting = FindSetting(key);
  return setting ? setting->GetText() : std::string();
}

bool SettingBool(std::string_view key) { return SettingText(key) == "true"; }

int SettingInt(std::string_view key, int fallback) {
  const std::string text = SettingText(key);
  return text.empty() ? fallback : std::atoi(text.c_str());
}

bool SettingIsSet(std::string_view key) {
  const rex::SettingBase* setting = FindSetting(key);
  return setting && setting->GetLayer() != rex::SettingLayer::kDefault;
}

bool SetSettingText(std::string_view key, std::string_view text, rex::SettingLayer layer) {
  rex::SettingBase* setting = FindSetting(key);
  return setting && setting->SetText(layer, text).has_value();
}

bool QueueSettingText(std::string_view key, std::string_view text, rex::SettingLayer layer) {
  std::string keybind;
  std::string_view name = CanonicalSettingName(key);
  if (name == key && IsKeybind(key)) {
    keybind = KeybindName(key);
    name = keybind;
  }
  if (name.empty()) {
    return false;
  }
  return rex::GetSettingsRegistry().SetText(layer, name, text).has_value();
}

bool ResetSetting(std::string_view key) {
  rex::SettingBase* setting = FindSetting(key);
  return setting && setting->Reset().has_value();
}

}  // namespace iron_man_2
