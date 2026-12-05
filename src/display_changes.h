#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "platform.h"

namespace iron_man_2 {

// Says when the runtime's display configuration generation moved, so the displays are listed again only then.
class DisplayChangeWatch {
 public:
  explicit DisplayChangeWatch(uint64_t generation) : seen_(generation) {}

  bool Changed(uint64_t generation) {
    if (generation == seen_) {
      return false;
    }
    seen_ = generation;
    return true;
  }

 private:
  uint64_t seen_;
};

inline bool SameRect(const MonitorInfo& a, const MonitorInfo& b) {
  return a.left == b.left && a.top == b.top && a.width == b.width && a.height == b.height;
}

inline size_t CountDevice(const std::vector<MonitorInfo>& monitors, const std::string& device) {
  size_t count = 0;
  for (const MonitorInfo& m : monitors) {
    count += m.device == device;
  }
  return count;
}

// Where `display` is in `monitors` after a change: the same device at the same place, then the same device at the same
// size, then the only display with its device name, then the same rectangle. Identical monitors share a name on
// Linux, so the name without the place is trusted only when `name_was_unique` among the displays before the change.
inline std::optional<size_t> FindSameMonitor(const MonitorInfo& display, const std::vector<MonitorInfo>& monitors,
                                             bool name_was_unique = true) {
  const auto find = [&monitors](auto matches) -> std::optional<size_t> {
    for (size_t i = 0; i < monitors.size(); ++i) {
      if (matches(monitors[i])) {
        return i;
      }
    }
    return std::nullopt;
  };
  if (!display.device.empty()) {
    const auto same_device = [&display](const MonitorInfo& m) { return m.device == display.device; };
    if (auto i = find([&](const MonitorInfo& m) {
          return same_device(m) && m.left == display.left && m.top == display.top;
        })) {
      return i;
    }
    if (name_was_unique) {
      if (auto i = find([&](const MonitorInfo& m) {
            return same_device(m) && m.width == display.width && m.height == display.height;
          })) {
        return i;
      }
      if (CountDevice(monitors, display.device) == 1) {
        return find(same_device);
      }
    }
  }
  return find([&display](const MonitorInfo& m) { return SameRect(m, display); });
}

// A display connected or disconnected, unlike a new mode, scale or arrangement, may come with a graphics card
// connected or disconnected too, so the cards are detected again only then.
inline bool DisplaysAddedOrRemoved(const std::vector<MonitorInfo>& before, const std::vector<MonitorInfo>& after) {
  if (before.size() != after.size()) {
    return true;
  }
  for (const MonitorInfo& display : after) {
    if (CountDevice(before, display.device) != CountDevice(after, display.device)) {
      return true;
    }
  }
  return false;
}

struct MonitorRemap {
  int setting = 0;
  bool changed = false;  // the setting has to change to keep naming the same display
  bool lost = false;     // the display it named is gone
};

// The `monitor` setting after the displays changed. 0 (Default) and a display already missing stay. A display that
// moved in the order keeps its setting by its new number; one that is gone falls back to Default (the primary)
// unless its number is now out of range, which the game already treats as the primary.
inline MonitorRemap RemapMonitorSetting(int setting, const std::vector<MonitorInfo>& before,
                                        const std::vector<MonitorInfo>& after) {
  if (setting <= 0 || setting > int(before.size())) {
    return {setting, false, false};
  }
  const MonitorInfo& chosen = before[size_t(setting - 1)];
  if (const auto index = FindSameMonitor(chosen, after, CountDevice(before, chosen.device) == 1)) {
    const int moved = int(*index) + 1;
    return {moved, moved != setting, false};
  }
  if (setting > int(after.size())) {
    return {setting, false, true};
  }
  return {0, true, true};
}

}  // namespace iron_man_2
