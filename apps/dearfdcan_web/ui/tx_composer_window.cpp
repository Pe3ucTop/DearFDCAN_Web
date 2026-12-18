// The composer: a pop-up window for one frame. It opens from the menu (TX > Send...), from "Send..." of the TX history, or with
// a frame of any table as the template (a click on the selected row); it appears at the mouse and is not part of the workspace.
#include "app_ui.h"
#include "ui/ui_common.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

void AppUI::OpenComposer(const CanMessage* tmpl, int target, int cycle_ms, const std::string& comment) {
    if (tmpl) {
        LoadMessageIntoComposer(*tmpl, target, cycle_ms, comment);   // also sets show_composer_
    } else {
        tx_target_ = (ValidDevice(target) && devices_[target].used) ? target : kTargetAllDevices;
        show_composer_ = true;
    }
    composer_appearing_ = true;
}

void AppUI::RenderComposerWindow(double now_ms) {
    if (composer_appearing_) {
        // at the mouse, kept inside the browser window
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const ImVec2 disp = ImGui::GetIO().DisplaySize;
        const bool mouse_ok = mouse.x >= 0.0f && mouse.y >= 0.0f && mouse.x < disp.x && mouse.y < disp.y;
        const ImVec2 at = mouse_ok ? ImVec2(std::min(mouse.x, std::max(0.0f, disp.x - 560.0f)), std::min(mouse.y, std::max(0.0f, disp.y - 260.0f)))
                                   : ImVec2(disp.x * 0.3f, disp.y * 0.3f);
        ImGui::SetNextWindowPos(at, ImGuiCond_Always);
        ImGui::SetNextWindowFocus();
        composer_appearing_ = false;
    }
    if (!ImGui::Begin("Send message###composer", &show_composer_, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    DeviceCombo("Send via##tx", tx_target_, "All devices with BUS ON", 260.0f);
    if (!TargetHasOpenChannel(tx_target_)) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), tx_target_ == kTargetAllDevices ? "no device is BUS ON" : "not BUS ON");
    }

    ImGui::SetNextItemWidth(110);
    ImGui::InputInt("ID (hex)", &tx_id_, 1, 16, ImGuiInputTextFlags_CharsHexadecimal);
    tx_id_ = std::clamp(tx_id_, 0, tx_is_ext_ ? 0x1FFFFFFF : 0x7FF);
    ImGui::SameLine();
    ImGui::Checkbox("EXT", &tx_is_ext_);
    ImGui::SameLine();
    ImGui::Checkbox("FD", &tx_is_fd_);
    ImGui::SameLine();
    ImGui::BeginDisabled(!tx_is_fd_);
    ImGui::Checkbox("BRS", &tx_is_brs_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(tx_is_fd_);
    ImGui::Checkbox("RTR", &tx_is_rtr_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    const int max_dlc = tx_is_fd_ ? 15 : 8;
    ImGui::SliderInt("DLC", &tx_dlc_, 0, max_dlc);
    tx_dlc_ = std::clamp(tx_dlc_, 0, max_dlc);

    const int expected_bytes = tx_is_fd_ ? CanProtocolUtils::DlcToBytes(static_cast<uint8_t>(tx_dlc_)) : std::min(tx_dlc_, 8);
    char payload_label[64];
    std::snprintf(payload_label, sizeof(payload_label), "Data (%d bytes)", expected_bytes);
    ImGui::SetNextItemWidth(420);
    ImGui::InputText(payload_label, tx_payload_, sizeof(tx_payload_));
    ImGui::SetNextItemWidth(420);
    ImGui::InputText("Comment", tx_comment_, sizeof(tx_comment_));

    ImGui::SetNextItemWidth(100);
    ImGui::InputInt("Cycle (ms)", &tx_cycle_ms_, 10, 100);
    tx_cycle_ms_ = std::max(0, tx_cycle_ms_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::InputInt("Burst", &tx_burst_count_, 1, 10);
    tx_burst_count_ = std::clamp(tx_burst_count_, 1, 1000);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Auto-inc byte", &tx_auto_inc_byte_, 1, 1);
    tx_auto_inc_byte_ = std::clamp(tx_auto_inc_byte_, -1, 63);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Index of the data byte that counts up with every frame of a burst or job (-1 = none)");

    if (ImGui::Button("Send", ImVec2(110, 0))) {
        CanMessage msg = BuildComposerMessage();
        for (int i = 0; i < tx_burst_count_; ++i) {
            TransmitSingleMessage(msg, tx_target_, i == 0, tx_cycle_ms_, tx_comment_);
            if (tx_auto_inc_byte_ >= 0 && tx_auto_inc_byte_ < static_cast<int>(msg.payload.size())) msg.payload[tx_auto_inc_byte_]++;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Send periodically", ImVec2(150, 0))) {
        PeriodicTxJob job;
        job.msg = BuildComposerMessage();
        job.target = tx_target_;
        job.cycle_ms = tx_cycle_ms_ > 0 ? tx_cycle_ms_ : 100;
        job.auto_inc_byte_index = tx_auto_inc_byte_;
        job.next_send_ms = now_ms + job.cycle_ms;
        job.comment = tx_comment_;
        periodic_jobs_.push_back(job);
        TransmitSingleMessage(job.msg, job.target, true, job.cycle_ms, job.comment);
        show_history_window_ = true;        // the job is listed there
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A periodic job with the cycle above (100 ms if 0); it is listed in the TX history");
    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(80, 0))) show_composer_ = false;
    ImGui::End();
}
