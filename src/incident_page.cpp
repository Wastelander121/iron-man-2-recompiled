#include "incident_page.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <thread>
#include <utility>

#include "imgui.h"
#include "localization/active_language.h"
#include "localization/ui_text.h"
#include "platform.h"
#include "trg/platform.h"

#include <rex/logging/log_category.h>

namespace iron_man_2 {
namespace {

constexpr float kDescriptionHeight = 112.0f;
constexpr float kPreviewHeight = 300.0f;
constexpr float kAlertTint = 0.16f, kAlertFlashTint = 0.5f;
constexpr float kAlertFlashSeconds = 0.9f;
constexpr char kDot[] = " \xC2\xB7 ";

const char* kPrivacyHeadline = "No personal user data is intentionally included.";
const char* kPrivacyNote =
    "Before anything is sent, the launcher takes addresses, user and "
    "computer names, private folders, passwords, online secrets and other players' details out of the selected log. "
    "Automatic filtering cannot promise to catch everything, so open the preview if you want to check what goes out.";

int KeepDescriptionShort(ImGuiInputTextCallbackData* data) {
  const size_t keep = BytesOfCharacters(std::string_view(data->Buf, size_t(data->BufTextLen)), kMostDescriptionCharacters);
  if (keep < size_t(data->BufTextLen)) data->DeleteChars(int(keep), data->BufTextLen - int(keep));
  return 0;
}

std::string LogDetails(const GameLog& log) {
  return LogDateText(log.written, localization::PortugueseBrazilSelected()) + kDot + LogSizeText(log.bytes);
}

void AccentText(trg::Ui& ui, const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().accent);
  ImGui::TextUnformatted(Tr(text));
  ImGui::PopStyleColor();
}

void LogRoleLine(trg::Ui& ui, LogRole role) {
  const char* text = LogRoleText(role);
  if (!text) return;
  ImGui::PushFont(nullptr, trg::layout::kTextHelp);
  AccentText(ui, text);
  ImGui::PopFont();
}

ImVec4 AlertedColor(const ImVec4& color, const ImVec4& alert, double seconds) {
  const float flash = std::max(0.0f, 1.0f - float(seconds) / kAlertFlashSeconds);
  const float t = kAlertTint + (kAlertFlashTint - kAlertTint) * flash;
  return ImVec4(color.x + (alert.x - color.x) * t, color.y + (alert.y - color.y) * t, color.z + (alert.z - color.z) * t, color.w);
}

void WarningText(trg::Ui& ui, const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().warn_dot);
  ImGui::TextWrapped("%s", Tr(text));
  ImGui::PopStyleColor();
}

float SemiboldWidth(trg::Ui& ui, const char* text) {
  ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
  const float width = ImGui::CalcTextSize(Tr(text)).x;
  ImGui::PopFont();
  return width;
}

void FactLabel(trg::Ui& ui, const char* text) {
  ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
  ImGui::TextUnformatted(Tr(text));
  ImGui::PopFont();
}

void FactValue(trg::Ui& ui, const std::string& text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().dim);
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

void DrawFactLine(trg::Ui& ui, float left, float right, float y) {
  const float top = std::floor(y);
  ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(left, top), ImVec2(right, top + 1.0f), ImGui::GetColorU32(ui.theme().border_row));
}

