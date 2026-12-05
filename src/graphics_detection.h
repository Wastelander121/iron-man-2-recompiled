#pragma once

#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "graphics_adapters.h"

namespace iron_man_2 {

struct GraphicsAdapterSnapshot {
  enum class State { kNotStarted, kDetecting, kReady, kFailed };
  State state = State::kNotStarted;
  // The last list that found a card. Kept while the cards are detected again and when a detection fails.
  std::vector<GraphicsAdapter> adapters;
  uint64_t generation = 0;
  // The hardware changed after `adapters` was found and the new detection has not finished.
  bool stale = false;
  std::string error;

  bool detecting() const { return state == State::kDetecting || state == State::kNotStarted; }
};

// Enumerating creates a device on every card and may take seconds while a driver loads, so it runs on a worker that
// is always joined, one at a time. Invalidate() asks for a new detection after a hardware change; a result that
// belongs to an older generation is discarded. Thread-safe.
class GraphicsAdapterDetection {
 public:
  using List = std::function<std::vector<GraphicsAdapter>()>;

  explicit GraphicsAdapterDetection(List list) : list_(std::move(list)) {}
  GraphicsAdapterDetection(const GraphicsAdapterDetection&) = delete;
  GraphicsAdapterDetection& operator=(const GraphicsAdapterDetection&) = delete;
  ~GraphicsAdapterDetection() { Shutdown(); }

  // Starts the first detection; does nothing once one has run or is running.
  void Start() {
    std::unique_lock lock(mutex_);
    if (!stopping_ && !running_ && published_.state == GraphicsAdapterSnapshot::State::kNotStarted) {
      Launch(lock);
    }
  }

  void Invalidate() {
    std::unique_lock lock(mutex_);
    if (stopping_) {
      return;
    }
    ++generation_;
    published_.stale = true;
    if (running_) {
      rerun_ = true;
    } else {
      Launch(lock);
    }
  }

  // Never blocks: takes a finished result and starts a detection that was asked for meanwhile.
  GraphicsAdapterSnapshot Poll() {
    TakeFinished();
    std::lock_guard lock(mutex_);
    return published_;
  }

  // Blocks until the current generation has a result, starting the detection if none ran yet.
  GraphicsAdapterSnapshot Wait() {
    Start();
    while (true) {
      TakeFinished();
      std::unique_lock lock(mutex_);
      if (stopping_ || (!running_ && published_.generation == generation_ &&
                        published_.state != GraphicsAdapterSnapshot::State::kNotStarted)) {
        return published_;
      }
      if (!running_) {
        Launch(lock);
      }
      // Another thread may take the result first; then running_ drops and the loop checks again.
      finished_cv_.wait(lock, [this] { return finished_ || stopping_ || !running_; });
    }
  }

  // Waits for an enumeration in progress, which cannot be interrupted inside a driver, and discards its result.
  void Shutdown() {
    std::thread worker;
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      rerun_ = false;
      worker = std::move(thread_);
    }
    finished_cv_.notify_all();
    if (worker.joinable()) {
      worker.join();
    }
    std::lock_guard lock(mutex_);
    running_ = false;
    finished_ = false;
    result_.reset();
  }

  int enumerations() const {
    std::lock_guard lock(mutex_);
    return enumerations_;
  }

 private:
  struct Result {
    uint64_t generation = 0;
    std::vector<GraphicsAdapter> adapters;
    std::string error;
  };

  void Launch(std::unique_lock<std::mutex>&) {
    running_ = true;
    finished_ = false;
    ++enumerations_;
    if (published_.state != GraphicsAdapterSnapshot::State::kReady) {
      published_.state = GraphicsAdapterSnapshot::State::kDetecting;
    }
    thread_ = std::thread([this, generation = generation_] {
      Result result{generation, {}, {}};
      try {
        result.adapters = list_();
      } catch (const std::exception& e) {
        result.error = e.what();
      } catch (...) {
        result.error = "unknown error";
      }
      {
        std::lock_guard lock(mutex_);
        result_ = std::move(result);
        finished_ = true;
      }
      finished_cv_.notify_all();
    });
  }

  void TakeFinished() {
    std::thread worker;
    std::optional<Result> result;
    {
      std::lock_guard lock(mutex_);
      if (!finished_ || stopping_) {
        return;
      }
      worker = std::move(thread_);
      result = std::move(result_);
      result_.reset();
      finished_ = false;
    }
    worker.join();
    std::unique_lock lock(mutex_);
    running_ = false;
    if (result && result->generation == generation_) {
      Publish(std::move(*result));
    }
    if (rerun_ || (result && result->generation != generation_)) {
      rerun_ = false;
      if (!stopping_) {
        Launch(lock);
      }
    }
    finished_cv_.notify_all();
  }

  void Publish(Result result) {
    published_.generation = result.generation;
    published_.error = std::move(result.error);
    published_.stale = false;
    // An empty or failed result never replaces a list that has cards.
    if (!result.adapters.empty()) {
      published_.adapters = std::move(result.adapters);
    }
    const bool failed = !published_.error.empty() || published_.adapters.empty();
    published_.state = failed && published_.adapters.empty() ? GraphicsAdapterSnapshot::State::kFailed
                                                             : GraphicsAdapterSnapshot::State::kReady;
  }

  const List list_;
  mutable std::mutex mutex_;
  std::condition_variable finished_cv_;
  std::thread thread_;
  GraphicsAdapterSnapshot published_;
  std::optional<Result> result_;
  uint64_t generation_ = 0;
  bool running_ = false;
  bool finished_ = false;
  bool rerun_ = false;
  bool stopping_ = false;
  int enumerations_ = 0;
};

// A window that is still opening is drawn before the driver work of a detection starts.
inline constexpr int kProbeAfterFrames = 3;
inline constexpr double kProbeAfterSeconds = 0.5;
inline bool GraphicsProbeDue(int frames_shown, double seconds_shown) {
  return frames_shown >= kProbeAfterFrames && seconds_shown >= kProbeAfterSeconds;
}

// The process's detection of ListGraphicsAdapters.
GraphicsAdapterDetection& GraphicsAdapters();

}  // namespace iron_man_2
