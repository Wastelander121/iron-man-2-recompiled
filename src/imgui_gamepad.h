#pragma once

#include <array>
#include <cstddef>
#include <memory>

#include "controller_db.h"
#include "sdl_pads.h"

#if defined(_WIN32)
#include "pad_slot_scan.h"
#endif

struct ImGuiIO;

namespace iron_man_2 {

// Feeds controllers to Dear ImGui for the launcher and overlays; the runtime's input system starts only with the
// game and is blocked while an overlay is open. Pads come from the runtime's own SDL instance, never a second one of
// this program's. XInput is read only when that SDL is unavailable, so no pad is counted twice.
//
// Call Update() once per frame while the dialog is open and Release() when it closes, so no key stays held in the game.
class ImGuiGamepad {
 public:
  static constexpr size_t kButtonCount = kNavButtons.size();
  static constexpr size_t kStickCount = kNavStickCount;

  enum class Backend { kNone, kSdl, kXInput };

  ImGuiGamepad() = default;
  ~ImGuiGamepad();
  ImGuiGamepad(const ImGuiGamepad&) = delete;
  ImGuiGamepad& operator=(const ImGuiGamepad&) = delete;

  void Update(ImGuiIO& io, bool focused);
  void Release(ImGuiIO& io);

  Backend backend() const { return backend_; }
  static const char* BackendName(Backend backend);

  // The launcher's stick dead zone mapped to a 0..1 key amount.
  static float StickAmount(int value);

 private:
  void Start();
  void Close();
  bool Read(NavState& input);
  void ReleaseKeys(ImGuiIO& io);

  std::unique_ptr<SdlPadSet> pads_;
  UnmappedJoystickTracker unmapped_;
  Backend backend_ = Backend::kNone;
  bool started_ = false;
  bool keys_released_ = true;

#if defined(_WIN32)
  bool ReadXInput(NavState& input);
  PadSlotScan scan_;
#endif
};

}  // namespace iron_man_2