// The launcher's two-pair grid with the button in its empty second-row cell, flush right like the page's other buttons.
bool DrawLogFacts(trg::Ui& ui, const GameLog& log) {
  const float scale = ui.scale();
  const float padding = trg::layout::kInfoGridPadding * scale;
  const std::string written = LogDateText(log.written, localization::PortugueseBrazilSelected());
  const std::string size = LogSizeText(log.bytes);
  const float left = ImGui::GetCursorScreenPos().x;
  const float room = ImGui::GetContentRegionAvail().x;
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, padding));
  if (!ImGui::BeginTable("##selected_log", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoClip)) {
    ImGui::PopStyleVar();
    return false;
  }
  const float weights[4] = {std::max(SemiboldWidth(ui, "Selected log"), SemiboldWidth(ui, "Size")),
                            std::max(ImGui::CalcTextSize(log.name.c_str()).x, ImGui::CalcTextSize(size.c_str()).x),
                            SemiboldWidth(ui, "Last written"), ImGui::CalcTextSize(written.c_str()).x};
  for (const float weight : weights) {
    ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthStretch, std::max(weight, 1.0f));
  }
  ImGui::TableNextColumn();
  FactLabel(ui, "Selected log");
  ImGui::TableNextColumn();
  FactValue(ui, log.name);
  ImGui::TableNextColumn();
  FactLabel(ui, "Last written");
  ImGui::TableNextColumn();
  FactValue(ui, written);

  ImGui::TableNextColumn();
  const float second_row = ImGui::GetCursorScreenPos().y - padding;
  ImGui::AlignTextToFramePadding();
  FactLabel(ui, "Size");
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  FactValue(ui, size);
  ImGui::TableNextColumn();
  const ImVec2 cell = ImGui::GetCursorScreenPos();
  const float width = std::min(trg::layout::ControlColumnWidth(room, scale), left + room - cell.x);
  ImGui::SetCursorScreenPos(ImVec2(left + room - width, cell.y));
  const bool pressed = ImGui::Button(Tr("View selected log"), ImVec2(width, 0));
  ImGui::EndTable();
  ImGui::PopStyleVar();
  DrawFactLine(ui, left, left + room, second_row);
  DrawFactLine(ui, left, left + room, ImGui::GetItemRectMax().y);
  return pressed;
}

}  // namespace

IncidentPage::IncidentPage(Places places)
    : places_(std::move(places)),
      my_reports_(MyReports(places_.user_dir / kReportHistoryFile)),
      pending_store_(places_.user_dir / kPendingReportFile) {
  pending_ = pending_store_.Load();
  if (pending_ && pending_->Filed()) {
    if (const std::optional<IncidentPackage> package = PackageOf(*pending_)) {
      my_reports_.Remember(*package, {IncidentOutcome::kSent, pending_->ticket, pending_->receipt, pending_->submitted_at});
    }
  }
}

IncidentPage::~IncidentPage() {
  finding_.Cancel();
  building_.Cancel();
  sending_.Cancel();
  dumping_.Cancel();
  my_reports_.Stop();
}

void IncidentPage::Draw(trg::Ui& ui, const ReportFacts& facts) {
  if (!logs_found_ && !finding_.Active()) StartFindingLogs();
  Collect();
  if (ImGui::GetFrameCount() != std::exchange(last_drawn_frame_, ImGui::GetFrameCount()) + 1) {
    my_reports_.RefreshIfStale(ConfiguredIncidentService());
  }
  if (my_reports_.TakeNewReportRequest()) {
    scroll_to_top_ = true;
    focus_description_ = true;
  }
  if (std::exchange(scroll_to_top_, false)) ImGui::SetScrollY(0.0f);
  if (previewed_ && !(previewed_facts_ == facts)) ForgetPreview();
  const bool busy = Busy();
  if (CheckDraft(description_, !logs_.empty()) != problem_) problem_ = DraftProblem::kNone;
  AccentText(ui, kPrivacyHeadline);
  ui.Paragraph(kPrivacyNote);
  if (my_reports_.HasUpdates()) {
    const bool reply = my_reports_.HasNewReply();
    if (ui.ButtonRow(reply ? "A report has a new reply" : "A report has an update",
                     reply ? "The developer replied to one of your reports." : "Its status changed since you last looked.", "Show")) {
      my_reports_.ShowUpdate();
    }
  }
  DrawPending(ui);
  ui.Heading("1. Report the problem");
  DrawDescription(ui, busy);
  ui.Heading("2. Choose one game log");
  DrawLogs(ui, busy);
  DrawCrashReport(ui, busy);
  ui.Heading("3. Preview what will be sent");
  DrawPreview(ui, facts, busy);
  ui.Heading("4. Send");
  DrawSend(ui, facts, busy);
  ui.EndRows();
  my_reports_.Draw(ui, facts);
  ui.EndRows();
}

