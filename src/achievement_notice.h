#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_set>

namespace iron_man_2 {

// Decides which unlocks the toast shows: none while notifications are off, each achievement once per session, and
// nothing past kMaxQueued waiting, so a burst of unlocks cannot grow the queue without bound.
class AchievementNoticeFilter {
 public:
  static constexpr size_t kMaxQueued = 8;

  bool Accept(uint32_t id, bool enabled, size_t queued) {
    if (!enabled || queued >= kMaxQueued) {
      return false;
    }
    return shown_.insert(id).second;
  }

 private:
  std::unordered_set<uint32_t> shown_;
};

}  // namespace iron_man_2
