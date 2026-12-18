#include "app_ui.h"
#include "ui/ui_common.h"
#include "webusb_bridge.h"
#include "clipboard.h"
#include "imgui.h"
#include <emscripten.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

// Bit-timing limits of the adapter: what the editors may enter (the calculation itself is in can_adapter.cpp)
static CanBitTimingLimits NominalLimitsOf(const DeviceSlot& d) { return NominalLimits(d); }
static CanBitTimingLimits DataLimitsOf(const DeviceSlot& d) { return DataLimits(d); }

// Bit rates of the Lawicel "S" command, in kbit/s
static const int kClassicRatesKbps[] = {10, 20, 50, 100, 125, 250, 500, 800, 1000};

// Helper for Bit-Timing configuration UI
static void RenderBittimingEditor(
    const char* label_prefix,
    CanProtocolType protocol,
    uint32_t fclk_hz,
    const CanBitTimingLimits& limits,
    GsDeviceBittiming& bt,
    int& target_kbps,
    float& target_sp,
    bool data_phase = false)
{
    ImGui::PushID(label_prefix);

    ImGui::PushItemWidth(85);
    ImGui::InputInt("Bitrate (kbps)", &target_kbps, 50, 250);
    target_kbps = std::max(10, target_kbps);
    ImGui::SameLine();
    ImGui::SliderFloat("Sample Point", &target_sp, 50.0f, 95.0f, "%.1f%%");
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::Button("Auto-Calc")) {
        CalculateTiming(protocol, fclk_hz, static_cast<uint32_t>(target_kbps) * 1000U, target_sp, limits, bt, data_phase);
    }
    // Transmitter delay compensation needs a data prescaler of 1 or 2; the CANable firmware switches it on when a data bit is shorter
    // than 128 clocks of the CAN core (its secondary sample point below 64), whatever the prescaler
    if (data_phase && target_kbps > 0 && bt.brp > 2 && fclk_hz / (static_cast<uint32_t>(target_kbps) * 1000U) < 128) {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "Prescaler %u: at this rate the adapter needs 1 or 2 (delay compensation), or BRS frames fail. Use Auto-Calc.",
                           static_cast<unsigned>(bt.brp));
    }

    int brp  = static_cast<int>(bt.brp);
    int prop = static_cast<int>(bt.prop_seg);
    int seg1 = static_cast<int>(bt.phase_seg1);
    int seg2 = static_cast<int>(bt.phase_seg2);
    int sjw  = static_cast<int>(bt.sjw);

    // The fields are limited by the controller registers: prop_seg + phase_seg1 share TSEG1
    const int tseg1_max = static_cast<int>(limits.tseg1_max);
    ImGui::PushItemWidth(70);
    if (ImGui::InputInt("BRP", &brp, 1, 5))   bt.brp = std::clamp(brp, 1, static_cast<int>(limits.brp_max));
    ImGui::SameLine();
    if (ImGui::InputInt("Prop", &prop, 1, 2)) bt.prop_seg = std::clamp(prop, 0, std::max(0, std::min(256, tseg1_max - seg1)));
    ImGui::SameLine();
    if (ImGui::InputInt("Seg1", &seg1, 1, 2)) bt.phase_seg1 = std::clamp(seg1, 1, std::max(1, std::min(256, tseg1_max - prop)));
    ImGui::SameLine();
    if (ImGui::InputInt("Seg2", &seg2, 1, 2)) bt.phase_seg2 = std::clamp(seg2, 1, static_cast<int>(limits.tseg2_max));
    ImGui::SameLine();
    if (ImGui::InputInt("SJW", &sjw, 1, 1))   bt.sjw = std::clamp(sjw, 1, static_cast<int>(limits.sjw_max));
    ImGui::PopItemWidth();

    CanTimingMetrics m = CanProtocolHandler::ComputeTimingMetrics(fclk_hz, bt);
    ImGui::TextColored(ImVec4(0.4f, 0.9f, 1.0f, 1.0f),
        "1 tq: %.1f ns | Total: %u tq (TSEG1:%u, TSEG2:%u) | Actual: %.1f kbps | SP: %.1f%%",
        m.tq_ns, m.total_tq, m.tseg1_total, bt.phase_seg2, m.actual_bitrate / 1000.0, m.sample_point_pct);

    ImGui::PopID();
}

