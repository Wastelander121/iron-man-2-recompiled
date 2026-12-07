#include "log_filter.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string_view>
#include <utility>

#include <rex/logging/logger.h>

#include "log_policy.h"
#include "app_settings.h"

namespace iron_man_2 {
namespace {

// The logger calls Write under its sink mutex, so the file sink needs no lock of its own. The SDK logs a bare "Execution
// complete" when the guest thread ends; the port writes the final line with the uptime instead.
class SessionLogSink final : public rex::log::ILogSink {
 public:
  explicit SessionLogSink(std::unique_ptr<rex::log::LogFileSink> file) : file_(std::move(file)) {}

  void SetMinimal(bool minimal) { minimal_.store(minimal, std::memory_order_release); }
  bool minimal() const { return minimal_.load(std::memory_order_acquire); }
  const std::filesystem::path& path() const { return file_->GetPath(); }

  void Write(const rex::log::Message& message) override {
    if (message.category == "core" && message.text == "Execution complete") {
      return;
    }
    if (minimal() && !ShouldLogInMinimalMode(message.level, message.text)) {
      return;
    }
    file_->Write(message);
  }

  void Flush() override { file_->Flush(); }

 private:
  std::unique_ptr<rex::log::LogFileSink> file_;
  std::atomic<bool> minimal_{false};
};

std::mutex g_mutex;
std::unique_ptr<SessionLogSink> g_sink;
rex::ScopeGuard g_guard;
std::atomic<bool> g_minimal{false};

}  // namespace

bool ShouldLogInMinimalMode(rex::log::Level level, std::string_view message) {
  const LogSeverity severity = level >= rex::log::Level::kWarn   ? LogSeverity::kWarningOrAbove
                               : level >= rex::log::Level::kInfo ? LogSeverity::kInfo
                                                                 : LogSeverity::kBelowInfo;
  return KeepWithoutDetailedLogging(severity, message);
}

bool DetailedLoggingEnabled() {
  return Settings().detailed_logging.Get();
}

bool DiscardNormalLogs() {
  return Settings().discard_normal_logs.Get();
}

bool AttachSessionLog(const std::filesystem::path& file) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_sink) {
    return false;
  }
  rex::log::LineFormat format;
  format.timestamp = rex::log::TimestampStyle::kDateTime;
  format.category = true;
  format.thread = false;
  format.color = false;
  auto opened = rex::log::LogFileSink::Open(file, format);
  if (!opened) {
    return false;
  }
  g_sink = std::make_unique<SessionLogSink>(std::move(*opened));
  g_sink->SetMinimal(g_minimal.load(std::memory_order_acquire));
  g_guard = REX_LOGGER().AddSink(*g_sink);
  return true;
}

void ApplyDetailedLogging() {
  const bool detailed = DetailedLoggingEnabled();
  g_minimal.store(!detailed, std::memory_order_release);
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_sink) {
    g_sink->SetMinimal(!detailed);
  }
}

bool MinimalLogFilterInstalled() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_sink != nullptr && g_sink->minimal();
}

bool CloseLogFile() {
  std::unique_ptr<SessionLogSink> sink;
  rex::ScopeGuard guard;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    sink = std::move(g_sink);
    guard = std::move(g_guard);
  }
  if (!sink) {
    return false;
  }
  sink->Flush();
  guard.Reset();
  sink.reset();
  return true;
}

std::filesystem::path SessionLogFile() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_sink ? g_sink->path() : std::filesystem::path{};
}

}  // namespace iron_man_2
