// DEBUG_SAULO: temporary flight telemetry; remove at the final code review.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>

#include "frame_rate.h"

namespace iron_man_2 {

// Iron Man's hover and flight physics components, stepped once per UpdateTick with (component, physics entity, dt).
inline constexpr uint32_t kHoverStep = 0x823CE9F8;
inline constexpr uint32_t kFlightStep = 0x823D23C0;

// component+84 -> +4 is the component's data; +8 bit 31 marks it active.
inline constexpr uint32_t kComponentDataHolder = 84;
inline constexpr uint32_t kComponentDataPointer = 4;
inline constexpr uint32_t kComponentFlags = 8;
inline constexpr uint32_t kComponentActive = 0x80000000u;
inline constexpr uint32_t kHoverModeFlags = 68;
inline constexpr uint32_t kHoverModeOverride = 0x80000000u;
inline constexpr uint32_t kHoverModeUp = 0x40000000u;
inline constexpr uint32_t kHoverModeDown = 0x20000000u;
inline constexpr uint32_t kHoverVelocityY = 20;
inline constexpr uint32_t kFlightRise = 244;
inline constexpr uint32_t kFlightRisePush = 300;
// Physics entity virtuals both steps call: the world transform (argument 1, translation at +48) and the linear velocity.
inline constexpr uint32_t kEntityTransformSlot = 132;
inline constexpr uint32_t kEntityVelocitySlot = 148;
inline constexpr uint32_t kTransformTranslationY = 52;

inline constexpr std::array<GuestWord, 6> kHoverStepFingerprint = {{
    {0x823CE9F8, 0x7D8802A6},  // mflr r12
    {0x823CEA0C, 0x81630054},  // lwz r11,84(r3)
    {0x823CEA14, 0xFF000890},  // fmr f24,f1
    {0x823CEA18, 0x83EB0004},  // lwz r31,4(r11)
    {0x823CEA3C, 0x814B0094},  // lwz r10,148(r11)
    {0x823CED74, 0xD15F0014},  // stfs f10,20(r31)
}};

inline constexpr std::array<GuestWord, 8> kFlightStepFingerprint = {{
    {0x823D23C0, 0x7D8802A6},  // mflr r12
    {0x823D23D4, 0x81630054},  // lwz r11,84(r3)
    {0x823D23DC, 0xD021046C},  // stfs f1,1132(r1)
    {0x823D23EC, 0x83EB0004},  // lwz r31,4(r11)
    {0x823D2470, 0x38800001},  // li r4,1
    {0x823D2478, 0x814B0084},  // lwz r10,132(r11)
    {0x823D39AC, 0xC1BF012C},  // lfs f13,300(r31)
    {0x823D39D8, 0xD11F00F4},  // stfs f8,244(r31)
}};

enum class FlightMode : uint8_t { kHover, kFlight };
enum class VerticalInput : uint8_t { kDown, kNone, kUp };

struct FlightStepSample {
  FlightMode mode = FlightMode::kHover;
  VerticalInput input = VerticalInput::kNone;
  double dt = 0.0;
  double wall_seconds = 0.0;
  std::optional<float> altitude;
  std::optional<float> vertical_velocity;
  // Hover: the vertical velocity the step commanded; flight: its rise speed.
  float commanded = 0.0f;
};

struct VerticalBucket {
  uint64_t steps = 0;
  double dt_sum = 0.0;
  double dt_min = std::numeric_limits<double>::infinity();
  double dt_max = 0.0;
  // Between this step and the next one of the same mode: measured altitude change, wall time, the next step's dt and
  // this step's vertical velocity over that dt.
  uint64_t spans = 0;
  double climb = 0.0;
  double span_wall = 0.0;
  double span_dt = 0.0;
  double velocity_integral = 0.0;
  double velocity_min = std::numeric_limits<double>::infinity();
  double velocity_max = -std::numeric_limits<double>::infinity();
  double commanded_min = std::numeric_limits<double>::infinity();
  double commanded_max = -std::numeric_limits<double>::infinity();
};

struct ModeWindow {
  std::array<VerticalBucket, 3> inputs{};
  uint64_t steps = 0;
  double dt_sum = 0.0;
  double altitude_min = std::numeric_limits<double>::infinity();
  double altitude_max = -std::numeric_limits<double>::infinity();
};

struct FlightTelemetrySummary {
  double real_seconds = 0.0;
  uint64_t transitions = 0;
  std::array<ModeWindow, 2> modes{};
};

// Aggregates step samples into one summary per window of wall time; a pause longer than kMaxSpanSeconds (loading,
// menus) breaks the measured span instead of joining two unrelated positions.
class FlightTelemetry {
 public:
  static constexpr double kWindowSeconds = 10.0;
  static constexpr double kMaxSpanSeconds = 0.5;

