// Workspace window "RX statistics": one row per adapter and CAN ID with the last frame, how many came and their cycle time
#include "app_ui.h"
#include "ui/ui_common.h"
#include "webusb_bridge.h"
#include "imgui.h"

void AppUI::RenderRxStatsWindow(double now_ms) {
    if (!ImGui::Begin("RX statistics###rxstats", &show_id_table_window_)) {
        ImGui::End();
        return;
    }
    KeepBelowDevicePanel();

    ImGui::Text("%zu IDs", id_table_.size());
    if (show_dev_column_) {
        ImGui::SameLine();
        DeviceCombo("##tablefilter", table_filter_dev_, "All devices", 150.0f);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset")) {
        id_table_.clear();
        WebUsbBridge::GetInstance().ClearIdTable();
        stats_sel_ = 0;
    }

    std::vector<FrameRow> rows;
    rows.reserve(id_table_.size());
    for (const auto& kv : id_table_) {
        const IdTableEntry& e = kv.second;
        const CanMessage& m = e.last_msg;
        if (table_filter_dev_ >= 0 && m.dev != table_filter_dev_) continue;
        FrameRow r;
        r.msg = &m;
        r.time_ms = e.last_rx_time_ms;
        r.dev = m.dev;
        r.dir = m.is_error ? 'E' : (m.is_tx_echo ? 'T' : 'R');
        r.count = e.count;
        r.cycle_ms = e.count > 1 ? e.cycle_time_ms : 0.0;
        r.prev = &e.prev_payload;
        r.fresh = now_ms - e.last_rx_time_ms < 500.0;
        r.key = kv.first == 0 ? 1 : kv.first;
        rows.push_back(r);
    }

    // the ID order of the map is the default order until a column header is clicked
    const FrameTableResult res = FrameTable("rxstats", rows, stats_sel_, false, 'i', &id_table_rows_built_);
    if (res.use_as_template && res.row >= 0) {
        const FrameRow& r = rows[static_cast<size_t>(res.row)];
        if (!r.msg->is_error) OpenComposer(r.msg, r.dev);
    }
    ImGui::End();
}
