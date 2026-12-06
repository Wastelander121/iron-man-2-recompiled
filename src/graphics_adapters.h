#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "internal_render_scale.h"

namespace iron_man_2 {

// The ReXGlue cvar that picks the graphics device: d3d12_adapter on Windows, vulkan_device on Linux.
#if defined(_WIN32)
inline constexpr char kBackendAdapterCvar[] = "d3d12_adapter";
#else
inline constexpr char kBackendAdapterCvar[] = "vulkan_device";
#endif

// A graphics device the renderer can use (a DXGI adapter that can create a Direct3D 12 device, or a Vulkan hardware
// device). `index` is the one kBackendAdapterCvar takes.
struct GraphicsAdapter {
  int index;
  std::string name;
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  uint32_t subsystem_id = 0;  // DXGI only
  // What tells identical cards apart across restarts: "pci-bus.device.function" (Windows) or "uuid-..." (Linux
  // deviceUUID). Empty when the platform reports neither.
  std::string location;
  int max_resolution_scale = kMaxResolutionScale;
  // The card can emulate the EDRAM in pixel shaders: rasterizer-ordered views (Direct3D 12) or fragment shader
  // interlock (Vulkan).
  bool pixel_shader_edram = false;
};

// The hardware devices, each with the index ReXGlue counts it by; on Linux the best device (discrete before
// integrated) comes first.
std::vector<GraphicsAdapter> ListGraphicsAdapters();

// The cards GraphicsAdapters() found, waiting for a detection in progress or starting one.
std::vector<GraphicsAdapter> CachedGraphicsAdapters();

struct GraphicsAdapterDetails {
  int index = -1;
  std::string name;
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  bool known = false;
};

#if !defined(_WIN32)
// The same two lookups through another Vulkan loader library, so tests can stand in a driver.
std::vector<GraphicsAdapter> ListVulkanAdapters(const char* library);
GraphicsAdapterDetails EffectiveVulkanAdapter(const char* library, int configured_index);
#endif

// The device the renderer's selection will use for `configured_index` (-1 automatic; on Windows -2 is WARP).
// Mirrors the runtime's enumeration, so Automatic reports the GPU that is actually picked.
GraphicsAdapterDetails EffectiveGraphicsAdapter(int configured_index);

// The index an old iron_man_2_graphics_adapter value names; empty for anything else, such as the retired "auto".
inline std::optional<int> ParseGraphicsAdapter(std::string_view setting) {
  int index = 0;
  const char* end = setting.data() + setting.size();
  const auto [stop, error] = std::from_chars(setting.data(), end, index);
  if (setting.empty() || error != std::errc() || stop != end || index < 0) {
    return std::nullopt;
  }
  return index;
}

// The saved identity of a card, "vendor:device:subsystem:ordinal[@location]:name". Enumeration indices move when
// drivers or cards change; without a location the ordinal is all that separates identical cards.
struct GraphicsAdapterId {
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  uint32_t subsystem_id = 0;
  int ordinal = 0;
  std::string name;
  std::string location;
};

inline std::optional<GraphicsAdapterId> ParseGraphicsAdapterKey(std::string_view setting) {
  GraphicsAdapterId id;
  const auto take = [&setting](auto& value, int base) {
    const size_t colon = setting.find(':');
    if (colon == std::string_view::npos) {
      return false;
    }
    const char* end = setting.data() + colon;
    const auto [stop, error] = std::from_chars(setting.data(), end, value, base);
    const bool ok = colon > 0 && error == std::errc() && stop == end;
    setting.remove_prefix(colon + 1);
    return ok;
  };
  if (!take(id.vendor_id, 16) || !take(id.device_id, 16) || !take(id.subsystem_id, 16)) {
    return std::nullopt;
  }
  const std::string_view slot = setting.substr(0, setting.find(':'));
  if (const size_t at = slot.find('@'); at != std::string_view::npos) {
    id.location = std::string(slot.substr(at + 1));
    const char* end = slot.data() + at;
    const auto [stop, error] = std::from_chars(slot.data(), end, id.ordinal, 10);
    if (id.location.empty() || at == 0 || error != std::errc() || stop != end || slot.size() == setting.size()) {
      return std::nullopt;
    }
    setting.remove_prefix(slot.size() + 1);
  } else if (!take(id.ordinal, 10)) {
    return std::nullopt;
  }
  if (id.ordinal < 0 || setting.empty()) {
    return std::nullopt;
  }
  id.name = std::string(setting);
  return id;
}

inline bool IdenticalCards(const GraphicsAdapter& a, const GraphicsAdapter& b) {
  return a.vendor_id == b.vendor_id && a.device_id == b.device_id && a.subsystem_id == b.subsystem_id &&
         a.name == b.name;
}

inline int GraphicsAdapterOrdinal(const GraphicsAdapter& adapter, const std::vector<GraphicsAdapter>& adapters) {
  int ordinal = 0;
  for (const GraphicsAdapter& other : adapters) {
    ordinal += other.index < adapter.index && IdenticalCards(other, adapter);
  }
  return ordinal;
}

inline std::string GraphicsAdapterKey(const GraphicsAdapter& adapter, const std::vector<GraphicsAdapter>& adapters) {
  const auto hex = [](uint32_t value) {
    char text[9];
    const auto end = std::to_chars(text, text + sizeof(text), value, 16).ptr;
    return std::string(text, end);
  };
  std::string slot = std::to_string(GraphicsAdapterOrdinal(adapter, adapters));
  if (!adapter.location.empty()) {
    slot += "@" + adapter.location;
  }
  return hex(adapter.vendor_id) + ":" + hex(adapter.device_id) + ":" + hex(adapter.subsystem_id) + ":" + slot + ":" +
         adapter.name;
}

struct GraphicsAdapterChoice {
  GraphicsAdapter adapter;
  bool saved_missing = false;  // a card was saved and is not present, so `adapter` is the fallback
};

// The card the setting names: the same card first, then the same model, else the first adapter, which is also the
// choice without a saved card. Empty only when there are no adapters.
inline std::optional<GraphicsAdapterChoice> ResolveGraphicsAdapter(std::string_view setting,
                                                                   const std::vector<GraphicsAdapter>& adapters) {
  if (adapters.empty()) {
    return std::nullopt;
  }
  const auto first = [&adapters](const auto& matches) -> std::optional<GraphicsAdapterChoice> {
    for (const GraphicsAdapter& adapter : adapters) {
      if (matches(adapter)) {
        return GraphicsAdapterChoice{adapter};
      }
    }
    return std::nullopt;
  };
  const GraphicsAdapterChoice fallback{adapters.front(), true};
  if (const auto id = ParseGraphicsAdapterKey(setting)) {
    const auto same_ids = [&id](const GraphicsAdapter& a) {
      return a.vendor_id == id->vendor_id && a.device_id == id->device_id;
    };
    const auto identical = [&](const GraphicsAdapter& a) {
      return same_ids(a) && a.subsystem_id == id->subsystem_id && a.name == id->name;
    };
    const auto in_place = [&](const GraphicsAdapter& a) {
      return !id->location.empty() && same_ids(a) && a.location == id->location;
    };
    if (auto choice = first([&](const GraphicsAdapter& a) { return in_place(a) && identical(a); })) {
      return choice;
    }
    if (auto choice = first([&](const GraphicsAdapter& a) {
          return identical(a) && GraphicsAdapterOrdinal(a, adapters) == id->ordinal;
        })) {
      return choice;
    }
    if (auto choice = first(identical)) {
      return choice;
    }
    if (auto choice = first(in_place)) {
      return choice;
    }
    if (auto choice = first([&](const GraphicsAdapter& a) { return same_ids(a) && a.name == id->name; })) {
      return choice;
    }
    if (auto choice = first(same_ids)) {
      return choice;
    }
    if (auto choice = first([&id](const GraphicsAdapter& a) { return a.name == id->name; })) {
      return choice;
    }
    return fallback;
  }
  if (const auto index = ParseGraphicsAdapter(setting)) {
    return first([&index](const GraphicsAdapter& a) { return a.index == *index; }).value_or(fallback);
  }
  return GraphicsAdapterChoice{adapters.front()};
}

// Whether the card the renderer selects for `configured_index` (-1 automatic, the first listed) can run the "rov" or
// "fsi" render target path. False without a listed card.
inline bool PixelShaderEdramSupported(const std::vector<GraphicsAdapter>& adapters, int configured_index) {
  for (const GraphicsAdapter& adapter : adapters) {
    if (configured_index < 0 || adapter.index == configured_index) {
      return adapter.pixel_shader_edram;
    }
  }
  return false;
}

// The Graphics card choices as {key, label}, one per adapter.
inline std::vector<std::pair<std::string, std::string>> GraphicsAdapterOptions(
    const std::vector<GraphicsAdapter>& adapters) {
  std::vector<std::pair<std::string, std::string>> options;
  for (const GraphicsAdapter& adapter : adapters) {
    int same_name = 0;
    int position = 1;
    for (const GraphicsAdapter& other : adapters) {
      same_name += other.name == adapter.name;
      position += other.name == adapter.name && other.index < adapter.index;
    }
    options.emplace_back(GraphicsAdapterKey(adapter, adapters),
                         same_name > 1 ? adapter.name + " (" + std::to_string(position) + ")" : adapter.name);
  }
  return options;
}

inline std::string GraphicsAdapterLabel(const GraphicsAdapter& adapter, const std::vector<GraphicsAdapter>& adapters) {
  const std::string key = GraphicsAdapterKey(adapter, adapters);
  for (const auto& [value, label] : GraphicsAdapterOptions(adapters)) {
    if (value == key) {
      return label;
    }
  }
  return adapter.name;
}

}  // namespace iron_man_2