  std::optional<FlightTelemetrySummary> Add(const FlightStepSample& sample) {
    if (!window_start_) {
      window_start_ = sample.wall_seconds;
    }
    ModeWindow& mode = window_.modes[size_t(sample.mode)];
    if (previous_ && previous_->mode != sample.mode) {
      ++window_.transitions;
    }
    if (previous_ && previous_->mode == sample.mode) {
      const double wall = sample.wall_seconds - previous_->wall_seconds;
      if (wall >= 0.0 && wall <= kMaxSpanSeconds && previous_->altitude && sample.altitude) {
        VerticalBucket& span = mode.inputs[size_t(previous_->input)];
        ++span.spans;
        span.climb += double(*sample.altitude) - double(*previous_->altitude);
        span.span_wall += wall;
        span.span_dt += sample.dt;
        if (previous_->vertical_velocity) {
          span.velocity_integral += double(*previous_->vertical_velocity) * sample.dt;
        }
      }
    }
    VerticalBucket& bucket = mode.inputs[size_t(sample.input)];
    ++bucket.steps;
    bucket.dt_sum += sample.dt;
    bucket.dt_min = std::min(bucket.dt_min, sample.dt);
    bucket.dt_max = std::max(bucket.dt_max, sample.dt);
    bucket.commanded_min = std::min(bucket.commanded_min, double(sample.commanded));
    bucket.commanded_max = std::max(bucket.commanded_max, double(sample.commanded));
    if (sample.vertical_velocity) {
      bucket.velocity_min = std::min(bucket.velocity_min, double(*sample.vertical_velocity));
      bucket.velocity_max = std::max(bucket.velocity_max, double(*sample.vertical_velocity));
    }
    ++mode.steps;
    mode.dt_sum += sample.dt;
    if (sample.altitude) {
      mode.altitude_min = std::min(mode.altitude_min, double(*sample.altitude));
      mode.altitude_max = std::max(mode.altitude_max, double(*sample.altitude));
    }
    previous_ = sample;
    const double elapsed = sample.wall_seconds - *window_start_;
    if (elapsed < kWindowSeconds) {
      return std::nullopt;
    }
    FlightTelemetrySummary summary = window_;
    summary.real_seconds = elapsed;
    window_ = {};
    window_start_ = sample.wall_seconds;
    return summary;
  }

 private:
  FlightTelemetrySummary window_{};
  std::optional<double> window_start_;
  std::optional<FlightStepSample> previous_;
};

inline std::string FormatVerticalBucket(const char* name, const VerticalBucket& bucket) {
  if (bucket.steps == 0) {
    return std::string(name) + " -";
  }
  char text[512];
  const double climb_rate = bucket.span_dt > 0.0 ? bucket.climb / bucket.span_dt : 0.0;
  const double wall_rate = bucket.span_wall > 0.0 ? bucket.climb / bucket.span_wall : 0.0;
  std::snprintf(text, sizeof(text),
                "%s %llu steps dt %.2f ms (%.2f-%.2f) | climb %.2f m over %.2f game s (%.2f real s) = %.2f m/s "
                "(real %.2f m/s), vy*dt %.2f m, vy %.2f..%.2f, commanded %.2f..%.2f",
                name, static_cast<unsigned long long>(bucket.steps), bucket.dt_sum * 1000.0 / double(bucket.steps),
                bucket.dt_min * 1000.0, bucket.dt_max * 1000.0, bucket.climb, bucket.span_dt, bucket.span_wall,
                climb_rate, wall_rate, bucket.velocity_integral,
                bucket.velocity_max >= bucket.velocity_min ? bucket.velocity_min : 0.0,
                bucket.velocity_max >= bucket.velocity_min ? bucket.velocity_max : 0.0, bucket.commanded_min,
                bucket.commanded_max);
  return text;
}

// One line per mode that stepped in the window.
inline std::array<std::string, 2> FormatFlightTelemetry(const FlightTelemetrySummary& summary) {
  std::array<std::string, 2> lines;
  for (size_t index = 0; index < summary.modes.size(); ++index) {
    const ModeWindow& mode = summary.modes[index];
    if (mode.steps == 0) {
      continue;
    }
    char head[256];
    std::snprintf(head, sizeof(head),
                  "[DEBUG_SAULO][Flight] %s | real %.2f s | steps %llu (%.1f Hz), game/real %.3f | altitude %.2f..%.2f "
                  "m | transitions %llu | ",
                  index == size_t(FlightMode::kFlight) ? "flight" : "hover", summary.real_seconds,
                  static_cast<unsigned long long>(mode.steps),
                  summary.real_seconds > 0.0 ? double(mode.steps) / summary.real_seconds : 0.0,
                  summary.real_seconds > 0.0 ? mode.dt_sum / summary.real_seconds : 0.0,
                  mode.altitude_max >= mode.altitude_min ? mode.altitude_min : 0.0,
                  mode.altitude_max >= mode.altitude_min ? mode.altitude_max : 0.0,
                  static_cast<unsigned long long>(summary.transitions));
    lines[index] = std::string(head) + FormatVerticalBucket("up", mode.inputs[size_t(VerticalInput::kUp)]) + " | " +
                   FormatVerticalBucket("down", mode.inputs[size_t(VerticalInput::kDown)]) + " | " +
                   FormatVerticalBucket("none", mode.inputs[size_t(VerticalInput::kNone)]);
  }
  return lines;
}

// The step tests bit 31 first and then runs neither the up nor the down path.
constexpr VerticalInput HoverVerticalInput(uint32_t mode_flags) {
  if (mode_flags & kHoverModeOverride) {
    return VerticalInput::kNone;
  }
  if (mode_flags & kHoverModeUp) {
    return VerticalInput::kUp;
  }
  return (mode_flags & kHoverModeDown) ? VerticalInput::kDown : VerticalInput::kNone;
}

constexpr VerticalInput FlightVerticalInput(float rise_push) {
  return rise_push > 0.0f ? VerticalInput::kUp : rise_push < 0.0f ? VerticalInput::kDown : VerticalInput::kNone;
}

// Present in every build so the launcher pulls the telemetry hooks in; logs only in development builds.
void LogFlightTelemetryState();

}  // namespace iron_man_2