void IncidentPage::StartFindingLogs() {
  finding_.Start([logs_dir = places_.logs_dir, running = places_.running_log](CancelToken&) { return FindGameLogs(logs_dir, running); });
}

void IncidentPage::Collect() {
  if (std::optional<std::vector<GameLog>> found = finding_.Take()) {
    logs_ = std::move(*found);
    logs_found_ = true;
    selected_ = DefaultGameLog(logs_);
  }
  if (std::optional<Built> built = building_.Take()) {
    if (!built->package) {
      log_failed_ = true;
      bring_problem_into_view_ = true;
      logs_found_ = false;
    } else if (built->send_when_built) {
      dump_problem_ = built->dump_problem;
      StartSending(built->package);
    } else {
      dump_problem_ = built->dump_problem;
      previewed_ = built->package;
      previewed_facts_ = built->facts;
      preview_text_ = IncidentPreviewText(*previewed_);
      reconfirm_ = false;
    }
  }
  if (std::optional<Delivered> delivered = sending_.Take()) {
    result_ = delivered->receipt;
    sent_package_ = delivered->package;
    bring_result_into_view_ = true;
    pending_ = pending_store_.Load();
    if (result_->capabilities_changed) {
      ForgetPreview();
      reconfirm_ = true;
    } else if (result_->outcome == IncidentOutcome::kSent) {
      sent_report_remembered_ = my_reports_.Remember(*delivered->package, *result_);
      description_[0] = '\0';
      ForgetPreview();
    } else if (result_->dump == DumpUpload::kChanged) {
      // The player agreed to one file; a changed one needs a new preview, and with it a new report.
      ForgetPreview();
      dump_problem_ = DumpProblem::kChanged;
    }
  }
  if (std::optional<DumpUpload> dumped = dumping_.Take()) {
    if (result_) result_->dump = *dumped;
    pending_ = pending_store_.Load();
    dump_retried_ = true;
    bring_result_into_view_ = true;
  }
}

void IncidentPage::ForgetPreview() {
  building_.Cancel();
  previewed_.reset();
  unfinished_.reset();
  preview_text_.clear();
  log_failed_ = false;
  dump_problem_ = DumpProblem::kNone;
}

bool IncidentPage::AcceptDraft() {
  problem_ = CheckDraft(description_, !logs_.empty());
  problem_time_ = ImGui::GetTime();
  bring_problem_into_view_ = problem_ != DraftProblem::kNone;
  return problem_ == DraftProblem::kNone;
}

void IncidentPage::StartBuilding(const ReportFacts& facts, bool send_when_built) {
  if (building_.Active() || logs_.empty() || selected_ >= logs_.size()) return;
  log_failed_ = false;
  IncidentServiceConfig config = ConfiguredIncidentService();
  config.log = [](const std::string& line) { REXLOG_INFO("{}", line); };
  building_.Start([description = std::string(description_), log = logs_[selected_], facts, attach = attach_crash_dump_, config,
                   folders = places_.install_folders, user_dir = places_.user_dir, send_when_built](CancelToken& cancel) {
    Built built;
    built.facts = facts;
    built.send_when_built = send_when_built;
    const PrivateFacts private_facts = GatherPrivateFacts(folders, user_dir);
    if (cancel.Cancelled()) return built;
    // The preview shows what this service takes, so it is asked first. No report goes with the question.
    std::optional<ServiceCapabilities> service;
    if (!config.url.empty()) {
      IncidentCallOptions probe;
      probe.cancel = &cancel;
      service = ProbeServiceCapabilities(config, user_dir, probe);
    }
    if (cancel.Cancelled()) return built;
    std::optional<IncidentPackage> package = BuildIncidentPackage(description, log, facts, private_facts, attach, &built.dump_problem,
                                                                  service ? &*service : nullptr);
    if (package) built.package = std::make_shared<const IncidentPackage>(std::move(*package));
    return built;
  });
}

