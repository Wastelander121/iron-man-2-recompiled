#include "updater/update_ui.h"

#include <algorithm>
#include <cfloat>
#include <string>

#include <imgui.h>

#include "localization/ui_text.h"
#include "trg/platform.h"

namespace trg::update {

using iron_man_2::Tr;
using iron_man_2::TrMessage;

namespace {

constexpr size_t kBannerNotesBytes = 240;

bool Visible(const UpdateSnapshot& snapshot) {
  switch (snapshot.state) {
    case UpdateState::kAvailable:
    case UpdateState::kDownloading:
    case UpdateState::kVerifying:
    case UpdateState::kPreparing:
    case UpdateState::kReadyToRestart:
    case UpdateState::kCancelled:
    case UpdateState::kFailed:
    case UpdateState::kRecoveryAvailable:
    case UpdateState::kRecoveryFailed:
      return true;
    case UpdateState::kChecking:
      return snapshot.manual_check;
    default:
      return false;
  }
}

std::string ShortNotes(const std::string& notes) {
  if (notes.size() <= kBannerNotesBytes) {
    return notes;
  }
  size_t cut = kBannerNotesBytes;
  while (cut > 0 && (static_cast<unsigned char>(notes[cut]) & 0xc0) == 0x80) {
    --cut;
  }
  return notes.substr(0, cut) + "...";
}

void Text(const char* text, float size, ImFont* font, const ImVec4& color) {
  ImGui::PushFont(font, size);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

void WrappedText(const std::string& text, float size, ImFont* font, const ImVec4& color, float width) {
  ImGui::PushFont(font, size);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::PushTextWrapPos(width);
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

bool ActionButton(const char* label, const trg::Theme& theme, float scale, const ImVec2& size) {
  trg::PushActionButton(theme, scale);
  const bool clicked = ImGui::Button(label, size);
  trg::PopActionButton();
  return clicked;
}

// Two buttons side by side, or one across the banner.
UpdateUiAction ButtonRow(const char* primary, UpdateUiAction primary_action, const char* secondary,
                         UpdateUiAction secondary_action, const trg::Theme& theme, float scale, float height) {
  UpdateUiAction action = UpdateUiAction::kNone;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float half = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
  if (primary && ActionButton(primary, theme, scale, ImVec2(secondary ? half : -FLT_MIN, height))) {
    action = primary_action;
  }
  if (secondary) {
    if (primary) {
      ImGui::SameLine();
    }
    if (ImGui::Button(secondary, ImVec2(-FLT_MIN, height))) {
      action = secondary_action;
    }
  }
  return action;
}

}  // namespace

std::string FormatUpdateBytes(std::uint64_t bytes) {
  const std::uint64_t tenths = (bytes * 10 + (1ull << 19)) >> 20;
  return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " MB";
}

UpdateUiAction DrawUpdateBanner(const UpdateSnapshot& snapshot, const trg::Theme& theme, const trg::Fonts& fonts) {
  if (!Visible(snapshot)) {
    return UpdateUiAction::kNone;
  }

  const float base_size = fonts.size > 0.0f ? fonts.size : 18.0f;
  ImFont* base = fonts.regular ? fonts.regular : ImGui::GetFont();
  ImGui::PushFont(base, base_size);
  const float s = std::max(0.75f, ImGui::GetFontSize() / base_size);
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const float header = std::clamp(viewport->Size.y * 0.2f, 120.0f * s, 190.0f * s);
  const float width = std::min(std::max(viewport->Size.x * 0.42f, 260.0f * s), 400.0f * s);
  const float padding = 14.0f * s;
  const ImVec2 position(viewport->Pos.x + viewport->Size.x - width - 22.0f * s,
                        viewport->Pos.y + std::max(8.0f * s, (header - 104.0f * s) * 0.5f));

  // Part of TRG's window: Tab and a controller cannot reach a window of its own.
  ImGui::Begin("##trg_launcher");
  ImGui::SetCursorScreenPos(position);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, 8.0f * s));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f * s);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f * s);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 2.0f * s));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(theme.panel.x, theme.panel.y, theme.panel.z, 0.96f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(theme.accent.x, theme.accent.y, theme.accent.z, 0.55f));
  ImGui::PushStyleColor(ImGuiCol_Text, theme.text);
  ImGui::PushStyleColor(ImGuiCol_TextLink, theme.link);
  ImGui::BeginChild("##trg_update_banner", ImVec2(width, 0.0f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

  ImFont* semibold = fonts.semibold ? fonts.semibold : base;
  ImFont* regular = fonts.regular ? fonts.regular : base;
  const float title_size = 16.0f * s;
  const float body_size = 13.0f * s;
  const float button_height = 28.0f * s;
  const float wrap_width = width - padding * 2.0f;
  UpdateUiAction action = UpdateUiAction::kNone;
  std::string title;
  std::string detail;

  switch (snapshot.state) {
    case UpdateState::kChecking:
      title = Tr("Checking for updates");
      break;
    case UpdateState::kAvailable:
      title = Tr("Update available");
      break;
    case UpdateState::kDownloading:
      title = Tr("Downloading update");
      break;
    case UpdateState::kVerifying:
      title = Tr("Verifying update");
      break;
    case UpdateState::kPreparing:
      title = Tr("Preparing update");
      break;
    case UpdateState::kReadyToRestart:
      title = Tr("Update ready");
      break;
    case UpdateState::kCancelled:
      title = Tr("Update cancelled");
      break;
    case UpdateState::kFailed:
      title = snapshot.retry_check ? Tr("Update check failed") : Tr("Update failed");
      break;
    case UpdateState::kRecoveryAvailable:
      title = Tr("Interrupted update");
      break;
    case UpdateState::kRecoveryFailed:
      title = Tr("Update recovery failed");
      break;
    default:
      break;
  }

  const bool show_link = !snapshot.release_url.empty() && snapshot.state != UpdateState::kChecking;
  if (show_link) {
    ImGui::PushFont(semibold, title_size);
    ImGui::TextUnformatted(title.c_str());
    ImGui::PopFont();
    ImGui::PushFont(regular, 11.5f * s);
    const float link_width = ImGui::CalcTextSize(Tr("Release page")).x;
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(padding, width - padding - link_width));
    if (ImGui::TextLink(Tr("Release page"))) {
      trg::OpenUrl(snapshot.release_url);
    }
    ImGui::PopFont();
  } else {
    Text(title.c_str(), title_size, semibold, theme.text);
  }

  if (snapshot.state == UpdateState::kChecking) {
    WrappedText(Tr("Contacting GitHub..."), body_size, regular, theme.dim, wrap_width);
  } else if (snapshot.state == UpdateState::kAvailable) {
    detail = Tr("Version ") + snapshot.latest_version + Tr(" is available") + " (" +
             (snapshot.stable_channel ? Tr("stable") : Tr("pre-release")) + ")";
    WrappedText(detail, body_size, regular, theme.dim, wrap_width);
    detail = Tr("You are using ") + snapshot.current_version;
    WrappedText(detail, body_size, regular, theme.dim, wrap_width);
    if (snapshot.bytes_total > 0) {
      WrappedText(Tr("Download size: ") + FormatUpdateBytes(snapshot.bytes_total), body_size, regular, theme.dim,
                  wrap_width);
    }
    if (!snapshot.release_notes.empty()) {
      ImGui::Dummy(ImVec2(0.0f, 2.0f * s));
      WrappedText(ShortNotes(snapshot.release_notes), body_size, regular, theme.text, wrap_width);
    }
    ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
    if (snapshot.install_supported) {
      if (ActionButton(Tr("UPDATE NOW"), theme, s, ImVec2(-FLT_MIN, button_height))) {
        action = UpdateUiAction::kDownload;
      }
    } else {
      WrappedText(snapshot.install_unsupported_reason.empty() ? std::string(Tr("Automatic installation is not available."))
                                                              : TrMessage(snapshot.install_unsupported_reason),
                  body_size, regular, theme.dim, wrap_width);
    }
  } else if (snapshot.state == UpdateState::kDownloading || snapshot.state == UpdateState::kVerifying ||
             snapshot.state == UpdateState::kPreparing) {
    const bool known = snapshot.progress >= 0.0f;
    const int percent = int(std::clamp(snapshot.progress, 0.0f, 1.0f) * 100.0f + 0.5f);
    if (snapshot.state == UpdateState::kDownloading) {
      detail = known && snapshot.bytes_total > 0
                   ? FormatUpdateBytes(snapshot.bytes_received) + " / " + FormatUpdateBytes(snapshot.bytes_total) +
                         " (" + std::to_string(percent) + "%)"
                   : std::string(Tr("Connecting..."));
    } else if (snapshot.state == UpdateState::kVerifying) {
      detail = Tr("Checking the SHA-256 checksum.");
    } else {
      detail = Tr("Unpacking and checking the files.");
    }
    WrappedText(detail, body_size, regular, theme.dim, wrap_width);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, theme.accent);
    ImGui::ProgressBar(known ? std::clamp(snapshot.progress, 0.0f, 1.0f) : float(-ImGui::GetTime() * 0.8),
                       ImVec2(-FLT_MIN, 6.0f * s), "");
    ImGui::PopStyleColor();
    if (snapshot.cancel_available) {
      ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
      action = ButtonRow(nullptr, UpdateUiAction::kNone, Tr("CANCEL"), UpdateUiAction::kCancel, theme, s,
                         button_height);
    }
  } else if (snapshot.state == UpdateState::kReadyToRestart) {
    detail = Tr("Version ") + snapshot.latest_version + Tr(" is ready. The launcher will restart.");
    WrappedText(detail, body_size, regular, theme.dim, wrap_width);
    WrappedText(Tr("Your saves, settings and game files are kept."), body_size, regular, theme.dim, wrap_width);
    ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
    action = ButtonRow(Tr("RESTART TO UPDATE"), UpdateUiAction::kRestart,
                       snapshot.cancel_available ? Tr("CANCEL") : nullptr, UpdateUiAction::kCancel, theme, s,
                       button_height);
  } else if (snapshot.state == UpdateState::kCancelled) {
    WrappedText(Tr("The download was cancelled. Nothing was changed."), body_size, regular, theme.dim, wrap_width);
    ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
    if (ActionButton(Tr("RETRY"), theme, s, ImVec2(-FLT_MIN, button_height))) {
      action = UpdateUiAction::kRetry;
    }
  } else if (snapshot.state == UpdateState::kRecoveryAvailable || snapshot.state == UpdateState::kRecoveryFailed) {
    WrappedText(TrMessage(snapshot.error), body_size, regular, theme.dim, wrap_width);
    if (snapshot.state == UpdateState::kRecoveryAvailable) {
      ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
      if (ActionButton(Tr("RESTORE PREVIOUS VERSION"), theme, s, ImVec2(-FLT_MIN, button_height))) {
        action = UpdateUiAction::kRecover;
      }
    }
  } else if (snapshot.state == UpdateState::kFailed) {
    WrappedText(snapshot.retry_check ? std::string(Tr("Check your connection and try again.")) : TrMessage(snapshot.error), body_size, regular,
                theme.dim, wrap_width);
    if (snapshot.retry_available) {
      ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
      if (ActionButton(Tr("RETRY"), theme, s, ImVec2(-FLT_MIN, button_height))) {
        action = UpdateUiAction::kRetry;
      }
    }
  }

  ImGui::EndChild();
  ImGui::PopStyleColor(4);
  ImGui::PopStyleVar(5);
  ImGui::End();
  ImGui::PopFont();
  return action;
}

}  // namespace trg::update
