#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace iron_man_2 {

// An ImGui dialog is deleted inside the frame it closes in, before that frame's draw lists are rendered, and those
// lists still point at the dialog's textures. Such resources are released by a UI thread call posted for after that
// frame; the immediate drawer then keeps the GPU copy until the GPU is done with it. UI thread only.
class DeferredRelease {
 public:
  // Queues a function to run on the UI thread after the current event; false when the UI loop is gone.
  using Post = std::function<bool(std::function<void()>)>;

  explicit DeferredRelease(Post post) : post_(std::move(post)) {}
  DeferredRelease(const DeferredRelease&) = delete;
  DeferredRelease& operator=(const DeferredRelease&) = delete;

  template <typename T>
  void Add(std::unique_ptr<T> resource) {
    if (!resource) {
      return;
    }
    pending_.push_back(std::shared_ptr<T>(std::move(resource)));
    if (!scheduled_) {
      // Without a UI loop the resources stay until the process exits; that is one launcher's worth at most.
      scheduled_ = post_ && post_([this] { ReleaseNow(); });
    }
  }

  void ReleaseNow() {
    std::vector<std::shared_ptr<void>> released = std::move(pending_);
    pending_.clear();
    scheduled_ = false;
    released.clear();
  }

  size_t pending() const { return pending_.size(); }

 private:
  Post post_;
  std::vector<std::shared_ptr<void>> pending_;
  bool scheduled_ = false;
};

// The last `limit` distinct sizes a texture cache was asked for, so textures for sizes no longer drawn (the window
// moved to a display with another scale) are released instead of piling up.
class RecentSizes {
 public:
  explicit RecentSizes(size_t limit) : limit_(limit) {}

  // Marks `size` as the most recent; returns the size that dropped out of the limit, if any.
  std::optional<int> Use(int size) {
    if (!sizes_.empty() && sizes_.back() == size) {
      return std::nullopt;
    }
    if (const auto it = std::find(sizes_.begin(), sizes_.end(), size); it != sizes_.end()) {
      sizes_.erase(it);
    }
    sizes_.push_back(size);
    if (sizes_.size() <= limit_) {
      return std::nullopt;
    }
    const int dropped = sizes_.front();
    sizes_.erase(sizes_.begin());
    return dropped;
  }

  size_t size() const { return sizes_.size(); }

 private:
  size_t limit_;
  std::vector<int> sizes_;
};

// The process's instance, posting through the UI loop the window host is attached to. Never destroyed, so a call
// posted before exit always finds it.
DeferredRelease& LauncherResources();

}  // namespace iron_man_2
