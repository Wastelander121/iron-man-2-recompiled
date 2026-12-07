#include "frame_counter.h"

#include <cfloat>
#include <string>

#include <imgui.h>

#include <rex/input_keys.h>
#include <rex/ui/ui_system.h>

#include "corner_overlay.h"
#include "setting_access.h"
#include "settings.h"

namespace iron_man_2 {
namespace {

constexpr ImU32 kPanelColor = IM_COL32(22, 14, 16, 190);
constexpr ImU32 kBorderColor = IM_COL32(249, 184, 84, 255);
constexpr ImU32 kTextColor = IM_COL32(255, 255, 255, 255);

class FrameCounterOverlay final : public rex::ui::DialogBase, public rex::ui::IUIEventListener {
 public:
  bool Draw(ImGuiIO&) override {
    const GuestFrameStats stats = GetGuestFrameStats();
    if (FrameCounterVisible(Settings().show_frame_counter.Get(), stats)) {
      DrawCornerText(FrameCounterText(stats), FrameCounterSlot());
    }
    return true;
  }

  void OnUIEvent(const rex::ui::UIEvent&) override {}

  // F2 never reaches the title.
  void OnInputEvent(rex::InputEvent& event) override {
    if (event.type != rex::InputEvent::Type::kKeyDown || event.key != rex::VirtualKey::kF2 ||
        event.modifiers != rex::KeyModifiers::kNone) {
      return;
    }
    event.handled = true;
    if (!event.repeat) {
      SetSettingText("iron_man_2_show_frame_counter", Settings().show_frame_counter.Get() ? "false" : "true");
    }
  }
};

FrameCounterOverlay g_overlay;
rex::ScopeGuard g_dialog_guard;
rex::ScopeGuard g_listener_guard;

}  // namespace

// Drawn on the foreground list, so it stays above the other overlays in the same corner.
void DrawCornerText(const std::string& text, int slot) {
  ImFont* font = ImGui::GetFont();
  const float size = ImGui::GetFontSize();
  const ImVec2 text_size = font->CalcTextSizeA(size, FLT_MAX, 0, text.c_str());
  const CornerPanel panel = CornerPanelAt(ImGui::GetIO().DisplaySize.x, size, text_size.x, text_size.y, slot);
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  draw->AddRectFilled(ImVec2(panel.x0, panel.y0), ImVec2(panel.x1, panel.y1), kPanelColor, size * 0.5f);
  draw->AddRect(ImVec2(panel.x0, panel.y0), ImVec2(panel.x1, panel.y1), kBorderColor, size * 0.5f, 0, 1.0f);
  draw->AddText(font, size, ImVec2(panel.text_x, panel.text_y), kTextColor, text.c_str());
}

void CreateFrameCounter(rex::ui::IUISystem& ui) {
  g_dialog_guard = ui.AddDialog(g_overlay);
  g_listener_guard = ui.AddEventListener(g_overlay);
}

void DestroyFrameCounter() {
  g_listener_guard = {};
  g_dialog_guard = {};
}

}  // namespace iron_man_2
