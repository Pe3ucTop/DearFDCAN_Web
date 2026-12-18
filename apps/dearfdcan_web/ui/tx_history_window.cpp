// Workspace window "TX history": the frames sent from the composer (one row per frame and adapter, with how often it went) and,
// below, the periodic jobs. Both tables have the columns of the RX windows; a row's context menu sends it again, removes it, and
// switches a job on or off.
#include "app_ui.h"
#include "ui/ui_common.h"
#include "imgui.h"

namespace {

// What the context menus asked for; applied after the table is drawn (the rows point into the vectors)
struct TxHistoryAction {
    enum Kind { NONE, RESEND, REMOVE, TOGGLE_JOB, SHOT_JOB, REMOVE_JOB } kind = NONE;
    size_t index = 0;
};
TxHistoryAction g_action;

void HistoryContext(AppUI&, const FrameRow& row) {
    ImGui::Separator();
    if (ImGui::MenuItem("Send again")) g_action = {TxHistoryAction::RESEND, row.index};
    if (ImGui::MenuItem("Remove")) g_action = {TxHistoryAction::REMOVE, row.index};
}

void JobContext(AppUI&, const FrameRow& row) {
    ImGui::Separator();
    if (ImGui::MenuItem(row.dir == 'P' ? "Pause" : "Resume")) g_action = {TxHistoryAction::TOGGLE_JOB, row.index};
    if (ImGui::MenuItem("Send once now")) g_action = {TxHistoryAction::SHOT_JOB, row.index};
    if (ImGui::MenuItem("Remove")) g_action = {TxHistoryAction::REMOVE_JOB, row.index};
}

}  // namespace

void AppUI::RenderTxHistoryWindow(double now_ms) {
    (void)now_ms;
    if (!ImGui::Begin("TX history###txhistory", &show_history_window_)) {
        ImGui::End();
        return;
    }
    KeepBelowDevicePanel();

    if (ImGui::SmallButton("Send...")) OpenComposer(nullptr, tx_target_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Compose a new frame (a click on a selected frame in any table takes it as the template)");
    ImGui::SameLine();
    ImGui::TextDisabled("%zu sent, %zu periodic", tx_history_.size(), periodic_jobs_.size());
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        tx_history_.clear();
        history_sel_ = 0;
    }

    g_action = TxHistoryAction();
    const float jobs_h = periodic_jobs_.empty() ? 0.0f
                       : std::min(ImGui::GetContentRegionAvail().y * 0.45f,
                                  ImGui::GetFrameHeightWithSpacing() * static_cast<float>(periodic_jobs_.size() + 3));

    std::vector<FrameRow> rows;
    rows.reserve(tx_history_.size());
    for (size_t i = 0; i < tx_history_.size(); ++i) {
        const TxHistoryEntry& h = tx_history_[i];
        FrameRow r;
        r.msg = &h.msg;
        r.time_ms = h.last_sent_sec * 1000.0;
        r.dev = h.target;
        r.dir = 'T';
        r.count = h.sent_count;
        r.cycle_ms = h.cycle_time_ms;
        r.info = &h.comment;
        r.key = i + 1;
        r.index = i;
        rows.push_back(r);
    }
    ImGui::BeginChild("##sent", ImVec2(0.0f, -jobs_h));
    FrameTableResult res = FrameTable("txhistory", rows, history_sel_, false, 'T', nullptr, false, HistoryContext);
    ImGui::EndChild();
    if (res.use_as_template && res.row >= 0) {
        const TxHistoryEntry& h = tx_history_[rows[static_cast<size_t>(res.row)].index];
        OpenComposer(&h.msg, h.target, h.cycle_time_ms, h.comment);
    }

    if (!periodic_jobs_.empty()) {
        ImGui::SeparatorText("Periodic jobs");
        std::vector<FrameRow> jobs;
        for (size_t i = 0; i < periodic_jobs_.size(); ++i) {
            const PeriodicTxJob& j = periodic_jobs_[i];
            FrameRow r;
            r.msg = &j.msg;
            r.dev = j.target;
            r.dir = j.enabled ? 'P' : 'p';
            r.count = j.tx_count;
            r.cycle_ms = j.cycle_ms;
            r.info = &j.comment;
            r.key = i + 1;
            r.index = i;
            jobs.push_back(r);
        }
        res = FrameTable("txjobs", jobs, jobs_sel_, false, 'i', nullptr, false, JobContext);
        if (res.use_as_template && res.row >= 0) {
            const PeriodicTxJob& j = periodic_jobs_[jobs[static_cast<size_t>(res.row)].index];
            OpenComposer(&j.msg, j.target, j.cycle_ms, j.comment);
        }
    }

    switch (g_action.kind) {
        case TxHistoryAction::RESEND:
            if (g_action.index < tx_history_.size()) {
                const TxHistoryEntry h = tx_history_[g_action.index];
                TransmitSingleMessage(h.msg, h.target, true, h.cycle_time_ms, h.comment);
            }
            break;
        case TxHistoryAction::REMOVE:
            if (g_action.index < tx_history_.size()) tx_history_.erase(tx_history_.begin() + static_cast<long>(g_action.index));
            history_sel_ = 0;
            break;
        case TxHistoryAction::TOGGLE_JOB:
            if (g_action.index < periodic_jobs_.size()) periodic_jobs_[g_action.index].enabled = !periodic_jobs_[g_action.index].enabled;
            break;
        case TxHistoryAction::SHOT_JOB:
            if (g_action.index < periodic_jobs_.size()) {
                PeriodicTxJob& j = periodic_jobs_[g_action.index];
                TransmitSingleMessage(j.msg, j.target, false);
                ++j.tx_count;
            }
            break;
        case TxHistoryAction::REMOVE_JOB:
            if (g_action.index < periodic_jobs_.size()) periodic_jobs_.erase(periodic_jobs_.begin() + static_cast<long>(g_action.index));
            jobs_sel_ = 0;
            break;
        default:
            break;
    }
    ImGui::End();
}
