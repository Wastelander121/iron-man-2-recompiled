#include "achievements_overlay.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <imgui_internal.h>

#include <rex/kernel/title_runtime.h>
#include <rex/ui/style.h>
#include <rex/xam/achievement_manager.h>

#include "controller_glyphs.h"
#include "launcher.h"
#include "localization/achievement_text.h"
#include "localization/ui_text.h"
#include "overlay_close_button.h"
#include "overlay_rules.h"

namespace iron_man_2 {
namespace {

constexpr float kMinWidth = 420.0f;
constexpr float kMaxWidth = 560.0f;
constexpr float kMinHeight = 320.0f;
constexpr float kMaxHeight = 460.0f;
constexpr float kScrollPixelsPerSecond = 480.0f;
constexpr float kHintScale = 1.2f;
constexpr float kHintPadding = 6.0f;
constexpr ImGuiWindowFlags kWindowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

struct RowStyle {
  ImVec4 unlocked_title, unlocked_desc, locked_title, locked_desc, badge_gamerscore, row_unlocked_bg, header_text,
      progress_bar, unlocked_icon_tint, locked_icon_tint;
  ImVec2 window_padding, item_spacing;
  float icon_size = 40.0f;
  float row_rounding = 4.0f;

  explicit RowStyle(const rex::ui::AchievementsStyle& s)
      : unlocked_title(rex::ui::ToImVec4(s.unlocked_title)),
        unlocked_desc(rex::ui::ToImVec4(s.unlocked_desc)),
        locked_title(rex::ui::ToImVec4(s.locked_title)),
        locked_desc(rex::ui::ToImVec4(s.locked_desc)),
        badge_gamerscore(rex::ui::ToImVec4(s.badge_gamerscore)),
        row_unlocked_bg(rex::ui::ToImVec4(s.row_unlocked_bg)),
        header_text(rex::ui::ToImVec4(s.header_text)),
        progress_bar(rex::ui::ToImVec4(s.progress_bar)),
        unlocked_icon_tint(rex::ui::ToImVec4(s.unlocked_icon_tint)),
        locked_icon_tint(rex::ui::ToImVec4(s.locked_icon_tint)),
        window_padding(s.window_padding.x, s.window_padding.y),
        item_spacing(s.item_spacing.x, s.item_spacing.y) {}
};

void DrawHeader(const RowStyle& style, const AchievementSummary& summary) {
  ImGui::PushStyleColor(ImGuiCol_Text, style.header_text);
  ImGui::Text(Tr("%d / %d unlocked"), summary.unlocked, summary.total);
  ImGui::PopStyleColor();
  ImGui::SameLine();
  ImGui::TextColored(style.badge_gamerscore, "%dG / %dG", summary.earned_gamerscore, summary.total_gamerscore);
  ImGui::SameLine();
  ImGui::TextDisabled("%d%%", UnlockPercent(summary));

  const float fraction =
      summary.total > 0 ? static_cast<float>(summary.unlocked) / static_cast<float>(summary.total) : 0.0f;
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, style.progress_bar);
  ImGui::ProgressBar(fraction, ImVec2(-1.0f, 6.0f), "");
  ImGui::PopStyleColor();

  ImGui::TextDisabled("%s", Tr("Unlock progress is saved automatically"));
  ImGui::Separator();
  ImGui::Spacing();
}

// Splits the draw list so the row band (channel 0) renders behind the text (channel 1).
void DrawRow(const RowStyle& style, UiTexture* icon, const AchievementEntry& entry,
             ImDrawList* draw_list) {
  const rex::Achievement& a = entry.info;
  const bool unlocked = entry.unlocked;
  const std::string& description = EntryDescription(entry);
  const float pad = 4.0f;

  ImGui::PushID(static_cast<int>(a.id));
  draw_list->ChannelsSplit(2);
  draw_list->ChannelsSetCurrent(1);

  const float row_start_y = ImGui::GetCursorScreenPos().y;
  ImGui::Dummy(ImVec2(0.0f, pad * 0.5f));

  if (icon) {
    const ImVec4 tint = unlocked ? style.unlocked_icon_tint : style.locked_icon_tint;
    ImGui::ImageWithBg(icon->Ref(), ImVec2(style.icon_size, style.icon_size), ImVec2(0, 0),
                       ImVec2(1, 1), ImVec4(0, 0, 0, 0), tint);
  } else {
    ImGui::Dummy(ImVec2(style.icon_size, style.icon_size));
  }
  ImGui::SameLine();

  ImGui::BeginGroup();
  const ImVec4& title_color = unlocked ? style.unlocked_title : style.locked_title;
  ImGui::TextColored(title_color, "%s", unlocked ? "[*]" : "[ ]");
  ImGui::SameLine();
  ImGui::TextColored(style.badge_gamerscore, "%dG", static_cast<int>(a.gamerscore));
  ImGui::SameLine();
  ImGui::TextColored(title_color, "%s", a.label.c_str());
  ImGui::PushStyleColor(ImGuiCol_Text, unlocked ? style.unlocked_desc : style.locked_desc);
  ImGui::TextWrapped("%s", description.c_str());
  ImGui::PopStyleColor();
  ImGui::EndGroup();

  ImGui::Dummy(ImVec2(0.0f, pad * 0.5f));
  const float row_end_y = ImGui::GetCursorScreenPos().y;

  if (unlocked) {
    draw_list->ChannelsSetCurrent(0);
    const float x0 = ImGui::GetWindowPos().x + 2.0f;
    const float x1 = x0 + ImGui::GetWindowSize().x - 4.0f;
    draw_list->AddRectFilled(ImVec2(x0, row_start_y), ImVec2(x1, row_end_y), ImGui::GetColorU32(style.row_unlocked_bg),
                             style.row_rounding);
  }
  draw_list->ChannelsMerge();

  ImGui::Separator();
  ImGui::PopID();
}

}  // namespace

