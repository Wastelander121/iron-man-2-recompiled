#pragma once

#include <functional>

#include <rex/ui/ui_system.h>

#include "achievement_icons.h"

#include "achievement_list.h"
#include "modal_dialog.h"

namespace rex::kernel {
class TitleRuntime;
}  // namespace rex::kernel

namespace iron_man_2 {

// ReXGlue's achievements list, sized and centred for the viewport, with a B Back footer. Added with
// IUISystem::AddDialog(std::unique_ptr), which destroys it once it closes, and calls `closed` as it goes.
class AchievementsOverlay final : public ModalDialog {
 public:
  // `runtime` must stay loaded while the overlay exists.
  AchievementsOverlay(rex::ui::IUISystem& ui, rex::kernel::TitleRuntime& runtime, std::function<void()> closed);
  ~AchievementsOverlay() override;

 protected:
  void DrawContent(ImGuiIO& io) override;

 private:
  rex::ui::IUISystem& ui_;
  rex::kernel::TitleRuntime& runtime_;
  AchievementIconCache icon_cache_;
  std::function<void()> closed_;
  bool focused_ = false;
};

}  // namespace iron_man_2
