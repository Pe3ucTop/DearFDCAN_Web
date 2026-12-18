// Workspace window "RX": every frame in the order it arrived (received frames, tx echoes, error reports of the adapters)
#include "app_ui.h"
#include "ui/ui_common.h"
#include "webusb_bridge.h"
#include "imgui.h"

void AppUI::RenderRxTraceWindow() {
    if (!ImGui::Begin("RX###rx", &show_trace_window_)) {
        ImGui::End();
        return;
    }
    KeepBelowDevicePanel();

    if (ImGui::Checkbox("Pause", &trace_paused_)) WebUsbBridge::GetInstance().SetTraceEnabled(!trace_paused_);
    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &trace_autoscroll_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::InputInt("ID (-1 = all)", &trace_filter_id_, 1, 16);
    if (trace_filter_id_ < -1) trace_filter_id_ = -1;
    if (show_dev_column_) {
        ImGui::SameLine();
        DeviceCombo("##tracefilter", trace_filter_dev_, "All devices", 150.0f);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu frames", rx_trace_.size());
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        rx_trace_.clear();
        WebUsbBridge::GetInstance().ClearTrace();
        trace_sel_ = 0;
    }

    // The rows refer to the entries of rx_trace_ (it does not change while the window is drawn)
    std::vector<FrameRow> rows;
    rows.reserve(rx_trace_.size());
    for (const TraceEntry& e : rx_trace_) {
        const CanMessage& m = e.msg;
        if (trace_filter_id_ >= 0 && static_cast<int>(m.id) != trace_filter_id_) continue;
        if (trace_filter_dev_ >= 0 && m.dev != trace_filter_dev_) continue;
        FrameRow r;
        r.msg = &m;
        r.time_ms = e.timestamp_sec * 1000.0;
        r.dev = m.dev;
        r.dir = m.is_error ? 'E' : (m.is_tx_echo ? 'T' : 'R');
        // the frame's time in µs, its ID and its adapter: the same frame keeps its key while it is in the trace
        r.key = (static_cast<uint64_t>(static_cast<int64_t>(e.timestamp_sec * 1e6)) << 16) ^ (static_cast<uint64_t>(m.id) << 3) ^
                static_cast<uint64_t>(m.dev + 1);
        if (r.key == 0) r.key = 1;
        rows.push_back(r);
    }

    const FrameTableResult res = FrameTable("rxtrace", rows, trace_sel_, true, 't', &trace_rows_built_, trace_autoscroll_ && !trace_paused_);
    if (res.use_as_template && res.row >= 0) {
        const FrameRow& r = rows[static_cast<size_t>(res.row)];
        if (!r.msg->is_error) OpenComposer(r.msg, r.dev);
    }
    ImGui::End();
}
