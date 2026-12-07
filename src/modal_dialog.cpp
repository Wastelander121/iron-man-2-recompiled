#include "modal_dialog.h"

#include <atomic>
#include <cstddef>

#include <rex/input_keys.h>
#include <rex/ui/ui_system.h>

#include "overlay_rules.h"
#include "window_host.h"

namespace iron_man_2 {
namespace {

constexpr ImGuiConfigFlags kNavFlags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;

std::atomic<ModalDialog*> g_open{nullptr};

class EscapeKey final : public rex::ui::IUIEventListener {
 public:
  void OnUIEvent(const rex::ui::UIEvent&) override {}

  void OnInputEvent(rex::InputEvent& e) override {
    if (e.type != rex::InputEvent::Type::kKeyDown || e.key != rex::VirtualKey::kEscape) {
      return;
    }
    if (ModalDialog* open = g_open.load(std::memory_order_acquire)) {
      e.handled = true;
      if (!e.repeat) {
        open->RequestClose();
      }
    }
  }
};

EscapeKey g_escape;
rex::ScopeGuard g_escape_guard;

}  // namespace

bool ModalDialog::AnyOpen() {
  return g_open.load(std::memory_order_acquire) != nullptr;
}

void ModalDialog::AttachEscapeKey(rex::ui::IUISystem& ui) { g_escape_guard = ui.AddEventListener(g_escape); }

void ModalDialog::DetachEscapeKey() { g_escape_guard = {}; }

ModalDialog::ModalDialog() {
  g_open.store(this, std::memory_order_release);
  ::PushCursorOverlay();
}

ModalDialog::~ModalDialog() {
  ModalDialog* self = this;
  g_open.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
  ::PopCursorOverlay();
}

bool ModalDialog::Draw(ImGuiIO& io) {
  if (!started_) {
    started_ = true;
    saved_nav_flags_ = io.ConfigFlags & kNavFlags;
    saved_has_gamepad_ = io.BackendFlags & ImGuiBackendFlags_HasGamepad;
    io.ConfigFlags |= kNavFlags;
  }
  gamepad_.Update(io, LocalInputAccepted());
  TrackPressedKeys();
  if (gamepad_close_ && !close_.requested() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
    close_.Request();
  }
  if (close_.requested()) {
    if (close_.Step(pressed_.any(), ImGui::GetTime())) {
      Release(io);
      return false;
    }
    return true;
  }
  DrawContent(io);
  return true;
}

void ModalDialog::Release(ImGuiIO& io) {
  if (released_) {
    return;
  }
  released_ = true;
  gamepad_.Release(io);
  io.ConfigFlags = (io.ConfigFlags & ~kNavFlags) | saved_nav_flags_;
  io.BackendFlags = (io.BackendFlags & ~ImGuiBackendFlags_HasGamepad) | saved_has_gamepad_;
}

// The keys and buttons that went down while the dialog was open, until they come up again.
void ModalDialog::TrackPressedKeys() {
  for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key) {
    if (key >= ImGuiKey_MouseLeft && key <= ImGuiKey_MouseWheelY) {
      continue;
    }
    const size_t index = size_t(key - ImGuiKey_NamedKey_BEGIN);
    if (ImGui::IsKeyPressed(ImGuiKey(key), false)) {
      pressed_.set(index);
    } else if (!ImGui::IsKeyDown(ImGuiKey(key))) {
      pressed_.reset(index);
    }
  }
}

}  // namespace iron_man_2
