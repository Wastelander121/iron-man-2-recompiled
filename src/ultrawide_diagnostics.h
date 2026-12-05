#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <initializer_list>

#include "frame_rate.h"

namespace iron_man_2 {

inline constexpr char kUltrawideDiagnosticsSetting[] = "iron_man_2_ultrawide_diagnostics";

// A call is logged when its arguments differ from the last ones logged for it, up to `limit` lines per function,
// so the per-frame callers never flood the log.
class GuestEventLog {
 public:
  explicit GuestEventLog(int limit) : limit_(limit) {}

  bool Admit(uint64_t key) {
    if (last_.exchange(key, std::memory_order_relaxed) == key) {
      return false;
    }
    return count_.fetch_add(1, std::memory_order_relaxed) < limit_;
  }

 private:
  std::atomic<uint64_t> last_{~uint64_t(0)};
  std::atomic<int> count_{0};
  int limit_;
};

constexpr uint64_t GuestEventKey(std::initializer_list<uint32_t> values) {
  uint64_t hash = 14695981039346656037ull;
  for (uint32_t value : values) {
    hash = (hash ^ value) * 1099511628211ull;
  }
  return hash;
}

// sub_82460168: the device's back buffer creation (r3 width, r4 height), called with 1280 x 720 by sub_822A0270.
inline constexpr std::array<GuestWord, 3> kBackBufferFingerprint = {{
    {0x82460168, 0x7D8802A6},  // mflr r12
    {0x82460174, 0x83C10154},  // lwz r30,340(r1)
    {0x824601D0, 0x4BFFF4F9},  // bl 0x8245F6C8
}};

// sub_822A5B00: the render target object (r3 width, r4 height), called by the device setup and the scene passes.
inline constexpr std::array<GuestWord, 3> kRenderTargetFingerprint = {{
    {0x822A5B00, 0x7D8802A6},  // mflr r12
    {0x822A5B0C, 0x7C7E1B78},  // mr r30,r3
    {0x822A5B1C, 0x7CFA3B78},  // mr r26,r7
}};

// sub_822FA3E0: the perspective projection (r3 matrix, f1 vertical FOV, f2 inverse aspect, f3 near, f4 far).
inline constexpr std::array<GuestWord, 4> kProjectionFingerprint = {{
    {0x822FA3E0, 0x7D8802A6},  // mflr r12
    {0x822FA400, 0xFFE01090},  // fmr f31,f2
    {0x822FA40C, 0xFFA02090},  // fmr f29,f4
    {0x822FA418, 0x484D35D9},  // bl 0x827CD9F0
}};

// sub_823093A0: builds the static 2D canvas at 0x82A64DD0 once; its size floats land at +48 and +52.
inline constexpr std::array<GuestWord, 3> kCanvasFingerprint = {{
    {0x823093A0, 0x7D8802A6},  // mflr r12
    {0x823093B0, 0x816AE670},  // lwz r11,-6544(r10)
    {0x823093CC, 0x3BE94DD0},  // addi r31,r9,19920
}};

inline constexpr uint32_t kCanvasSizeOffset = 48;

void LogUltrawideDiagnosticsState();

}  // namespace iron_man_2
