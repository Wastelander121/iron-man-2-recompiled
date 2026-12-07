#pragma once

#include <bitset>

#include <imgui.h>

#include <rex/ui/ui_system.h>

#include "imgui_gamepad.h"
#include "overlay_rules.h"

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace iron_man_2 {

// Base of the in-game overlays, such as the achievements list. At most one
// is open at a time. While it is, and until what was pressed in it is released, the game reads neither the keyboard
// nor the controller, so closing with B or Escape never also presses it in the game.
class ModalDialog : public rex::ui::DialogBase {
 public:
  static bool AnyOpen();

  // Escape closes the open dialog before the ImGui drawer or the game see it.
  static void AttachEscapeKey(rex::ui::IUISystem& ui);
  static void DetachEscapeKey();

  void RequestClose() { close_.Request(); }
  bool Closing() const { return close_.requested(); }

 protected:
  ModalDialog();
  ~ModalDialog() override;

  // The achievements overlay reads B from the game's controller and closes itself.
  void SetGamepadCloseEnabled(bool enabled) { gamepad_close_ = enabled; }

  virtual void DrawContent(ImGuiIO& io) = 0;

  bool Draw(ImGuiIO& io) final;
  bool WantsExclusiveInput() const override { return true; }

 private:
  void TrackPressedKeys();
  void Release(ImGuiIO& io);

  ImGuiGamepad gamepad_;
  std::bitset<ImGuiKey_NamedKey_COUNT> pressed_;
  ImGuiConfigFlags saved_nav_flags_ = 0;
  ImGuiBackendFlags saved_has_gamepad_ = 0;
  bool started_ = false;
  bool released_ = false;
  bool gamepad_close_ = true;
  CloseGate close_;
};

}  // namespace iron_man_2
