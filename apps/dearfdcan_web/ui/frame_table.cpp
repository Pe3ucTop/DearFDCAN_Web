// The frame table of the RX, RX statistics and TX history windows (and of the periodic jobs): the same columns, the same sorting,
// the same time format and the same clicks everywhere. A click selects a row; a click on the selected row (or a double click, or
// "Use as template" in its context menu) opens the composer with that frame.
#include "app_ui.h"
#include "ui/ui_common.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>

namespace {

// Column user IDs (ImGui sort specs); the order is the order of the columns
enum FrameColumn : ImGuiID {
    FC_TIME = 1,
    FC_DEV,
    FC_DIR,
    FC_ID,
    FC_TYPE,
    FC_DLC,
    FC_LEN,
    FC_COUNT,
    FC_CYCLE,
    FC_DATA,
    FC_INFO,
    FC_COUNT_OF_COLUMNS = FC_INFO
};

const char* DirText(char dir) {
    switch (dir) {
        case 'T': return "TX";
        case 'E': return "ERR";
        case 'P': return "CYC";
        case 'p': return "OFF";
        default:  return "RX";
    }
}

ImVec4 DirColor(char dir) {
    switch (dir) {
        case 'T': return ImVec4(1.0f, 0.8f, 0.3f, 1.0f);
        case 'E': return ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
        case 'P': return ImVec4(0.4f, 1.0f, 0.5f, 1.0f);
        case 'p': return ImVec4(0.6f, 0.6f, 0.6f, 1.0f);
        default:  return ImVec4(0.4f, 0.9f, 1.0f, 1.0f);
    }
}

int DataBytes(const CanMessage& m) {
    return m.is_fd ? CanProtocolUtils::DlcToBytes(m.dlc) : std::min<int>(m.dlc, 8);
}

}  // namespace

std::string AppUI::FormatTime(double page_ms) const {
    return FormatFrameTime(page_ms, time_format_, epoch_base_ms_);
}