void IncidentPage::StartSending(std::shared_ptr<const IncidentPackage> package) {
  IncidentServiceConfig config = ConfiguredIncidentService();
  if (config.url.empty() || !package) return;
  config.log = [](const std::string& line) { REXLOG_INFO("{}", line); };
  result_.reset();
  dump_retried_ = false;
  progress_->sent = 0;
  progress_->total = package->dump ? package->dump->bytes : 0;
  unfinished_ = package;
  bring_result_into_view_ = true;
  sending_.Start([config, package, store = &pending_store_, user_dir = places_.user_dir, progress = progress_](CancelToken& cancel) {
    IncidentCallOptions options;
    options.cancel = &cancel;
    options.progress = [progress](uint64_t sent, uint64_t total) {
      progress->sent = sent;
      progress->total = total;
    };
    Delivered delivered;
    delivered.package = package;
    delivered.receipt = FileIncidentDurably(config, user_dir, *store, *package, options);
    return delivered;
  });
}

void IncidentPage::TogglePreview(const ReportFacts& facts) {
  if (previewed_) {
    ForgetPreview();
    return;
  }
  if (!AcceptDraft()) return;
  StartBuilding(facts, false);
}

void IncidentPage::Send(const ReportFacts& facts) {
  if (ConfiguredIncidentService().url.empty() || Busy() || building_.Active()) return;
  if (!AcceptDraft()) return;
  if (reconfirm_ && !previewed_) {
    StartBuilding(facts, false);
    return;
  }
  if (previewed_) StartSending(previewed_);
  else if (unfinished_) StartSending(unfinished_);
  else StartBuilding(facts, true);
}

void IncidentPage::CancelSending() {
  sending_.Cancel();
  dumping_.Cancel();
  IncidentReceipt cancelled;
  cancelled.outcome = IncidentOutcome::kCancelled;
  result_ = cancelled;
  bring_result_into_view_ = true;
}

void IncidentPage::RetryCrashDump() {
  IncidentServiceConfig config = ConfiguredIncidentService();
  if (config.url.empty() || dumping_.Active() || !result_ || !sent_package_ || !sent_package_->dump) return;
  config.log = [](const std::string& line) { REXLOG_INFO("{}", line); };
  TrackedReport report;
  report.ticket = result_->ticket;
  report.receipt = result_->credential;
  progress_->sent = 0;
  progress_->total = sent_package_->dump->bytes;
  dumping_.Start([config, package = sent_package_, report, store = &pending_store_, user_dir = places_.user_dir,
                  progress = progress_](CancelToken& cancel) {
    IncidentCallOptions options;
    options.cancel = &cancel;
    options.progress = [progress](uint64_t sent, uint64_t total) {
      progress->sent = sent;
      progress->total = total;
    };
    return SendCrashDumpDurably(config, user_dir, *store, *package, report, options);
  });
}

void IncidentPage::DiscardPending() {
  pending_store_.Clear();
  pending_.reset();
}

void IncidentPage::ResumePending() {
  if (!pending_ || Busy() || building_.Active() || ConfiguredIncidentService().url.empty()) return;
  const std::optional<IncidentPackage> restored = PackageOf(*pending_);
  if (!restored) {
    DiscardPending();
    return;
  }
  auto package = std::make_shared<const IncidentPackage>(*restored);
  if (!pending_->Filed()) {
    StartSending(package);
    return;
  }
  IncidentReceipt filed;
  filed.outcome = IncidentOutcome::kSent;
  filed.ticket = pending_->ticket;
  filed.credential = pending_->receipt;
  filed.submitted_at = pending_->submitted_at;
  filed.dump = DumpUpload::kFailed;
  result_ = filed;
  sent_package_ = package;
  bring_result_into_view_ = true;
  RetryCrashDump();
}

