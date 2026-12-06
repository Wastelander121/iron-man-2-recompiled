// Work that runs off the UI thread under one owner. The owner cancels and joins it, so no thread outlives the object that
// started it and no result arrives after that object is gone.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace iron_man_2 {

// Shared by the owner and the work. `Cancel` also runs the interrupt the work registered (closing the socket it blocks on).
class CancelToken {
 public:
  bool Cancelled() const { return cancelled_.load(std::memory_order_acquire); }

  void Cancel() {
    std::function<void()> interrupt;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      cancelled_.store(true, std::memory_order_release);
      interrupt = interrupt_;
    }
    if (interrupt) interrupt();
  }

  // Runs at once when cancellation already happened.
  void SetInterrupt(std::function<void()> interrupt) {
    bool run = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      interrupt_ = std::move(interrupt);
      run = cancelled_.load(std::memory_order_acquire) && interrupt_;
    }
    if (run) interrupt_();
  }

  void ClearInterrupt() {
    std::lock_guard<std::mutex> lock(mutex_);
    interrupt_ = nullptr;
  }

 private:
  std::atomic<bool> cancelled_{false};
  std::mutex mutex_;
  std::function<void()> interrupt_;
};

template <class Result>
class BackgroundTask {
 public:
  using Work = std::function<Result(CancelToken&)>;

  BackgroundTask() = default;
  BackgroundTask(const BackgroundTask&) = delete;
  BackgroundTask& operator=(const BackgroundTask&) = delete;
  ~BackgroundTask() { Cancel(); }

  // False when a task is already running or finished and not yet taken: one task at a time.
  bool Start(Work work) {
    if (state_) return false;
    state_ = std::make_shared<State>();
    thread_ = std::thread([state = state_, work = std::move(work)] {
      Result result = work(state->token);
      state->result = std::move(result);
      state->done.store(true, std::memory_order_release);
    });
    return true;
  }

  bool Active() const { return state_ != nullptr; }
  bool Running() const { return state_ && !state_->done.load(std::memory_order_acquire); }
  bool Finished() const { return state_ && state_->done.load(std::memory_order_acquire); }

  // The result of a finished task, which is then forgotten. Nothing while the task still runs.
  std::optional<Result> Take() {
    if (!Finished()) return std::nullopt;
    Join();
    std::optional<Result> result = std::move(state_->result);
    state_.reset();
    return result;
  }

  // Stops the task, waits for it and drops its result.
  void Cancel() {
    if (!state_) return;
    state_->token.Cancel();
    Join();
    state_.reset();
  }

 private:
  struct State {
    CancelToken token;
    std::atomic<bool> done{false};
    std::optional<Result> result;
  };

  void Join() {
    if (thread_.joinable()) thread_.join();
  }

  std::shared_ptr<State> state_;
  std::thread thread_;
};

}  // namespace iron_man_2