FrameTableResult AppUI::FrameTable(const char* id, std::vector<FrameRow>& rows, uint64_t& selected, bool time_ordered, char default_sort,
                                   int* rows_built, bool autoscroll, void (*context)(AppUI& app, const FrameRow& row)) {
    FrameTableResult result;
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                  ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable |
                                  ImGuiTableFlags_Sortable | ImGuiTableFlags_SizingFixedFit;
    // The time format is part of the table's id: its column gets the width of the format when the format changes
    char table_id[64];
    std::snprintf(table_id, sizeof(table_id), "%s_t%d", id, static_cast<int>(time_format_));
    if (!ImGui::BeginTable(table_id, FC_COUNT_OF_COLUMNS, flags)) return result;

    const float time_w = ImGui::CalcTextSize(time_format_ == TIME_DATETIME ? "2026-12-15 10:21:33.123456"
                                             : time_format_ == TIME_EPOCH ? "1765790493.123456" : "123456.123456").x + 8.0f;
    const float ch = ImGui::CalcTextSize("0").x;
    ImGui::TableSetupScrollFreeze(1, 1);
    const ImGuiTableColumnFlags by_time = default_sort == 'i' ? 0 : ImGuiTableColumnFlags_DefaultSort |
                                          (default_sort == 'T' ? ImGuiTableColumnFlags_PreferSortDescending : 0);
    const ImGuiTableColumnFlags by_id = default_sort == 'i' ? ImGuiTableColumnFlags_DefaultSort : 0;
    ImGui::TableSetupColumn("Time",       ImGuiTableColumnFlags_WidthFixed | by_time, time_w, FC_TIME);
    // one adapter with one channel so far: the column would always say the same
    ImGui::TableSetupColumn("Dev",        ImGuiTableColumnFlags_WidthFixed | (show_dev_column_ ? 0 : ImGuiTableColumnFlags_Disabled), ch * 5, FC_DEV);
    ImGui::TableSetupColumn("Dir",        ImGuiTableColumnFlags_WidthFixed, ch * 4,  FC_DIR);
    ImGui::TableSetupColumn("CAN ID",     ImGuiTableColumnFlags_WidthFixed | by_id, ch * 11, FC_ID);
    ImGui::TableSetupColumn("Type",       ImGuiTableColumnFlags_WidthFixed, ch * 15, FC_TYPE);
    ImGui::TableSetupColumn("DLC",        ImGuiTableColumnFlags_WidthFixed, ch * 4,  FC_DLC);
    ImGui::TableSetupColumn("Len",        ImGuiTableColumnFlags_WidthFixed, ch * 4,  FC_LEN);
    ImGui::TableSetupColumn("Count",      ImGuiTableColumnFlags_WidthFixed, ch * 9,  FC_COUNT);
    ImGui::TableSetupColumn("Cycle (ms)", ImGuiTableColumnFlags_WidthFixed, ch * 10, FC_CYCLE);
    ImGui::TableSetupColumn("Data (HEX)", ImGuiTableColumnFlags_WidthFixed, ch * 3 * 16, FC_DATA);
    ImGui::TableSetupColumn("Info",       ImGuiTableColumnFlags_WidthFixed, ch * 30, FC_INFO);
    ImGui::TableHeadersRow();

    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
        if (specs->SpecsCount > 0 && rows.size() > 1) {
            const ImGuiTableColumnSortSpecs& spec = specs->Specs[0];
            const bool ascending = spec.SortDirection == ImGuiSortDirection_Ascending;
            if (spec.ColumnUserID == FC_TIME && time_ordered) {
                // the rows are in time order already (the trace): descending is the same list backwards
                if (!ascending) std::reverse(rows.begin(), rows.end());
            } else {
                SortUnlessSorted(rows.begin(), rows.end(), [&](const FrameRow& a, const FrameRow& b) {
                    const CanMessage& x = *a.msg;
                    const CanMessage& y = *b.msg;
                    int cmp = 0;
                    switch (spec.ColumnUserID) {
                        case FC_TIME:  cmp = ThreeWayCompare(a.time_ms, b.time_ms); break;
                        case FC_DEV:   cmp = ThreeWayCompare(DevOrder(a.dev), DevOrder(b.dev)); break;
                        case FC_DIR:   cmp = ThreeWayCompare(a.dir, b.dir); break;
                        case FC_ID:    cmp = ThreeWayCompare(x.id, y.id); break;
                        case FC_TYPE:  cmp = ThreeWayCompare(GetFrameFormatRank(x), GetFrameFormatRank(y)); break;
                        case FC_DLC:   cmp = ThreeWayCompare(x.dlc, y.dlc); break;
                        case FC_LEN:   cmp = ThreeWayCompare(DataBytes(x), DataBytes(y)); break;
                        case FC_COUNT: cmp = ThreeWayCompare(a.count, b.count); break;
                        case FC_CYCLE: cmp = ThreeWayCompare(a.cycle_ms, b.cycle_ms); break;
                        case FC_DATA:  cmp = ComparePayloads(x.payload, y.payload); break;
                        case FC_INFO:  cmp = ThreeWayCompare(a.info ? *a.info : std::string(), b.info ? *b.info : std::string()); break;
                        default: break;
                    }
                    // ties: CAN ID, then the device, then the time
                    if (cmp == 0) cmp = ThreeWayCompare(x.id, y.id);
                    if (cmp == 0) cmp = ThreeWayCompare(DevOrder(a.dev), DevOrder(b.dev));
                    if (cmp == 0) cmp = ThreeWayCompare(a.time_ms, b.time_ms);
                    return ascending ? cmp < 0 : cmp > 0;
                });
            }
        }
        specs->SpecsDirty = false;
    }

    // Only the rows in view are built (ImGuiListClipper): every row has the same height
    int built = 0;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step()) for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r) {
        const FrameRow& row = rows[static_cast<size_t>(r)];
        const CanMessage& m = *row.msg;
        ++built;
        ImGui::TableNextRow();
        ImGui::PushID(static_cast<int>(row.key ^ (row.key >> 32)));

        // Time: also the selectable that spans the row
        ImGui::TableSetColumnIndex(0);
        const std::string t = FormatTime(row.time_ms);
        const bool is_sel = row.key == selected && selected != 0;
        if (ImGui::Selectable(t.empty() ? "-" : t.c_str(), is_sel,
                              ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_AllowDoubleClick)) {
            result.row = r;
            if (is_sel || ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) result.use_as_template = true;
            selected = row.key;
        }
        if (ImGui::BeginPopupContextItem("##row")) {
            selected = row.key;
            if (ImGui::MenuItem("Use as template (send...)")) { result.row = r; result.use_as_template = true; }
            if (ImGui::MenuItem("Copy data")) ImGui::SetClipboardText(FormatHexPayload(m.payload).c_str());
            if (context) context(*this, row);
            ImGui::EndPopup();
        }

        ImGui::TableSetColumnIndex(1);
        if (row.dev == kTargetAllDevices) {
            ImGui::TextDisabled("all");
        } else {
            ImGui::TextColored(DeviceColor(row.dev), "%s", DevName(row.dev).c_str());
            if (ImGui::IsItemHovered() && ValidDevice(row.dev) && devices_[row.dev].used) ImGui::SetTooltip("%s", DeviceLabel(row.dev).c_str());
        }

        ImGui::TableSetColumnIndex(2);
        ImGui::TextColored(DirColor(row.dir), "%s", DirText(row.dir));

        ImGui::TableSetColumnIndex(3);
        ImGui::Text(m.is_extended ? "0x%08X" : "0x%03X", m.id);

        ImGui::TableSetColumnIndex(4);
        if (m.is_error) ImGui::TextColored(DirColor('E'), "error report");
        else ImGui::Text("%s %s%s%s%s", m.is_extended ? "EXT" : "STD", m.is_fd ? "FD" : "2.0", m.is_brs ? " BRS" : "", m.is_esi ? " ESI" : "",
                         m.is_rtr ? " RTR" : "");

        ImGui::TableSetColumnIndex(5);
        ImGui::Text("%u", m.dlc);
        ImGui::TableSetColumnIndex(6);
        ImGui::Text("%d", DataBytes(m));

        ImGui::TableSetColumnIndex(7);
        if (row.count > 0) ImGui::Text("%llu", static_cast<unsigned long long>(row.count));
        ImGui::TableSetColumnIndex(8);
        if (row.cycle_ms > 0.0) ImGui::Text("%.1f", row.cycle_ms);

        ImGui::TableSetColumnIndex(9);
        if (m.is_rtr) {
            ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.3f, 1.0f), "remote request");
        } else if (row.prev && row.fresh && row.count > 1) {
            // RX statistics: the bytes that changed with the last frame are red for a moment
            for (size_t i = 0; i < m.payload.size(); ++i) {
                const bool changed = i < row.prev->size() && m.payload[i] != (*row.prev)[i];
                if (changed) ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%02X", m.payload[i]);
                else ImGui::Text("%02X", m.payload[i]);
                if (i + 1 < m.payload.size()) ImGui::SameLine(0.0f, ch);
            }
        } else {
            ImGui::TextUnformatted(FormatHexPayload(m.payload).c_str());
        }

        ImGui::TableSetColumnIndex(10);
        if (m.is_error && m.payload.size() >= 8) {
            const ElmErrorInfo e = CanProtocolElmue::DecodeError(m.id, m.payload.data());
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.5f, 1.0f), "%s", e.text.empty() ? "error" : e.text.c_str());
        } else if (row.info && !row.info->empty()) {
            ImGui::TextUnformatted(row.info->c_str());
        }
        ImGui::PopID();
    }
    if (autoscroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
    ImGui::EndTable();
    if (rows_built) *rows_built = built;
    return result;
}