void IncidentPage::DrawPending(trg::Ui& ui) {
  if (!pending_ || Busy() || unfinished_) return;
  const bool filed = pending_->Filed();
  if (filed && result_ && result_->outcome == IncidentOutcome::kSent && result_->ticket == pending_->ticket) return;
  ui.StatusCard(trg::Status::kAttention, filed ? "A crash report was not fully sent" : "An earlier report was not finished",
                filed ? "The report itself was sent. Sending the crash report again continues where it stopped and does not create a second report."
                      : "It may or may not have reached the service. Sending it again uses the same report and does not create a second one.");
  ui.Spacer(4);
  const bool configured = !ConfiguredIncidentService().url.empty();
  ImGui::BeginDisabled(!configured || building_.Active());
  if (ImGui::Button(Tr(filed ? "Send crash report again" : "Resume sending"))) ResumePending();
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(Tr("Discard"))) DiscardPending();
  if (!filed) {
    const auto description = std::find_if(pending_->fields.begin(), pending_->fields.end(), [](const auto& field) { return field.first == "description"; });
    if (description != pending_->fields.end()) FactValue(ui, ReportPreview(description->second));
  }
  ui.Spacer(4);
}

void IncidentPage::DrawDescription(trg::Ui& ui, bool busy) {
  const bool too_short = problem_ == DraftProblem::kDescriptionTooShort;
  if ((too_short && std::exchange(bring_problem_into_view_, false)) || std::exchange(focus_description_, false)) {
    ImGui::SetKeyboardFocusHere();
  }
  const ImVec4 frame = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
  ImGui::BeginDisabled(busy);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, too_short ? AlertedColor(frame, ui.theme().warn_dot, ImGui::GetTime() - problem_time_) : frame);
  const ImGuiInputTextFlags flags = ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_CallbackEdit;
  if (ImGui::InputTextMultiline("##description", description_, sizeof(description_),
                                ImVec2(-FLT_MIN, kDescriptionHeight * ui.scale()), flags, KeepDescriptionShort)) {
    ForgetPreview();
  }
  ImGui::PopStyleColor();
  ImGui::EndDisabled();
  const size_t used = CountCharacters(description_);
  const std::string counter = std::to_string(used) + " / " + std::to_string(kMostDescriptionCharacters);
  ImGui::PushFont(nullptr, trg::layout::kTextHelp);
  ImGui::TextColored(used >= kMostDescriptionCharacters ? ui.theme().warn_dot : ui.theme().dim, "%s", counter.c_str());
  if (too_short) {
    ImGui::SameLine();
    ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Please describe the problem, minimum 10 characters"));
  }
  ImGui::PopFont();
  ui.Help("What were you doing, what went wrong, and does it happen every time?");
}

void IncidentPage::DrawLogs(trg::Ui& ui, bool busy) {
  if (!logs_found_) {
    ui.Paragraph("Looking for the game logs...");
    return;
  }
  if (logs_.empty()) {
    ui.Paragraph("No game log is available yet, so a report cannot be sent. Start the game once and try again. "
                 "Logs from crashes and startup failures are always kept.");
    if (problem_ == DraftProblem::kNoLog) {
      if (std::exchange(bring_problem_into_view_, false)) ImGui::SetScrollHereY();
      WarningText(ui, "There is no game log to send.");
    }
    return;
  }
  ui.Help("The newest logs of the game, most recent first. Only the one you choose is sent.");
  for (size_t i = 0; i < logs_.size(); ++i) {
    const std::string details = LogDetails(logs_[i]);
    ui.RowLeft(logs_[i].name.c_str(), details.c_str());
    LogRoleLine(ui, logs_[i].role);
    ui.RowControl();
    ImGui::PushID(int(i));
    ImGui::BeginDisabled(busy);
    ImGui::AlignTextToFramePadding();
    if (ImGui::RadioButton(Tr("Send this log"), selected_ == i) && selected_ != i) {
      selected_ = i;
      ForgetPreview();
    }
    ImGui::EndDisabled();
    ImGui::PopID();
  }
  ui.EndRows();
  if (log_failed_) {
    if (std::exchange(bring_problem_into_view_, false)) ImGui::SetScrollHereY();
    WarningText(ui, "That log could not be read. Choose another one and try again.");
  }
  const GameLog& log = logs_[selected_];
  if (DrawLogFacts(ui, log)) trg::OpenUrl(Utf8(log.path));
}