// The "add a device" items: in the Devices menu and in the context menu of the Devices window
void AppUI::RenderAddDeviceMenu() {
    auto& usb = WebUsbBridge::GetInstance();
    if (ImGui::MenuItem("Add USB device...")) usb.RequestDevice();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pick a USB adapter (gs_usb / candleLight, CANable 2.5, PEAK PCAN-USB FD)");
    if (ImGui::BeginMenu("Add serial port")) {
        ImGui::SetNextItemWidth(110);
        ImGui::InputInt("baud", &new_serial_baud_, 0, 0);
        new_serial_baud_ = std::clamp(new_serial_baud_, 300, 12000000);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Baud rate of the port (USB serial adapters ignore it)");
        if (ImGui::MenuItem("Pick the port...")) usb.RequestSerialPort(new_serial_baud_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A serial port with an SLCAN adapter (Lawicel / CANable slcan firmware)");
        ImGui::EndMenu();
    }
    ImGui::Separator();
    ImGui::BeginDisabled(ConnectedDeviceCount() == 0);
    if (ImGui::MenuItem("Start all channels")) for (int dev = 0; dev < kMaxDevices; ++dev) StartCanChannel(dev);
    if (ImGui::MenuItem("Stop all channels")) {
        for (int dev = 0; dev < kMaxDevices; ++dev)
            if (devices_[dev].channel_open || devices_[dev].channel_opening) StopCanChannel(dev);
    }
    ImGui::EndDisabled();
}

// ============================================================================
// Devices: the table of the adapters and their channels, right under the menu bar and as wide as the page. Columns: number, adapter,
// serial, state, settings (a table in the cell: editable while the channel is stopped, text while it runs), actions. Adding is in the
// Devices menu (and the right-click menu here); the information, the bit timing details and the pins are in the device's own window.
// ============================================================================
void AppUI::RenderDevicesWindow(float y, float width) {
    const float max_h = std::max(120.0f, ImGui::GetIO().DisplaySize.y * 0.45f);
    const float want_h = devices_panel_h_ > 0.0f ? std::min(devices_panel_h_, max_h) : ImGui::GetFrameHeightWithSpacing() * 3.0f;
    ImGui::SetNextWindowPos(ImVec2(0.0f, y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, want_h), ImGuiCond_Always);
    const bool open = ImGui::Begin("Devices###devices", &show_devices_window_,
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
    devices_panel_bottom_ = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y;
    if (!open) {
        ImGui::End();
        return;
    }
    auto& usb = WebUsbBridge::GetInstance();
    if (ImGui::BeginPopupContextWindow("##devctx", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        RenderAddDeviceMenu();
        ImGui::EndPopup();
    }

    int used_count = 0;
    for (const DeviceSlot& d : devices_) if (d.used) ++used_count;

    const ImGuiTableFlags list_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("DeviceList", 6, list_flags)) {
        ImGui::TableSetupColumn("#",        ImGuiTableColumnFlags_WidthFixed,   36.0f);
        ImGui::TableSetupColumn("Adapter",  ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Serial",   ImGuiTableColumnFlags_WidthStretch, 0.7f);
        ImGui::TableSetupColumn("State",    ImGuiTableColumnFlags_WidthFixed,   110.0f);
        ImGui::TableSetupColumn("Settings", ImGuiTableColumnFlags_WidthStretch, 3.4f);
        ImGui::TableSetupColumn("",         ImGuiTableColumnFlags_WidthFixed,   185.0f);
        ImGui::TableHeadersRow();
        if (used_count == 0) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextDisabled("No devices: Devices > Add USB device / Add serial port (or right-click here)");
        }

        int remove_dev = -1;
        // One row per adapter with what the browser knows of it (USB / serial description) and its connection; a multi-channel
        // adapter has a row per channel below it ("N.C") with the CAN state, the settings and Start / Stop of that channel.
        auto number_cell = [&](int dev, const std::string& text) {
            ImGui::TableSetColumnIndex(0);
            ImGui::PushStyleColor(ImGuiCol_Text, DeviceColor(dev));
            // a click selects, a click on the selected row (or a double click) opens its window
            if (ImGui::Selectable(text.c_str(), selected_dev_ == dev, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap |
                                                                 ImGuiSelectableFlags_AllowDoubleClick)) {
                if (selected_dev_ == dev || ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) show_dev_settings_ = true;
                selected_dev_ = dev;
            }
            ImGui::PopStyleColor();
        };
        auto start_stop = [&](int dev) {
            DeviceSlot& d = devices_[dev];
            if (d.channel_open) {
                if (ImGui::SmallButton("Stop")) StopCanChannel(dev);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop the CAN channel (BUS OFF)");
            } else {
                ImGui::BeginDisabled(d.channel_opening);
                if (ImGui::SmallButton("Start")) StartCanChannel(dev);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Start the CAN channel (BUS ON)");
            }
        };
        auto stop_channels = [&](int root) {
            if (devices_[root].channel_open || devices_[root].channel_opening) StopCanChannel(root);
            for (int c : ChannelSiblings(root))
                if (devices_[c].channel_open || devices_[c].channel_opening) StopCanChannel(c);
        };
        auto details = [&](int dev) {
            if (ImGui::SmallButton("...")) { selected_dev_ = dev; show_dev_settings_ = true; }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Information, bit timing details, filters, GPIO pins");
        };

        for (int dev : DevicesInOrder()) {
            DeviceSlot& d = devices_[dev];
            const bool multi = IsMultiChannel(dev);
            ImGui::PushID(dev);

            if (!multi || d.info.channel == 0) {
                // the adapter
                ImGui::TableNextRow();
                number_cell(dev, std::to_string(d.dev_no));

                ImGui::TableSetColumnIndex(1);
                if (d.info.product.empty()) ImGui::TextDisabled("(unnamed adapter)");
                else ImGui::TextUnformatted(d.info.product.c_str());
                if (multi && d.has_config) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%d channels", d.config.icount + 1);
                }

                ImGui::TableSetColumnIndex(2);
                if (d.info.serial.empty()) ImGui::TextDisabled("-");
                else ImGui::TextUnformatted(d.info.serial.c_str());

                ImGui::TableSetColumnIndex(3);
                ImVec4 state_color;
                const char* state_text = DeviceStateText(d, state_color);
                if (multi) {     // the channels have their CAN state below: here the connection of the adapter
                    state_text = d.connected ? "Connected" : (d.connecting ? "Connecting..." : "Disconnected");
                    state_color = d.connected ? ImVec4(0.4f, 0.9f, 1.0f, 1.0f) : (d.connecting ? ImVec4(1.0f, 0.85f, 0.3f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
                }
                ImGui::TextColored(state_color, "%s", state_text);
                if (ImGui::IsItemHovered()) {
                    const UsbDeviceStats& ds = usb.GetDeviceStats(dev);
                    ImGui::SetTooltip("%04X:%04X  %s\nUSB %u transfers/s, %u frames%s%s",
                                      d.info.vid, d.info.pid, d.info.manufacturer.c_str(),
                                      d.connected ? ds.rx_per_sec : 0u, d.connected ? ds.frames : 0u,
                                      d.status.empty() ? "" : "\nLast event: ", d.status.c_str());
                }

                ImGui::TableSetColumnIndex(4);
                RenderSettingsCell(dev, true, !multi);

                ImGui::TableSetColumnIndex(5);
                if (d.connecting) {
                    ImGui::BeginDisabled();
                    ImGui::SmallButton("Connecting");
                    ImGui::EndDisabled();
                } else if (!d.connected) {
                    if (ImGui::SmallButton("Connect")) {
                        if (d.is_serial) usb.SetSerialBaud(dev, d.serial_baud);
                        usb.ConnectDevice(dev);       // the further channels follow once the adapter told how many it has
                    }
                } else {
                    if (!multi) {
                        start_stop(dev);
                        ImGui::SameLine();
                    }
                    if (ImGui::SmallButton("Disconnect")) {
                        stop_channels(dev);
                        usb.DisconnectDevice(dev);    // closes the further channels too
                    }
                }
                ImGui::SameLine();
                details(dev);
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) remove_dev = dev;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip(multi ? "Remove: disconnect and forget this adapter and its channels" : "Remove: disconnect and forget this adapter");
            }

            if (multi) {
                // a channel of the adapter
                ImGui::TableNextRow();
                number_cell(dev, "  " + DevName(dev));
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("  channel %d", d.info.channel + 1);
                ImGui::TableSetColumnIndex(3);
                ImVec4 state_color;
                const char* state_text = DeviceStateText(d, state_color);
                ImGui::TextColored(state_color, "%s", state_text);
                if (ImGui::IsItemHovered() && !d.status.empty()) ImGui::SetTooltip("Last event: %s", d.status.c_str());
                ImGui::TableSetColumnIndex(4);
                RenderSettingsCell(dev, false, true);
                ImGui::TableSetColumnIndex(5);
                const int root = ChannelRoot(dev);
                if (d.connected) {
                    start_stop(dev);
                    ImGui::SameLine();
                } else if (d.info.channel > 0 && !d.connecting && devices_[root].connected) {
                    if (ImGui::SmallButton("Connect")) usb.ConnectDevice(dev);
                    ImGui::SameLine();
                }
                details(dev);
            }

            ImGui::PopID();
        }
        ImGui::EndTable();

        if (remove_dev >= 0) RemoveDevice(remove_dev);
    }
    // the height for the next frame: as high as the rows
    devices_panel_h_ = ImGui::GetCursorPosY() + ImGui::GetStyle().WindowPadding.y;
    ImGui::End();
}

// The settings of a row of the device table: a table in the cell. While the channel is stopped they can be changed (they apply at the
// next start); while it runs they are shown as text. The details (BRP, segments, filters) are in the device's window.
void AppUI::RenderSettingsCell(int dev, bool adapter_part, bool channel_part) {
    DeviceSlot& d = devices_[dev];
    const bool running = d.channel_open || d.channel_opening;
    const bool slcan = d.protocol == PROTOCOL_SLCAN;
    const bool gs = d.protocol == PROTOCOL_GS_USB_CANDLELIGHT;
    const bool classic = slcan && EffectiveDialect(d) == SLCAN_DIALECT_LAWICEL;
    const bool no_loopback = d.protocol == PROTOCOL_PEAK_PCAN_FD || classic;
    const ImVec4 dim(0.6f, 0.6f, 0.6f, 1.0f);

    if (!ImGui::BeginTable("##set", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoPadOuterX)) return;
    ImGui::TableSetupColumn("a", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("b", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("c", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("d", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("e", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();

    // a bit rate and its sample point: two fields, or the actual values as text
    auto rate_cell = [&](const char* id, bool data_phase, int& kbps, float& sp, GsDeviceBittiming& bt) {
        if (running) {
            const CanTimingMetrics m = CanProtocolHandler::ComputeTimingMetrics(d.bt_const.fclk_can, bt);
            ImGui::Text("%s %.0f kbit/s @ %.1f%%", data_phase ? "data" : "nom.", m.actual_bitrate / 1000.0, m.sample_point_pct);
            return;
        }
        ImGui::PushID(id);
        ImGui::TextColored(dim, data_phase ? "data" : "nom.");
        ImGui::SameLine();
        bool changed = false;
        if (classic && !data_phase) {
            char preview[32];
            std::snprintf(preview, sizeof(preview), "%d kbit/s", kbps);
            ImGui::SetNextItemWidth(95);
            if (ImGui::BeginCombo("##rate", preview)) {
                for (int r : kClassicRatesKbps) {
                    char item[32];
                    std::snprintf(item, sizeof(item), "%d kbit/s", r);
                    if (ImGui::Selectable(item, r == kbps)) kbps = r;
                }
                ImGui::EndCombo();
            }
        } else {
            ImGui::SetNextItemWidth(60);
            changed |= ImGui::InputInt("##kbps", &kbps, 0, 0);
            kbps = std::clamp(kbps, 10, 16000);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Bit rate in kbit/s");
            ImGui::SameLine(0, 2);
            ImGui::TextColored(dim, "@");
            ImGui::SameLine(0, 2);
            ImGui::SetNextItemWidth(48);
            changed |= ImGui::InputFloat("##sp", &sp, 0.0f, 0.0f, "%.1f");
            sp = std::clamp(sp, 50.0f, 95.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sample point in %%");
            if (changed) CalculateTiming(d.protocol, d.bt_const.fclk_can, static_cast<uint32_t>(kbps) * 1000U, sp,
                                         data_phase ? DataLimitsOf(d) : NominalLimitsOf(d), bt, data_phase);
        }
        ImGui::PopID();
    };

    // column 1: protocol of the adapter (gs_usb: Elmue or legacy; SLCAN: dialect and port speed)
    ImGui::TableNextColumn();
    if (adapter_part) {
        if (gs && d.elmue_supported) {
            if (running) {
                ImGui::TextUnformatted(d.elmue_active ? "Elmue" : "legacy");
            } else {
                if (ImGui::Checkbox("Elmue", &d.use_elmue))
                    for (int c : ChannelSiblings(dev)) devices_[c].use_elmue = d.use_elmue;   // the adapter's choice, for all channels
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Elmue protocol: compact messages, several frames per transfer, error and bus load reports, GPIO pins");
            }
        } else if (gs) {
            ImGui::TextColored(dim, "gs_usb");
        } else if (slcan) {
            static const char* kDialects[] = {"detect", "CANable FD", "Lawicel"};
            if (running || d.connected) {
                ImGui::Text("%s", EffectiveDialect(d) == SLCAN_DIALECT_CANABLE ? "CANable FD" : "Lawicel");
            } else {
                ImGui::SetNextItemWidth(95);
                ImGui::Combo("##dialect", &d.slcan_dialect_choice, kDialects, 3);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(75);
                ImGui::InputInt("##baud", &d.serial_baud, 0, 0);
                d.serial_baud = std::clamp(d.serial_baud, 300, 12000000);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Baud rate of the port (USB serial adapters ignore it)");
            }
        } else {
            ImGui::TextColored(dim, "%s", CanProtocolName(d.protocol));
        }
    }
    if (!channel_part) {
        ImGui::EndTable();
        return;
    }

    // column 2: nominal bit rate; column 3: CAN FD and the data bit rate
    ImGui::TableNextColumn();
    rate_cell("nom", false, d.target_nom_kbps, d.target_nom_sp, d.nom_bt);
    ImGui::TableNextColumn();
    if (classic) {
        ImGui::TextColored(dim, "classic CAN");
    } else if (running) {
        if (d.enable_fd) rate_cell("data", true, d.target_data_kbps, d.target_data_sp, d.data_bt);
        else ImGui::TextUnformatted("classic CAN");
    } else {
        ImGui::Checkbox("FD", &d.enable_fd);
        if (d.enable_fd) {
            ImGui::SameLine();
            rate_cell("data", true, d.target_data_kbps, d.target_data_sp, d.data_bt);
        }
    }

    // column 4: mode (listen-only, loopback)
    ImGui::TableNextColumn();
    if (running) {
        ImGui::TextUnformatted(d.enable_listen_only ? (d.enable_loopback ? "listen-only, loopback" : "listen-only")
                                                    : (d.enable_loopback ? "loopback" : "normal"));
    } else {
        ImGui::Checkbox("Listen", &d.enable_listen_only);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Listen-only: no acknowledgements, no transmissions");
        ImGui::SameLine();
        ImGui::BeginDisabled(no_loopback);
        ImGui::Checkbox("Loop", &d.enable_loopback);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip(no_loopback ? "Not available for this adapter" : "Internal loopback");
    }

    // column 5: options of gs_usb adapters (timestamps, bus off recovery, termination); while running the bus state
    ImGui::TableNextColumn();
    if (gs) {
        std::string text;
        if (running) {
            if (d.hw_timestamps_active) text += "HW time  ";
            if (d.bt_const.feature & MKB_FEATURE_MANUAL_RECOVER) text += d.auto_bus_off_recovery ? "auto recovery  " : "manual recovery  ";
            ImGui::TextUnformatted(text.c_str());
            ImGui::SameLine();
        } else {
            ImGui::BeginDisabled(!(d.bt_const.feature & GS_CAN_FEATURE_HW_TIMESTAMP));
            ImGui::Checkbox("HW time", &d.use_hw_timestamps);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Frame times from the adapter's clock, synchronised with the page");
            if (d.bt_const.feature & MKB_FEATURE_MANUAL_RECOVER) {
                ImGui::SameLine();
                ImGui::Checkbox("Auto recovery", &d.auto_bus_off_recovery);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Bus off: the adapter recovers by itself after 100 ms (off: only by \"Recover\")");
            }
            ImGui::SameLine();
        }
        // the termination can be switched while the channel runs
        if (d.bt_const.feature & GS_CAN_FEATURE_TERMINATION) {
            bool termination = d.termination_on;
            ImGui::BeginDisabled(!d.connected);
            if (ImGui::Checkbox("120R", &termination)) SetTermination(dev, termination);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("120 ohm termination of the adapter");
            ImGui::SameLine();
        }
    }
    if (d.channel_open && (gs || d.protocol == PROTOCOL_PEAK_PCAN_FD)) {
        static const char* const kBusStates[] = {"active", "warning", "passive", "BUS OFF"};
        const ImVec4 c = d.bus_state == ELM_BUS_OFF ? ImVec4(1.0f, 0.4f, 0.4f, 1.0f) : d.bus_state != ELM_BUS_ACTIVE ? ImVec4(1.0f, 0.8f, 0.3f, 1.0f) : dim;
        ImGui::TextColored(c, "| %s", kBusStates[d.bus_state & 3]);
        if (d.bus_load >= 0) {
            ImGui::SameLine();
            ImGui::TextColored(dim, "load %d%%", d.bus_load);
        }
        if (d.bus_state == ELM_BUS_OFF && d.adapter && d.adapter->CanRecoverBusOff() && !d.auto_bus_off_recovery) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Recover")) RecoverBusOff(dev);
        }
    } else {
        ImGui::NewLine();
    }
    ImGui::EndTable();
}

// ============================================================================
// Settings of a device (opened from the Devices window): what the adapter is, how its channel runs, and its bus settings
// ============================================================================
void AppUI::RenderDeviceSettingsWindow() {
    if (selected_dev_ < 0 || !ValidDevice(selected_dev_) || !devices_[selected_dev_].used) {
        show_dev_settings_ = false;
        return;
    }
    const int dev = selected_dev_;
    DeviceSlot& d = devices_[dev];
    auto& usb = WebUsbBridge::GetInstance();
    const UsbDeviceStats& ds = usb.GetDeviceStats(dev);

    char wtitle[64];
    std::snprintf(wtitle, sizeof(wtitle), "Device %s settings###devsettings", DevName(dev).c_str());
    ImGui::SetNextWindowSize(ImVec2(640.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(wtitle, &show_dev_settings_)) {
        ImGui::End();
        return;
    }
    KeepBelowDevicePanel();

    // Collapsible so that the settings below stay reachable in a short window; "###" keeps the open/closed
    // state when another adapter is selected
    char title[64];
    const bool multi = IsMultiChannel(dev);
    const DeviceSlot& r = devices_[ChannelRoot(dev)];          // the adapter: its description is the same for all its channels
    std::snprintf(title, sizeof(title), "Device %d information%s###devinfo", d.dev_no,
                  multi ? (", channel " + DevName(dev)).c_str() : "");

    if (ImGui::CollapsingHeader(title, ImGuiTreeNodeFlags_DefaultOpen) &&
        ImGui::BeginTable("DeviceInfo", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("k1", ImGuiTableColumnFlags_WidthFixed,   85.0f);
        ImGui::TableSetupColumn("v1", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("k2", ImGuiTableColumnFlags_WidthFixed,   85.0f);
        ImGui::TableSetupColumn("v2", ImGuiTableColumnFlags_WidthStretch, 1.0f);

        auto cell = [](const char* text) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(text);
        };
        auto label_cell = [](const char* text) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", text);
        };
        auto row = [&](const char* k1, const std::string& v1, const char* k2, const std::string& v2) {
            ImGui::TableNextRow();
            label_cell(k1);
            cell(v1.empty() ? "-" : v1.c_str());
            label_cell(k2);
            cell(v2.empty() ? "-" : v2.c_str());
        };
        auto fmt = [](const char* f, auto... args) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), f, args...);
            return std::string(buf);
        };

        // The adapter (USB / serial description, firmware, board): once per adapter, from its first channel
        const bool pcan = r.protocol == PROTOCOL_PEAK_PCAN_FD;
        const bool slcan = r.protocol == PROTOCOL_SLCAN;
        const SlcanVersionInfo& sv = r.slcan_info;
        const std::string dialect_text = !r.connected ? std::string()
            : (EffectiveDialect(r) == SLCAN_DIALECT_CANABLE ? "CANable FD" : "Lawicel") +
              std::string(r.slcan_dialect_choice == 0 ? (r.slcan_probed ? " (found)" : " (probing)") : " (chosen)");
        row("Protocol", r.connected ? std::string(CanProtocolName(r.protocol)) : std::string(),
            slcan ? "Dialect" : "Bootloader", slcan ? dialect_text : r.pcan_bl);
        row("Adapter",  slcan && !sv.board.empty() ? sv.board : r.info.product, "Manufacturer", r.info.manufacturer);
        row("Serial",   r.info.serial.empty() ? (slcan ? sv.serial : r.pcan_serial) : r.info.serial,
            slcan && !r.info.vid ? "Port" : "VID:PID",
            slcan && !r.info.vid ? std::string("serial (no USB ids)") : fmt("%04X:%04X", r.info.vid, r.info.pid));
        row("USB",      r.info.usb_version,  "Device rev.",  r.info.device_version);
        row("Firmware", pcan ? r.pcan_fw : (slcan ? (sv.firmware.empty() ? sv.version_text : sv.firmware + " (slcan " + sv.slcan_version + ")")
                                                  : (r.has_config ? fmt("v%u", r.config.sw_version) : std::string())),
            "Hardware", pcan ? (r.pcan_hw.empty() ? std::string() : "PCB " + r.pcan_hw + (r.pcan_mcu.empty() ? "" : ", MCU " + r.pcan_mcu))
                             : (slcan ? sv.mcu : (r.has_config ? fmt("v%u", r.config.hw_version) : std::string())));
        row("CAN clock", slcan ? (sv.clock_mhz ? fmt("%u MHz", sv.clock_mhz) : std::string())
                               : (r.has_bt_const ? fmt("%.1f MHz", r.bt_const.fclk_can / 1e6) : std::string("(not read yet)")),
            "CAN channels", pcan ? r.pcan_channels : (slcan ? (sv.channels ? fmt("%u", sv.channels) : std::string())
                                                            : (r.has_config ? fmt("%u", static_cast<unsigned>(r.config.icount) + 1u) : std::string())));
        row("Features", slcan ? (!r.connected ? std::string() : EffectiveDialect(r) == SLCAN_DIALECT_CANABLE ? std::string("CAN FD, listen-only, loopback") : std::string("classic CAN, listen-only"))
                              : (r.has_bt_const ? FeatureList(r.bt_const.feature) : std::string()), "", "");
        if (r.elmue_supported && r.connected) {
            row("Board", r.has_board ? std::string(r.board.board_name) + ", " + r.board.mcu_name : std::string(),
                "Board features", r.has_board ? CanProtocolElmue::BoardFlagsText(r.board.board_flags) : std::string());
        }

        // The channel (for a single-channel adapter the same slot): its state, transfers and bus
        if (multi) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(DeviceColor(dev), "Channel");
            ImGui::TableNextColumn();
            ImGui::TextColored(DeviceColor(dev), "%s (channel %d of %d)", DevName(dev).c_str(), d.info.channel + 1,
                               r.has_config ? r.config.icount + 1 : d.info.channel + 1);
        }
        ImVec4 state_color;
        const std::string state_text = DeviceStateText(d, state_color);
        ImGui::TableNextRow();
        label_cell("State");
        ImGui::TableNextColumn();
        ImGui::TextColored(state_color, "%s", state_text.c_str());
        label_cell("Last event");
        cell(d.status.empty() ? "-" : d.status.c_str());
        row("Endpoints", d.endpoints, "", "");
        row("USB/s",    d.connected ? fmt("%u transfers/s", ds.rx_per_sec) : std::string(),
            "Frames",   d.connected ? fmt("%u", ds.frames) : std::string());
        row("Errors",   d.connected ? fmt("RX %u, TX %u", ds.rx_errors, ds.tx_errors) : std::string(),
            "TX drop / recov.", d.connected ? fmt("%u / %u", ds.tx_dropped, ds.recoveries) : std::string());
        if (d.elmue_supported && d.connected) {
            row("TX queue", TxQueueText(dev), "", "");
            row("Protocol mode", d.channel_open || d.channel_opening ? std::string(d.elmue_active ? "Elmue (compact messages, USB blobs)" : "legacy gs_usb")
                                                                      : std::string(d.use_elmue ? "Elmue at the next start" : "legacy at the next start"),
                "", "");
        }

        // What the adapter reports about the bus while the channel runs (Elmue protocol, PEAK): state, error counters, load, last error
        if (d.connected && d.channel_open && (d.protocol == PROTOCOL_GS_USB_CANDLELIGHT || pcan)) {
            static const char* const kBusStates[] = {"active", "warning", "passive", "BUS OFF"};
            row("Bus state", std::string(kBusStates[d.bus_state & 3]) + fmt("  (RX errors %u, TX errors %u)", d.bus_rx_errors, d.bus_tx_errors),
                "Bus load", d.bus_load >= 0 ? fmt("%d %%", d.bus_load) : std::string(pcan || d.elmue_active ? "(not reported yet)" : "(Elmue protocol only)"));
            row("Error reports", d.error_reports ? fmt("%u", d.error_reports) : std::string(), "Last error", d.last_error_text);
            if (!d.adapter_text.empty()) row("Adapter text", d.adapter_text, "", "");
        }

        // Synchronisation of the adapter's clock with the page's (gs_usb with timestamps): the spread is how far the samples
        // of the last minute scatter around the fitted line, i.e. the accuracy the frame times can have
        if (d.connected && ds.sync.valid) {
            const ClockSyncStats& s = ds.sync;
            // PEAK adapters push their clock (calibration records) instead of answering requests: there is no round trip, the
            // spread shows how steadily the records arrive, and the drift is the adapter's clock rate against the browser's
            row("Clock sync", fmt(s.pushed ? "%u calibration records, %u used" : "%u requests, %u used", s.samples, s.accepted),
                "Clock drift", s.accepted >= 4 ? fmt("%+.1f ppm", s.drift_ppm) : std::string("collecting..."));
            row("Sync spread", s.accepted >= 2 ? fmt("%.0f us rms, worst %.0f us", s.jitter_us, s.worst_us) : std::string("collecting..."),
                s.pushed ? "Arrival delay" : "Request time",
                s.pushed ? fmt("%.2f ms above the lowest", s.rtt_last_ms) : fmt("%.2f ms shortest, %.2f ms last", s.rtt_min_ms, s.rtt_last_ms));
        }

        ImGui::EndTable();
    }

    // --- bit timing and mode of the selected adapter ---
    std::snprintf(title, sizeof(title), "%s %s bit timing and mode###devcfg", IsMultiChannel(dev) ? "Channel" : "Device", DevName(dev).c_str());
    if (ImGui::CollapsingHeader(title, ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginDisabled(d.channel_open || d.channel_opening);

        // Serial adapters: port settings and the firmware dialect (a classic Lawicel adapter has fixed bit rates,
        // no CAN FD and no loopback)
        const bool slcan_pane = d.protocol == PROTOCOL_SLCAN;
        const bool classic = slcan_pane && EffectiveDialect(d) == SLCAN_DIALECT_LAWICEL;
        if (slcan_pane) {
            ImGui::BeginDisabled(d.connected);
            ImGui::PushItemWidth(95);
            ImGui::InputInt("Baud rate", &d.serial_baud, 0, 0);
            ImGui::PopItemWidth();
            d.serial_baud = std::clamp(d.serial_baud, 300, 12000000);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Used at the next connect; USB serial adapters ignore it");
            ImGui::SameLine();
            static const char* kDialects[] = {"Detect (V)", "CANable (CAN FD)", "Lawicel (classic)"};
            ImGui::SetNextItemWidth(160);
            ImGui::Combo("Dialect", &d.slcan_dialect_choice, kDialects, 3);
        }

        // A PEAK adapter runs its CAN cores from a fixed 80 MHz domain and has no internal loopback mode; a CANable
        // adapter reports its clock
        const bool fixed_clock = d.protocol == PROTOCOL_PEAK_PCAN_FD || classic || (slcan_pane && d.slcan_info.valid);
        const bool no_loopback = d.protocol == PROTOCOL_PEAK_PCAN_FD || classic;
        int clk_mhz = static_cast<int>(d.bt_const.fclk_can / 1000000U);
        ImGui::BeginDisabled(fixed_clock);
        ImGui::PushItemWidth(80);
        if (ImGui::InputInt("CAN Clock (MHz)", &clk_mhz, 1, 10)) {
            d.bt_const.fclk_can = static_cast<uint32_t>(std::clamp(clk_mhz, 1, 400)) * 1000000U;
        }
        ImGui::PopItemWidth();
        ImGui::EndDisabled();
        if (fixed_clock && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Fixed by the adapter");
        ImGui::SameLine();
        ImGui::BeginDisabled(classic);
        ImGui::Checkbox("CAN FD", &d.enable_fd);
        ImGui::EndDisabled();
        if (classic && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Not available for a classic (Lawicel) adapter");
        ImGui::SameLine();
        ImGui::BeginDisabled(no_loopback);
        ImGui::Checkbox("Loopback", &d.enable_loopback);
        ImGui::EndDisabled();
        if (no_loopback && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Not available for this adapter");
        ImGui::SameLine();
        ImGui::Checkbox("Listen-Only", &d.enable_listen_only);

        // gs_usb: adapter timestamps and the extensions of CANable 2.5 firmware (Elmue protocol)
        if (d.protocol == PROTOCOL_GS_USB_CANDLELIGHT) {
            ImGui::BeginDisabled(!(d.bt_const.feature & GS_CAN_FEATURE_HW_TIMESTAMP));
            ImGui::Checkbox("HW timestamps", &d.use_hw_timestamps);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Frame times from the adapter's clock (exact), synchronised with the page by reading the clock once a second");
            }
            ImGui::BeginDisabled(!d.elmue_supported);
            ImGui::SameLine();
            if (ImGui::Checkbox("Elmue protocol", &d.use_elmue)) {
                // the firmware runs all channels of an adapter in one protocol: the choice is the adapter's
                for (int c : ChannelSiblings(dev)) devices_[c].use_elmue = d.use_elmue;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip(d.elmue_supported
                    ? "CANable 2.5 firmware: compact messages, several frames per USB transfer, error and bus load reports, tx echo markers"
                    : "The adapter does not offer the Elmue protocol (ElmueSoft CANable 2.5 firmware)");
            }
            if (d.elmue_supported && d.use_elmue) {
                ImGui::SameLine();
                ImGui::Checkbox("Bus load report", &d.busload_report);
            }
            if (d.bt_const.feature & MKB_FEATURE_MANUAL_RECOVER) {
                // firmware 0x261213: the adapter leaves bus off by itself after 100 ms unless the channel starts with the manual flag
                ImGui::BeginDisabled(d.channel_open || d.channel_opening);
                ImGui::Checkbox("Auto bus off recovery", &d.auto_bus_off_recovery);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip("On: the adapter leaves bus off by itself after 100 ms. Off: it stays off until \"Recover\".\n"
                                      "Either way the frames waiting in the adapter are dropped (no echo). Takes effect at the next start.");
                }
                if (d.channel_open && d.bus_state == ELM_BUS_OFF) {
                    ImGui::SameLine();
                    if (ImGui::Button("Recover")) RecoverBusOff(dev);
                }
            }
            if (d.bt_const.feature & GS_CAN_FEATURE_TERMINATION) {
                bool termination = d.termination_on;
                if (ImGui::Checkbox("120 ohm termination", &termination)) SetTermination(dev, termination);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Switch the adapter's termination resistor");
            }
        }

        ImGui::SeparatorText("Nominal Arbitration Timing");
        if (classic) {
            // The adapter knows nine bit rates ("S0".."S8"); the sample point is not adjustable
            char preview[32];
            std::snprintf(preview, sizeof(preview), "%d kbps", d.target_nom_kbps);
            ImGui::SetNextItemWidth(130);
            if (ImGui::BeginCombo("Bit rate", preview)) {
                for (int kbps : kClassicRatesKbps) {
                    char item[32];
                    std::snprintf(item, sizeof(item), "%d kbps", kbps);
                    if (ImGui::Selectable(item, kbps == d.target_nom_kbps)) d.target_nom_kbps = kbps;
                }
                ImGui::EndCombo();
            }
        } else {
            RenderBittimingEditor("Nom", d.protocol, d.bt_const.fclk_can, NominalLimitsOf(d), d.nom_bt, d.target_nom_kbps, d.target_nom_sp);
        }

        if (d.enable_fd && !classic) {
            ImGui::SeparatorText("CAN FD Data Phase Timing");
            RenderBittimingEditor("Data", d.protocol, d.bt_const.fclk_can, DataLimitsOf(d), d.data_bt, d.target_data_kbps, d.target_data_sp, true);
        }

        if (d.protocol == PROTOCOL_GS_USB_CANDLELIGHT && d.elmue_supported && d.use_elmue) RenderHwFilters(d);

        ImGui::EndDisabled();
    }

    RenderPinsSection(dev);
    ImGui::End();
}

// Host acceptance filters of an Elmue adapter (ELM_BREQ_SET_FILTER): up to eight, programmed when the channel starts
void AppUI::RenderHwFilters(DeviceSlot& d) {
    ImGui::SeparatorText("Hardware ID filters");
    ImGui::Checkbox("Filter in the adapter", &d.use_filters);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The adapter forwards only the frames that pass one of the filters, which saves USB bandwidth on a busy bus");
    if (!d.use_filters) return;

    ImGui::TextDisabled("A frame passes if (ID & mask) == (filter & mask). With only 11 bit filters no 29 bit frame passes, and vice versa.");
    if (ImGui::BeginTable("HwFilters", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("On",     ImGuiTableColumnFlags_WidthFixed,   36.0f);
        ImGui::TableSetupColumn("29 bit", ImGuiTableColumnFlags_WidthFixed,   56.0f);
        ImGui::TableSetupColumn("Filter (hex)", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Mask (hex)",   ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (int i = 0; i < ELM_MAX_HOST_FILTERS; ++i) {
            DeviceSlot::HwFilter& f = d.filters[i];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Checkbox("##on", &f.enabled);
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##ext", &f.extended)) {
                // the usual full mask of the id type, unless the user typed another one
                if (f.mask == CAN_ID_SFF_MASK || f.mask == CAN_ID_EFF_MASK) f.mask = f.extended ? CAN_ID_EFF_MASK : CAN_ID_SFF_MASK;
            }
            const uint32_t limit = f.extended ? CAN_ID_EFF_MASK : CAN_ID_SFF_MASK;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputScalar("##id", ImGuiDataType_U32, &f.id, nullptr, nullptr, "%X", ImGuiInputTextFlags_CharsHexadecimal);
            f.id &= limit;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputScalar("##mask", ImGuiDataType_U32, &f.mask, nullptr, nullptr, "%X", ImGuiInputTextFlags_CharsHexadecimal);
            f.mask &= limit;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}