AchievementsOverlay::AchievementsOverlay(rex::ui::IUISystem& ui, rex::kernel::TitleRuntime& runtime,
                                         std::function<void()> closed)
    : ui_(ui), runtime_(runtime), closed_(std::move(closed)) {
  if (const auto xdbf = runtime_.GetTitleXDBF()) {
    for (const rex::Achievement& a : runtime_.GetAchievementManager().ListAchievements()) {
      icon_cache_.AddFromXdbf(*xdbf, a.image_id);
    }
  }
}

AchievementsOverlay::~AchievementsOverlay() {
  if (closed_) closed_();
}

void AchievementsOverlay::DrawContent(ImGuiIO& io) {
  const RowStyle style(ui_.GetStyle().achievements);
  const ImVec2 viewport = io.DisplaySize;
  ImGui::PushFont(LauncherRegularFont());
  ImGui::SetNextWindowPos(ImVec2(viewport.x * 0.5f, viewport.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(
      ImVec2(FitWindowExtent(viewport.x, kMinWidth, kMaxWidth), FitWindowExtent(viewport.y, kMinHeight, kMaxHeight)),
      ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.92f);
  if (!focused_) {
    focused_ = true;
    ImGui::SetNextWindowFocus();
  }

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, style.window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, style.item_spacing);
  if (ImGui::Begin((std::string(Tr("Achievements")) + "##overlay").c_str(), nullptr, kWindowFlags)) {
    const std::vector<AchievementEntry> achievements = ListAchievements(runtime_.GetAchievementManager());
    const float header_row_y = ImGui::GetCursorPosY();
    DrawHeader(style, Summarize(achievements));
    if (DrawOverlayCloseButton(style.progress_bar, style.window_padding.x, header_row_y, "X##close_achievements")) {
      RequestClose();
    }

    const float hint_size = ImGui::GetFontSize() * kHintScale;
    ImGui::BeginChild("##achlist", ImVec2(0.0f, -(hint_size + 2.0f * style.item_spacing.y + kHintPadding * 0.5f)),
                      false);
    if (const float axis = ImGui::GetKeyData(ImGuiKey_GamepadLStickDown)->AnalogValue -
                           ImGui::GetKeyData(ImGuiKey_GamepadLStickUp)->AnalogValue; axis != 0.0f) {
      const float target = ImGui::GetScrollY() + axis * kScrollPixelsPerSecond * io.DeltaTime;
      ImGui::SetScrollY(std::clamp(target, 0.0f, ImGui::GetScrollMaxY()));
    }
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    for (const AchievementEntry& entry : achievements) {
      DrawRow(style, icon_cache_.GetIcon(entry.info), {localization::LocalizedAchievement(entry.info), entry.unlocked},
              draw_list);
    }
    ImGui::EndChild();

    ImGui::Dummy(ImVec2(0.0f, kHintPadding * 0.5f));
    ImGui::PushFont(nullptr, hint_size);
    const std::string hint =
        std::string(Tr(PromptButtonLabel(PromptButton::kB, CurrentButtonPromptStyle()))) + "  " + Tr("Back");
    ImGui::TextColored(style.header_text, "%s", hint.c_str());
    ImGui::PopFont();
  }
  ImGui::End();
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
}

}  // namespace iron_man_2