void IncidentPage::DrawCrashReport(trg::Ui& ui, bool busy) {
  if (!logs_found_ || logs_.empty()) return;
  ui.RowLeft("Attach crash report", "Only if the game crashed during the selected session. Off unless you turn it on.");
  ui.RowControl();
  ImGui::BeginDisabled(busy);
  ImGui::AlignTextToFramePadding();
  if (ImGui::Checkbox((std::string(Tr("Attach crash report")) + "##attach_crash_dump").c_str(), &attach_crash_dump_)) ForgetPreview();
  ImGui::EndDisabled();
  ui.EndRows();
  if (attach_crash_dump_) {
    WarningText(ui, "A crash report holds program memory and a list of loaded files. It is not privacy-filtered. "
                    "It is sent only with this box ticked, for the selected session only.");
    if (previewed_ && dump_problem_ != DumpProblem::kNone) {
      if (const char* text = DumpProblemText(dump_problem_)) WarningText(ui, text);
    }
  }
}

void IncidentPage::DrawPreview(trg::Ui& ui, const ReportFacts& facts, bool busy) {
  const bool building = building_.Active();
  ImGui::BeginDisabled(busy || (building && !previewed_));
  const bool clicked = ui.ButtonRow("Preview", "Shows exactly what will be sent, after the privacy filter.",
                                    building && !previewed_ ? "Preparing..." : PreviewButtonText(previewed_ != nullptr));
  ImGui::EndDisabled();
  if (clicked) TogglePreview(facts);
  ui.EndRows();
  if (previewed_) {
    // ReadOnly: ImGui never writes to the text it is given.
    ImGui::InputTextMultiline("##preview", preview_text_.data(), preview_text_.size() + 1,
                              ImVec2(-FLT_MIN, kPreviewHeight * ui.scale()), ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
  }
}

void IncidentPage::DrawSend(trg::Ui& ui, const ReportFacts& facts, bool busy) {
  if (ConfiguredIncidentService().url.empty()) {
    ui.Help("The bug report service is not configured.");
    return;
  }
  const bool preparing = building_.Active();
  ImGui::BeginDisabled(busy || preparing);
  const bool clicked = ui.ButtonRow("Send report", "Sends the selected log after the privacy filter is applied.",
                                    busy ? "Sending..." : "Send report", true);
  ImGui::EndDisabled();
  if (clicked) Send(facts);
  ui.EndRows();
  if (busy) {
    if (ImGui::Button(Tr("Cancel sending"))) CancelSending();
  }
  DrawResult(ui);
  if (std::exchange(bring_result_into_view_, false)) ImGui::SetScrollHereY(1.0f);
}

void IncidentPage::DrawProgress(trg::Ui& ui) {
  const uint64_t total = progress_->total.load();
  if (total == 0) {
    ui.StatusCard(trg::Status::kBusy, "Sending your report...", "This takes a few seconds.");
    return;
  }
  const uint64_t sent = std::min(progress_->sent.load(), total);
  const float fraction = float(double(sent) / double(total));
  const std::string title = std::string(Tr("Sending your report and the crash report...")) + " " + std::to_string(int(fraction * 100.0f)) + "%";
  ui.StatusCard(trg::Status::kBusy, title.c_str(), "", fraction);
}

void IncidentPage::DrawResult(trg::Ui& ui) {
  if (Busy()) {
    ui.Spacer(4);
    DrawProgress(ui);
    return;
  }
  if (!result_) return;
  ui.Spacer(4);
  switch (result_->outcome) {
    case IncidentOutcome::kSent: {
      const std::string id = std::string(Tr("Report ID:")) + " " + result_->ticket;
      const bool attached = result_->dump == DumpUpload::kStored;
      const bool dump_problem = result_->dump != DumpUpload::kNotRequested && !attached;
      ui.StatusCard(dump_problem ? trg::Status::kAttention : trg::Status::kReady,
                    dump_problem ? "Report sent, but the crash report was not sent" : "Report sent successfully", id.c_str());
      ui.Spacer(4);
      if (ImGui::Button(Tr("Copy report ID"))) {
        ImGui::SetClipboardText(result_->ticket.c_str());
        ui.SetStatus("Report ID copied.");
      }
      if (!sent_report_remembered_) ui.Help("The report was sent, but it could not be added to My reports on this PC.");
      if (attached) ui.Help("The crash report was sent with it.");
      if (dump_problem) {
        switch (result_->dump) {
          case DumpUpload::kChanged:
            ui.Help("The crash report changed after the report was created, so it cannot be attached. The report itself was kept and is not sent again.");
            break;
          case DumpUpload::kNotSupported: ui.Help("The online service cannot take crash reports yet. The report itself was sent."); break;
          case DumpUpload::kCancelled: ui.Help("Sending the crash report was cancelled. The report itself was sent."); break;
          default: ui.Help("The crash report could not be sent. The report itself is saved and can be looked up."); break;
        }
        const bool retryable = result_->dump != DumpUpload::kChanged && result_->dump != DumpUpload::kNotSupported;
        if (retryable && sent_package_ && sent_package_->dump && ImGui::Button(Tr("Send crash report again"))) RetryCrashDump();
        if (dump_retried_ && result_->dump == DumpUpload::kStored) ui.Help("The crash report was sent.");
      }
      break;
    }
    case IncidentOutcome::kRecentLimit:
    case IncidentOutcome::kDailyLimit:
      ui.StatusCard(trg::Status::kAttention, IncidentLimitTitle(result_->outcome), "Please try again later");
      break;
    case IncidentOutcome::kUnreachable:
      ui.StatusCard(trg::Status::kAttention, "Cannot reach the online service",
                    "Check your connection and press Send report again; your text is kept.");
      break;
    case IncidentOutcome::kCancelled:
      ui.StatusCard(trg::Status::kAttention, "Sending was cancelled",
                    "Nothing is lost: press Send report again to continue. It will not create a second report.");
      break;
    case IncidentOutcome::kRefused:
      if (result_->capabilities_changed) {
        ui.StatusCard(trg::Status::kAttention, "The online service changed what it accepts",
                      "Open the preview again to check what will be sent, then send the report.");
      } else if (result_->dump == DumpUpload::kChanged) {
        ui.StatusCard(trg::Status::kAttention, "The crash report changed after the preview",
                      "Open the preview again to check it, then send the report.");
      } else {
        ui.StatusCard(trg::Status::kAttention, "The report was not accepted",
                      "Change the description or choose another log, then send it again.");
      }
      break;
    case IncidentOutcome::kNotSupported:
      ui.StatusCard(trg::Status::kAttention, "The online service cannot take reports yet",
                    "Direct reports need a newer online service. Your text is kept; try again after the service is updated.");
      break;
    case IncidentOutcome::kServiceError:
      ui.StatusCard(trg::Status::kAttention, "The online service could not take the report",
                    "This is not your fault. Try again in a few minutes; your text is kept.");
      break;
  }
}

}  // namespace iron_man_2
