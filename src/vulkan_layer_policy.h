#pragma once

#include <algorithm>
#include <cctype>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iron_man_2 {

// Capture and diagnostic Vulkan layers are not loaded during a normal run, whatever the environment of the shell that
// started the game enables. Other layers (Steam overlay, Gamescope, Mesa, MangoHud) are left alone, and so are the
// layer search paths. Only this process's environment is changed.
namespace vulkan_layers {

inline constexpr char kAllowDiagnosticLayers[] = "IM2_ALLOW_VULKAN_DIAGNOSTIC_LAYERS";
inline constexpr char kRenderDocCapture[] = "ENABLE_VULKAN_RENDERDOC_CAPTURE";
inline constexpr char kInstanceLayers[] = "VK_INSTANCE_LAYERS";
inline constexpr char kLoaderLayersEnable[] = "VK_LOADER_LAYERS_ENABLE";
inline constexpr char kLoaderLayersDisable[] = "VK_LOADER_LAYERS_DISABLE";

enum class LayerKind { kOther, kRenderDoc, kDiagnostic };

struct EnvironmentChange {
  std::string name;
  std::optional<std::string> value;  // nullopt removes the variable
  bool operator==(const EnvironmentChange&) const = default;
};

using EnvironmentReader = std::function<std::optional<std::string>(const std::string&)>;

inline std::string Lowercase(std::string_view text) {
  std::string lowered(text);
  std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lowered;
}

inline LayerKind ClassifyLayer(std::string_view name) {
  const std::string lowered = Lowercase(name);
  if (lowered.find("renderdoc") != std::string::npos) {
    return LayerKind::kRenderDoc;
  }
  if (lowered.find("validation") != std::string::npos || lowered.starts_with("vk_layer_lunarg_") ||
      lowered.starts_with("vk_layer_google_")) {
    return LayerKind::kDiagnostic;
  }
  return LayerKind::kOther;
}

inline std::vector<std::string> SplitList(std::string_view text, char separator) {
  std::vector<std::string> entries;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t end = std::min(text.find(separator, start), text.size());
    if (end > start) {
      entries.emplace_back(text.substr(start, end - start));
    }
    start = end + 1;
  }
  return entries;
}

inline std::string JoinList(const std::vector<std::string>& entries, char separator) {
  std::string joined;
  for (const std::string& entry : entries) {
    if (!joined.empty()) {
      joined += separator;
    }
    joined += entry;
  }
  return joined;
}

inline bool IsAllowedByDeveloper(const EnvironmentReader& read) {
  const std::optional<std::string> value = read(kAllowDiagnosticLayers);
  return value && !value->empty() && *value != "0";
}

// A capture the developer started (RenderDoc already loaded into the process) is kept; the same layer enabled only by
// a leftover variable is not.
inline bool IsDenied(std::string_view layer, bool renderdoc_loaded) {
  switch (ClassifyLayer(layer)) {
    case LayerKind::kRenderDoc:
      return !renderdoc_loaded;
    case LayerKind::kDiagnostic:
      return true;
    case LayerKind::kOther:
      break;
  }
  return false;
}

inline std::vector<EnvironmentChange> PlanLayerEnvironment(const EnvironmentReader& read, bool renderdoc_loaded) {
  std::vector<EnvironmentChange> changes;
  if (IsAllowedByDeveloper(read)) {
    return changes;
  }
  if (read(kRenderDocCapture) && !renderdoc_loaded) {
    changes.push_back({kRenderDocCapture, std::nullopt});
  }
  for (const auto& [name, separator] : {std::pair<const char*, char>{kInstanceLayers, ':'},
                                        std::pair<const char*, char>{kLoaderLayersEnable, ','}}) {
    const std::optional<std::string> value = read(name);
    if (!value) {
      continue;
    }
    const std::vector<std::string> entries = SplitList(*value, separator);
    std::vector<std::string> kept;
    for (const std::string& entry : entries) {
      if (!IsDenied(entry, renderdoc_loaded)) {
        kept.push_back(entry);
      }
    }
    if (kept.size() != entries.size()) {
      changes.push_back({name, kept.empty() ? std::nullopt : std::optional<std::string>(JoinList(kept, separator))});
    }
  }
  // The loader's own filter: it wins over every enable, names no other layer and is ignored by loaders without it.
  std::vector<std::string> disabled = SplitList(read(kLoaderLayersDisable).value_or(""), ',');
  const size_t before = disabled.size();
  std::vector<std::string> denied = {"VK_LAYER_KHRONOS_validation", "VK_LAYER_LUNARG_*", "VK_LAYER_GOOGLE_*"};
  if (!renderdoc_loaded) {
    denied.push_back("VK_LAYER_RENDERDOC_Capture");
  }
  for (const std::string& name : denied) {
    if (std::find(disabled.begin(), disabled.end(), name) == disabled.end()) {
      disabled.push_back(name);
    }
  }
  if (disabled.size() != before) {
    changes.push_back({kLoaderLayersDisable, JoinList(disabled, ',')});
  }
  return changes;
}

inline std::string DescribeChanges(const std::vector<EnvironmentChange>& changes) {
  std::string text;
  for (const EnvironmentChange& change : changes) {
    text += text.empty() ? "" : "; ";
    text += change.value ? change.name + "=" + *change.value : "unset " + change.name;
  }
  return text;
}

}  // namespace vulkan_layers

// Plans and applies the layer policy to this process before the Vulkan loader is first used; returns what was changed.
std::string ApplyVulkanLayerPolicy();

}  // namespace iron_man_2
