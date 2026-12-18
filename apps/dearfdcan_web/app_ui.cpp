#include "app_ui.h"
#include "webusb_bridge.h"
#include "clipboard.h"
#include "ui/ui_common.h"
#include "imgui.h"
#include "url_params.h"
#include <GLFW/glfw3.h>
#include <emscripten.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cmath>


// Reads one query parameter of the page URL. `which` indexes the name table in the JS body (a numeric
// index keeps the string marshalling out of it). Returns 0 if the parameter is absent.
enum UrlParam : int {
    URL_BAUDRATE = 0,
    URL_SAMPLE_POINT,
    URL_DATA_BAUDRATE,
    URL_DATA_SAMPLE_POINT
};

EM_JS(int, js_get_query_param, (int which, char* out, int out_size), {
    const names = ["baudrate", "sample_point", "data_baudrate", "data_sample_point"]; // order of UrlParam
    const value = new URLSearchParams(window.location.search).get(names[which]);
    if (value === null) return 0;
    stringToUTF8(value, out, out_size);
    return 1;
});

static bool GetUrlParam(UrlParam which, char* out, int out_size) {
    out[0] = '\0';
    return js_get_query_param(static_cast<int>(which), out, out_size) != 0;
}

// Unix time now (ms, sub-ms resolution). emscripten_get_now() is Unix time in the pthread build and performance.now() in the single
// thread build, so the epoch of the frame times is taken from the difference to the page time, which works for both.
EM_JS(double, js_unix_now_ms, (), {
    return (typeof performance !== 'undefined' && performance.timeOrigin) ? performance.timeOrigin + performance.now() : Date.now();
});

AppUI::AppUI()
    : start_time_ms_(emscripten_get_now()),
      selected_dev_(-1),
      notice_time_ms_(0.0),
      auto_tile_layout_(false),
      show_devices_window_(true),
      show_composer_(false),
      show_history_window_(true),
      show_id_table_window_(true),
      show_trace_window_(true),
      tx_target_(kTargetAllDevices),
      tx_id_(0x123),
      tx_is_ext_(false),
      tx_is_fd_(true),
      tx_is_brs_(true),
      tx_is_rtr_(false),
      tx_dlc_(8),
      tx_cycle_ms_(0),
      tx_burst_count_(1),
      tx_auto_inc_byte_(-1),
      trace_paused_(false),
      trace_autoscroll_(true),
      trace_filter_id_(-1),
      trace_filter_dev_(-1),
      table_filter_dev_(-1)
{
    epoch_base_ms_ = js_unix_now_ms() - GetNowMs();
    std::strncpy(tx_payload_, "01 02 03 04 05 06 07 08", sizeof(tx_payload_) - 1);
    tx_payload_[sizeof(tx_payload_) - 1] = '\0';

    std::strncpy(tx_comment_, "Engine Status", sizeof(tx_comment_) - 1);
    tx_comment_[sizeof(tx_comment_) - 1] = '\0';
}

void AppUI::ApplyUrlParameters() {
    char text[64];

    auto apply_bitrate = [&](UrlParam which, const char* label, int& target_kbps) {
        if (!GetUrlParam(which, text, sizeof(text))) return;
        int kbps = 0;
        if (ParseBitrateKbps(text, kbps)) {
            target_kbps = kbps;
            std::printf("[URL] %s bit rate: %d kbit/s\n", label, kbps);
        } else {
            std::printf("[URL] ignored invalid %s bit rate '%s' (use e.g. 500k, 2M or 500000; %d..%d kbit/s)\n",
                        label, text, kMinBitrateKbps, kMaxBitrateKbps);
        }
    };
    auto apply_sample_point = [&](UrlParam which, const char* label, float& target_pct) {
        if (!GetUrlParam(which, text, sizeof(text))) return;
        float pct = 0.0f;
        if (ParseSamplePointPct(text, pct)) {
            target_pct = pct;
            std::printf("[URL] %s sample point: %.1f%%\n", label, pct);
        } else {
            std::printf("[URL] ignored invalid %s sample point '%s' (use e.g. 87.5 or 0.875; %.0f..%.0f %%)\n",
                        label, text, kMinSamplePointPct, kMaxSamplePointPct);
        }
    };

    // They are the defaults of every adapter added later; each adapter can still be changed on its own
    apply_bitrate(URL_BAUDRATE, "nominal", defaults_.target_nom_kbps);
    apply_sample_point(URL_SAMPLE_POINT, "nominal", defaults_.target_nom_sp);
    apply_bitrate(URL_DATA_BAUDRATE, "data", defaults_.target_data_kbps);
    apply_sample_point(URL_DATA_SAMPLE_POINT, "data", defaults_.target_data_sp);
}

double AppUI::GetNowMs() const {
    return emscripten_get_now() - start_time_ms_;
}

// ============================================================================
// Device slots
// ============================================================================

// Transfers of the driver go through the page's bridge to the worker
void BridgeTransport::ControlOut(uint8_t request, uint16_t value, uint16_t index, const uint8_t* data, int length, int id) {
    WebUsbBridge::GetInstance().ControlTransferOut(dev_, request, value, index, data, length, id);
}
void BridgeTransport::ControlIn(uint8_t request, uint16_t value, uint16_t index, uint16_t length, int id) {
    WebUsbBridge::GetInstance().ControlTransferIn(dev_, request, value, index, length, id);
}
void BridgeTransport::CommandOut(int id, const uint8_t* data, int length) {
    WebUsbBridge::GetInstance().CommandOut(dev_, id, data, length);
}
void BridgeTransport::StartRx(int endpoint, int size, int flags, int tx_queue_bytes) {
    WebUsbBridge::GetInstance().StartRxPump(dev_, endpoint, size, flags, tx_queue_bytes);
}
void BridgeTransport::StopRx() {
    WebUsbBridge::GetInstance().StopRxPump(dev_);
}

void AppUI::InitDeviceDefaults(DeviceSlot& d) const {
    d.target_nom_kbps = defaults_.target_nom_kbps;
    d.target_nom_sp = defaults_.target_nom_sp;
    d.target_data_kbps = defaults_.target_data_kbps;
    d.target_data_sp = defaults_.target_data_sp;
    d.enable_fd = defaults_.enable_fd;
    d.enable_loopback = defaults_.enable_loopback;
    d.enable_listen_only = defaults_.enable_listen_only;

    InitAdapterState(d);
    RecalculateTimings(d);
}

void AppUI::RecalculateTimings(DeviceSlot& d) {
    ::RecalculateTimings(d, d);
}

void AppUI::ApplyProtocol(DeviceSlot& d, CanProtocolType protocol) {
    ApplyProtocolDefaults(d, d, protocol);
}

void AppUI::CreateDriver(int dev, CanProtocolType protocol) {
    DeviceSlot& d = devices_[dev];
    d.transport = BridgeTransport(dev);
    d.adapter = CreateAdapter(protocol, dev, d, d, d.transport, *this);
}

bool AppUI::IsBusOn(int dev) const {
    return ValidDevice(dev) && devices_[dev].used && devices_[dev].connected && devices_[dev].channel_open;
}

int AppUI::ConnectedDeviceCount() const {
    int n = 0;
    for (const DeviceSlot& d : devices_) {
        if (d.used && d.connected) ++n;
    }
    return n;
}

int AppUI::BusOnDeviceCount() const {
    int n = 0;
    for (int dev = 0; dev < kMaxDevices; ++dev) {
        if (IsBusOn(dev)) ++n;
    }
    return n;
}

bool AppUI::IsMultiChannel(int dev) const {
    if (!ValidDevice(dev) || !devices_[dev].used) return false;
    const DeviceSlot& d = devices_[dev];
    if (d.info.channel > 0) return true;
    if (d.is_serial) return false;
    if (d.has_config && d.config.icount > 0 && d.protocol == PROTOCOL_GS_USB_CANDLELIGHT) return true;
    for (int i = 0; i < kMaxDevices; ++i) if (i != dev && devices_[i].used && devices_[i].info.channel > 0 && devices_[i].info.parent == dev) return true;
    return false;
}

std::string AppUI::DevName(int dev) const {
    if (!ValidDevice(dev)) return "?";
    const DeviceSlot& d = devices_[dev];
    if (!d.used) return dev_names_[dev].empty() ? std::to_string(dev + 1) : dev_names_[dev];
    std::string name = std::to_string(d.dev_no > 0 ? d.dev_no : dev + 1);
    if (IsMultiChannel(dev)) name += "." + std::to_string(d.info.channel + 1);
    dev_names_[dev] = name;
    return name;
}

int AppUI::DevOrder(int dev) const {
    if (!ValidDevice(dev) || !devices_[dev].used) return 1000 + dev;
    const DeviceSlot& d = devices_[dev];
    return (d.dev_no > 0 ? d.dev_no : dev + 1) * kMaxChannels + d.info.channel;
}

std::vector<int> AppUI::DevicesInOrder() const {
    std::vector<int> out;
    for (int i = 0; i < kMaxDevices; ++i) if (devices_[i].used) out.push_back(i);
    std::sort(out.begin(), out.end(), [&](int a, int b) { return DevOrder(a) < DevOrder(b); });
    return out;
}

std::string AppUI::DeviceLabel(int dev) const {
    if (!ValidDevice(dev)) return "?";
    const DeviceSlot& d = devices_[dev];
    std::string name = d.info.product;
    if (name.empty()) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04X:%04X", d.info.vid, d.info.pid);
        name = buf;
    }
    std::string label = DevName(dev) + ": " + name;
    if (!d.info.serial.empty()) label += " (S/N " + d.info.serial + ")";
    if (IsMultiChannel(dev)) label += " channel " + std::to_string(d.info.channel + 1);
    return label;
}

void AppUI::DeviceCombo(const char* label, int& value, const char* all_label, float width) {
    if (value >= 0 && (!ValidDevice(value) || !devices_[value].used)) value = kTargetAllDevices;   // slot removed meanwhile

    const std::string preview = (value < 0) ? std::string(all_label) : DeviceLabel(value);
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo(label, preview.c_str())) {
        if (ImGui::Selectable(all_label, value < 0)) value = kTargetAllDevices;
        for (int dev : DevicesInOrder()) {
            ImVec4 color;
            const char* state = DeviceStateText(devices_[dev], color);
            const std::string text = DeviceLabel(dev) + "  [" + state + "]";
            ImGui::PushID(dev);
            if (ImGui::Selectable(text.c_str(), value == dev)) value = dev;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
}

void AppUI::OnDeviceAdded(int dev, const UsbDeviceInfo& info) {
    if (!ValidDevice(dev)) return;
    DeviceSlot& d = devices_[dev];
    const bool fresh = !d.used;
    if (fresh) {
        InitDeviceDefaults(d);
        d.serial_baud = new_serial_baud_;
        if (info.is_serial) ApplyProtocol(d, PROTOCOL_SLCAN);
        CreateDriver(dev, info.is_serial ? PROTOCOL_SLCAN : PROTOCOL_GS_USB_CANDLELIGHT);   // a USB adapter's driver is replaced if it is PEAK
    }

    d.used = true;
    d.info = info;
    // A further channel of a multi-channel adapter: the driver addresses that channel; the protocol choice is the adapter's (the firmware
    // runs every channel in the same protocol), so a new channel slot takes it from channel 0
    d.channel = info.channel > 0 && info.channel < kMaxChannels ? info.channel : 0;
    // The number the user sees: a channel has the number of its adapter; an adapter the smallest one no other adapter has
    if (d.channel > 0 && ValidDevice(info.parent) && devices_[info.parent].used) {
        d.dev_no = devices_[info.parent].dev_no;
    } else if (fresh || d.dev_no <= 0) {
        int n = 1;
        for (bool taken = true; taken; ) {
            taken = false;
            for (int i = 0; i < kMaxDevices; ++i)
                if (i != dev && devices_[i].used && devices_[i].info.channel == 0 && devices_[i].dev_no == n) { taken = true; ++n; break; }
        }
        d.dev_no = n;
    }
    if (fresh && d.channel > 0 && ValidDevice(info.parent) && devices_[info.parent].used) d.use_elmue = devices_[info.parent].use_elmue;
    d.is_serial = info.is_serial;
    d.slcan_probed = false;
    d.connecting = true;
    d.connected = false;
    d.channel_opening = false;
    d.channel_open = false;
    d.endpoints.clear();
    d.status.clear();

    if (selected_dev_ < 0 || !devices_[selected_dev_].used) selected_dev_ = dev;
}

// The Dev column of the frame tables: once a second channel was started (at the same time as the first or after it) the tables hold
// frames of two channels, from then on they tell them apart. Adding, connecting or removing an adapter alone does not show it.
void AppUI::UpdateDevColumn() {
    if (show_dev_column_) return;
    for (int dev = 0; dev < kMaxDevices; ++dev)
        if (devices_[dev].used && devices_[dev].channel_open) ran_slots_[dev] = true;
    int ran = 0;
    for (bool r : ran_slots_) ran += r ? 1 : 0;
    if (ran > 1) show_dev_column_ = true;
}

std::string AppUI::PinsUnavailable(int dev) const {
    if (!ValidDevice(dev) || !devices_[dev].used) return "no device";
    const int root = ChannelRoot(dev);
    const DeviceSlot& d = devices_[root];
    if (!d.connected) return "the adapter is not connected";
    if (d.protocol != PROTOCOL_GS_USB_CANDLELIGHT || !d.adapter) return "only CANable 2.5 adapters (gs_usb with the Elmue protocol) have pin requests";
    std::string why = d.adapter->PinsUnavailable();
    if (!why.empty()) return why;
    // the firmware runs one protocol for the whole adapter: a channel started in the legacy protocol switches the pin requests off
    for (int c : ChannelSiblings(root)) {
        const DeviceSlot& ch = devices_[c];
        if ((ch.channel_open || ch.channel_opening) && !ch.elmue_active) return "channel " + DevName(c) + " runs the legacy protocol (stop it, or use Elmue)";
    }
    return std::string();
}

void AppUI::SetPin(int dev, uint16_t pin, ElmPinOp op) {
    if (!PinsUnavailable(dev).empty()) return;
    const int root = ChannelRoot(dev);
    devices_[root].adapter->SetPin(pin, op);
    AddLog(0, root, "pin " + PinName(pin) + ": " + CanProtocolElmue::PinOpText(op));
}

void AppUI::ReadPin(int dev, uint16_t pin) {
    if (!PinsUnavailable(dev).empty()) return;
    devices_[ChannelRoot(dev)].adapter->ReadPin(pin);
}

void AppUI::OnDeviceOpened(int dev, const DeviceOpenInfo& open) {
    if (!ValidDevice(dev) || !devices_[dev].used) return;
    DeviceSlot& d = devices_[dev];
    d.connecting = false;
    d.connected = true;
    d.endpoints = open.endpoints;

    // The protocol is known now: a PEAK adapter replaces the gs_usb driver every USB adapter starts with. The driver then asks the
    // adapter what it is (gs_usb: constants and description, SLCAN: 'V'; PEAK: the worker read the firmware info already).
    if (!d.adapter || d.adapter->Protocol() != open.protocol) CreateDriver(dev, open.protocol);
    d.adapter->OnOpened(open);
    AddLog(0, dev, std::string("opened (") + CanProtocolName(open.protocol) + (open.endpoints.empty() ? "" : ", " + open.endpoints) + ")");
}

void AppUI::OnDeviceClosed(int dev, const std::string& reason) {
    if (!ValidDevice(dev) || !devices_[dev].used) return;
    DeviceSlot& d = devices_[dev];
    d.connecting = false;
    d.connected = false;
    d.channel_opening = false;
    d.channel_open = false;
    d.elmue_active = false;
    d.hw_timestamps_active = false;
    d.status = (reason == "closed by host") ? std::string() : reason;
    if (reason == "closed by host") AddLog(0, dev, "closed");
    else AddLog(reason.empty() ? 0 : 2, dev, reason.empty() ? std::string("closed") : "closed: " + reason);
}

// ----------------------------------------------------------------------------
// Event log
// ----------------------------------------------------------------------------

static constexpr size_t kLogMaxLines = 600;
static constexpr size_t kLogMaxText = 400;
static const char* kLogStorageKey = "dearfdcan.log";

EM_JS(void, js_log_store, (const char* key, const char* text), {
    try { localStorage.setItem(UTF8ToString(key), UTF8ToString(text)); } catch (e) { /* storage blocked or full */ }
});

EM_JS(int, js_log_load, (const char* key, char* out, int size), {
    try {
        const s = localStorage.getItem(UTF8ToString(key));
        if (!s) return 0;
        stringToUTF8(s, out, size);
        return 1;
    } catch (e) { return 0; }
});

EM_JS(void, js_log_time, (char* out, int size), {
    const d = new Date();
    const p = (n, w) => String(n).padStart(w, '0');
    stringToUTF8(p(d.getHours(), 2) + ':' + p(d.getMinutes(), 2) + ':' + p(d.getSeconds(), 2) + '.' + p(d.getMilliseconds(), 3), out, size);
});

void AppUI::AddLog(int level, int dev, const std::string& text) {
    char stamp[24] = "";
    js_log_time(stamp, sizeof(stamp));
    std::string line = stamp;
    line += "  ";
    if (ValidDevice(dev)) line += "dev " + DevName(dev) + ": ";
    line += text.size() > kLogMaxText ? text.substr(0, kLogMaxText) + "..." : text;
    log_.push_back({level, line});
    while (log_.size() > kLogMaxLines) log_.pop_front();
    log_dirty_ = true;
}

void AppUI::OnLog(int dev, int level, const std::string& text) {
    AddLog(level >= 2 ? 2 : 1, dev, text);
}

// The log as text: one line per entry, "<level>|<line>"; stored at most once a second
void AppUI::SaveLog() {
    std::string all;
    for (const LogLine& l : log_) {
        if (l.level < 0) continue;                        // markers
        all += static_cast<char>('0' + l.level);
        all += '|';
        all += l.text;
        all += '\n';
    }
    js_log_store(kLogStorageKey, all.c_str());
    log_dirty_ = false;
}

void AppUI::LoadLog() {
    log_loaded_ = true;
    static char buf[1 << 18];
    buf[0] = '\0';
    if (!js_log_load(kLogStorageKey, buf, sizeof(buf))) return;
    std::deque<LogLine> previous;
    const char* p = buf;
    while (*p) {
        const char* end = std::strchr(p, '\n');
        const size_t n = end ? static_cast<size_t>(end - p) : std::strlen(p);
        if (n >= 3 && p[1] == '|' && p[0] >= '0' && p[0] <= '2') previous.push_back({p[0] - '0', std::string(p + 2, n - 2)});
        if (!end) break;
        p = end + 1;
    }
    if (previous.empty()) return;
    previous.push_back({-1, "---- the lines above are from the previous session ----"});
    log_.insert(log_.begin(), previous.begin(), previous.end());
    while (log_.size() > kLogMaxLines) log_.pop_front();
}

// Bus load / error / state / text lines of the worker core (Elmue protocol, PEAK)
void AppUI::OnAdapterEvents(int dev, const std::string& lines) {
    if (!ValidDevice(dev) || !devices_[dev].used || !devices_[dev].adapter) return;
    devices_[dev].adapter->OnEvents(lines);

    // The adapter's own error reports (TX buffer overflow, bus off, ...) go to the event log, at most one line a second per adapter
    const DeviceSlot& d = devices_[dev];
    if (d.error_reports < err_seen_[dev]) err_seen_[dev] = 0;          // the counter was reset (the adapter was opened again)
    if (d.error_reports > err_seen_[dev]) {
        const uint32_t n = d.error_reports - err_seen_[dev];
        const double now = GetNowMs();
        if (now - err_log_ms_[dev] >= 1000.0) {
            err_log_ms_[dev] = now;
            err_seen_[dev] = d.error_reports;
            AddLog(1, dev, "adapter error report" + (n > 1 ? " (+" + std::to_string(n) + ")" : std::string()) + ": " +
                           (d.last_error_text.empty() ? std::string("(no details)") : d.last_error_text));
        }
    }
}

void AppUI::OnNotice(int dev, const std::string& text) {
    OnNotice("Device " + DevName(dev) + ": " + text);
}

void AppUI::OnNotice(const std::string& text) {
    notice_ = text;
    notice_time_ms_ = GetNowMs();
    AddLog(1, -1, text);
}

void AppUI::OnControlDataReceived(int dev, int request, const uint8_t* data, int length) {
    if (!ValidDevice(dev) || !devices_[dev].used) return;
    if (devices_[dev].adapter) devices_[dev].adapter->OnControlIn(request, data, length);
    // gs_usb: the description says how many channels the adapter has; every further one gets a slot of its own
    if (request == GS_USB_BREQ_DEVICE_CONFIG) OpenFurtherChannels(dev);
}

// The slot of channel 0 of the adapter of `dev` (itself for a single-channel adapter)
int AppUI::ChannelRoot(int dev) const {
    if (!ValidDevice(dev)) return dev;
    const DeviceSlot& d = devices_[dev];
    return d.info.channel > 0 && ValidDevice(d.info.parent) ? d.info.parent : dev;
}

// The other slots of the same multi-channel adapter
std::vector<int> AppUI::ChannelSiblings(int dev) const {
    std::vector<int> out;
    if (!ValidDevice(dev) || !devices_[dev].used || devices_[dev].is_serial) return out;
    const int root = ChannelRoot(dev);
    for (int i = 0; i < kMaxDevices; ++i) {
        if (i == dev || !devices_[i].used || devices_[i].is_serial) continue;
        if (i == root || (devices_[i].info.channel > 0 && devices_[i].info.parent == root)) out.push_back(i);
    }
    return out;
}

void AppUI::OpenFurtherChannels(int dev) {
    DeviceSlot& d = devices_[dev];
    if (d.is_serial || d.channel != 0 || !d.has_config || d.protocol != PROTOCOL_GS_USB_CANDLELIGHT) return;
    const int channels = std::min<int>(d.config.icount + 1, kMaxChannels);
    if (channels < 2) return;
    for (int c = 1; c < channels; ++c) {
        const int slot = WebUsbBridge::GetInstance().OpenChannel(dev, c);
        if (slot >= 0) AddLog(0, slot, "channel " + std::to_string(c + 1) + " of device " + std::to_string(d.dev_no));
        else AddLog(1, dev, "channel " + std::to_string(c + 1) + " of " + std::to_string(channels) + " has no free device slot");
    }
}

// Control OUT results arrive in submission order per adapter. The channel counts as open only after the last step of the start
// sequence was acknowledged; any failure of the start sequence rolls it back (see can_adapter.cpp).
void AppUI::OnControlOutDone(int dev, int request, bool ok) {
    if (!ValidDevice(dev) || !devices_[dev].used) return;
    if (!devices_[dev].adapter) return;
    const bool was_open = devices_[dev].channel_open;
    devices_[dev].adapter->OnControlOutDone(request, ok);
    if (!was_open && devices_[dev].channel_open) AddLog(0, dev, "BUS ON");
}

// The worker core owns parsing, per-ID aggregation (count, cycle time from adapter timestamps) and
// the trace queue. Rows arrive as complete latest states, so applying them is a plain overwrite.
// Core times are on the performance.now() timeline; subtract our start time to match GetNowMs().
void AppUI::OnSnapshot(const SnapshotView& snapshot) {
    for (uint32_t i = 0; i < snapshot.n_table; ++i) {
        WireTableRecord rec;
        std::memcpy(&rec, snapshot.table + static_cast<size_t>(i) * sizeof(rec), sizeof(rec));
        rec.entry.last_rx_time_ms -= start_time_ms_;
        id_table_[rec.key] = rec.entry;
    }

    if (trace_paused_) return;
    for (uint32_t i = 0; i < snapshot.n_trace; ++i) {
        TraceEntry entry;
        std::memcpy(&entry, snapshot.trace + static_cast<size_t>(i) * sizeof(entry), sizeof(entry));
        entry.timestamp_sec -= start_time_ms_ / 1000.0;
        rx_trace_.push_back(entry);
    }
    while (rx_trace_.size() > 2000) {
        rx_trace_.pop_front();
    }
}

void AppUI::StartCanChannel(int dev) {
    if (!ValidDevice(dev)) return;
    DeviceSlot& d = devices_[dev];
    if (!d.used || !d.connected || d.channel_opening || d.channel_open || !d.adapter) return;
    d.adapter->Start();      // the sequence and the receive pump; the channel is open when the driver saw the last acknowledgement
    AddLog(0, dev, d.channel_opening ? "start sequence sent" : "start refused");
}

// 120 ohm termination resistor of the adapter (GS_CAN_FEATURE_TERMINATION): switched at once, and again at every channel start
void AppUI::SetTermination(int dev, bool on) {
    DeviceSlot& d = devices_[dev];
    d.termination_on = on;
    if (d.connected && d.adapter) d.adapter->SetTermination(on);
}

void AppUI::RecoverBusOff(int dev) {
    if (!ValidDevice(dev) || !devices_[dev].adapter || !devices_[dev].adapter->CanRecoverBusOff()) return;
    devices_[dev].adapter->RecoverBusOff();
    AddLog(0, dev, "bus off recovery requested");
}

void AppUI::StopCanChannel(int dev) {
    if (!ValidDevice(dev) || !devices_[dev].adapter) return;
    devices_[dev].adapter->Stop();
    AddLog(0, dev, "BUS OFF");
}

// Closes the adapter, forgets its slot and everything that referred to it
void AppUI::RemoveDevice(int dev) {
    if (!ValidDevice(dev) || !devices_[dev].used) return;
    // channel 0 of a multi-channel adapter: its other channels go with it (they share its USB device)
    if (devices_[dev].info.channel == 0) {
        for (int c : ChannelSiblings(dev)) if (devices_[c].info.parent == dev) RemoveDevice(c);
    }
    if (devices_[dev].channel_open || devices_[dev].channel_opening) StopCanChannel(dev);
    WebUsbBridge::GetInstance().RemoveDevice(dev);
    devices_[dev].adapter.reset();      // the driver refers to the slot: it goes first
    devices_[dev] = DeviceSlot();

    for (PeriodicTxJob& job : periodic_jobs_) {
        if (job.target == dev) job.enabled = false;   // its adapter is gone: do not silently retarget
    }
    if (tx_target_ == dev) tx_target_ = kTargetAllDevices;
    if (trace_filter_dev_ == dev) trace_filter_dev_ = -1;
    if (table_filter_dev_ == dev) table_filter_dev_ = -1;

    if (selected_dev_ == dev) {
        selected_dev_ = -1;
        for (int i = 0; i < kMaxDevices; ++i) {
            if (devices_[i].used) { selected_dev_ = i; break; }
        }
    }
}

// ============================================================================
// Transmit
// ============================================================================

CanMessage AppUI::BuildComposerMessage() const {
    CanMessage msg;
    msg.id = static_cast<uint32_t>(tx_id_) & (tx_is_ext_ ? 0x1FFFFFFFU : 0x7FFU);
    msg.is_extended = tx_is_ext_;
    msg.is_fd = tx_is_fd_;
    msg.is_brs = tx_is_fd_ && tx_is_brs_;
    msg.is_rtr = !tx_is_fd_ && tx_is_rtr_;
    msg.is_tx_echo = false;

    int clamped_dlc = std::clamp(tx_dlc_, 0, tx_is_fd_ ? 15 : 8);
    msg.dlc = static_cast<uint8_t>(clamped_dlc);

    size_t target_len = msg.is_fd ? CanProtocolHandler::DlcToBytes(msg.dlc) : std::min<uint8_t>(msg.dlc, 8);
    if (!msg.is_rtr) {
        msg.payload = ParseHexPayload(tx_payload_, target_len);
        if (msg.payload.size() < target_len) {
            msg.payload.resize(target_len, 0x00);
        }
    }
    return msg;
}

void AppUI::LoadMessageIntoComposer(const CanMessage& msg, int target, int cycle_ms, const std::string& comment) {
    tx_id_ = static_cast<int>(msg.id);
    tx_is_ext_ = msg.is_extended;
    tx_is_fd_ = msg.is_fd;
    tx_is_brs_ = msg.is_brs;
    tx_is_rtr_ = msg.is_rtr;
    tx_dlc_ = msg.dlc;
    tx_cycle_ms_ = cycle_ms;
    tx_target_ = (ValidDevice(target) && devices_[target].used) ? target : kTargetAllDevices;

    std::string hex = FormatHexPayload(msg.payload);
    std::strncpy(tx_payload_, hex.c_str(), sizeof(tx_payload_) - 1);
    tx_payload_[sizeof(tx_payload_) - 1] = '\0';

    std::strncpy(tx_comment_, comment.c_str(), sizeof(tx_comment_) - 1);
    tx_comment_[sizeof(tx_comment_) - 1] = '\0';

    show_composer_ = true;
}

bool AppUI::TargetHasOpenChannel(int target) const {
    return (target == kTargetAllDevices) ? BusOnDeviceCount() > 0 : IsBusOn(target);
}

// Sends one frame to one adapter, or to every adapter that is BUS ON. Returns the number of adapters.
int AppUI::SendFrame(const CanMessage& msg, int target) {
    int sent = 0;
    for (int dev = 0; dev < kMaxDevices; ++dev) {
        if (target != kTargetAllDevices && target != dev) continue;
        if (!IsBusOn(dev) || !devices_[dev].adapter) continue;
        // The transfer format is the driver's business (an Elmue message carries a marker of its own, so one is built per adapter)
        const std::vector<uint8_t> bytes = devices_[dev].adapter->BuildTx(msg);
        if (bytes.empty()) {
            // only a classic (Lawicel) serial adapter refuses a frame
            OnNotice(dev, "CAN FD frames cannot be sent through a classic (Lawicel) adapter");
            continue;
        }
        WebUsbBridge::GetInstance().TransferOut(dev, 0, bytes.data(), static_cast<int>(bytes.size()));
        ++sent;
    }
    return sent;
}

void AppUI::TransmitSingleMessage(const CanMessage& msg, int target, bool record_in_history, int associated_cycle_ms, const std::string& comment) {
    SendFrame(msg, target);

    if (!record_in_history) return;

    double now_sec = GetNowMs() / 1000.0;

    // Update existing entry if identical message to the same target is already in history
    for (auto& item : tx_history_) {
        if (item.target == target &&
            item.msg.id == msg.id &&
            item.msg.is_extended == msg.is_extended &&
            item.msg.is_fd == msg.is_fd &&
            item.msg.is_brs == msg.is_brs &&
            item.msg.is_rtr == msg.is_rtr &&
            item.msg.dlc == msg.dlc &&
            item.msg.payload == msg.payload)
        {
            item.sent_count++;
            item.last_sent_sec = now_sec;
            if (!comment.empty()) item.comment = comment;
            return;
        }
    }

    TxHistoryEntry new_entry;
    new_entry.msg = msg;
    new_entry.target = target;
    new_entry.cycle_time_ms = associated_cycle_ms;
    new_entry.sent_count = 1;
    new_entry.last_sent_sec = now_sec;
    new_entry.comment = comment;
    tx_history_.push_back(new_entry);
}

void AppUI::ProcessPeriodicJobs(double now_ms) {
    for (auto& job : periodic_jobs_) {
        if (!job.enabled || job.cycle_ms <= 0) continue;
        if (!TargetHasOpenChannel(job.target)) continue;

        if (now_ms >= job.next_send_ms) {
            TransmitSingleMessage(job.msg, job.target, false);
            job.tx_count++;

            if (job.auto_inc_byte_index >= 0 &&
                job.auto_inc_byte_index < static_cast<int>(job.msg.payload.size()))
            {
                job.msg.payload[job.auto_inc_byte_index]++;
            }

            if (now_ms - job.next_send_ms > job.cycle_ms * 5) {
                job.next_send_ms = now_ms + job.cycle_ms;
            } else {
                job.next_send_ms += job.cycle_ms;
            }
        }
    }
}

float AppUI::RenderMenuBar() {
    float bar_height = 0.0f;
    if (ImGui::BeginMainMenuBar()) {
        bar_height = ImGui::GetWindowSize().y;

        if (ImGui::BeginMenu("Devices")) {
            RenderAddDeviceMenu();
            ImGui::Separator();
            ImGui::MenuItem("Devices window", nullptr, &show_devices_window_);
            ImGui::BeginDisabled(selected_dev_ < 0);
            ImGui::MenuItem("Settings of the selected device", nullptr, &show_dev_settings_);
            ImGui::EndDisabled();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("TX")) {
            if (ImGui::MenuItem("Send message...")) OpenComposer(nullptr, tx_target_);
            ImGui::TextDisabled("(or click a selected frame in a table: it becomes the template)");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("RX", nullptr, &show_trace_window_);
            ImGui::MenuItem("RX statistics", nullptr, &show_id_table_window_);
            ImGui::MenuItem("TX history", nullptr, &show_history_window_);
            ImGui::Separator();
            ImGui::MenuItem("Devices", nullptr, &show_devices_window_);
            ImGui::MenuItem("Event log (connections, losses, errors)", nullptr, &show_log_window_);
            ImGui::MenuItem("Benchmark (transmit stress test)", nullptr, &show_bench_window_);
            ImGui::Separator();
            if (ImGui::BeginMenu("Time format")) {
                if (ImGui::MenuItem("Relative (s since the page was loaded)", nullptr, time_format_ == TIME_RELATIVE)) time_format_ = TIME_RELATIVE;
                if (ImGui::MenuItem("Epoch (Unix s.us)", nullptr, time_format_ == TIME_EPOCH)) time_format_ = TIME_EPOCH;
                if (ImGui::MenuItem("Date and time (local, yyyy-mm-dd hh:mm:ss.us)", nullptr, time_format_ == TIME_DATETIME)) time_format_ = TIME_DATETIME;
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Tile RX / RX statistics / TX history with the browser window", nullptr, &auto_tile_layout_);
            ImGui::EndMenu();
        }

        ImGui::Separator();
        const int connected = ConnectedDeviceCount();
        if (connected > 0) {
            ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.4f, 1.0f), "%d device%s connected, %d BUS ON",
                               connected, connected == 1 ? "" : "s", BusOnDeviceCount());
            const UsbStats& us = WebUsbBridge::GetInstance().GetStats();
            ImGui::Separator();
            ImGui::TextDisabled("frames %u  trace drop %u  gaps %u",
                                us.frames_total, us.trace_dropped, us.snapshot_gaps);
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "no device connected");
        }
        // the last message of the bridge or a driver, for 15 s
        if (!notice_.empty() && GetNowMs() - notice_time_ms_ < 15000.0) {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", notice_.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", notice_.c_str());
        }

        ImGui::EndMainMenuBar();
    }
    return bar_height;
}

void AppUI::KeepBelowDevicePanel() {
    if (!show_devices_window_ || devices_panel_bottom_ <= 0.0f) return;
    const ImVec2 pos = ImGui::GetWindowPos();
    if (pos.y < devices_panel_bottom_) ImGui::SetWindowPos(ImVec2(pos.x, devices_panel_bottom_));
}

void AppUI::PlaceWindow(float x, float y, float w, float h) {
    const ImGuiCond cond = auto_tile_layout_ ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
    ImGui::SetNextWindowPos(ImVec2(x, y), cond);
    ImGui::SetNextWindowSize(ImVec2(w, h), cond);
}

// ============================================================================
// Workspace: RX, RX statistics and TX history. They are placed once (or tiled with the browser window when chosen); the other windows
// appear where ImGui puts them (devices, event log, benchmark) or at the mouse (the composer).
// ============================================================================
void AppUI::Render() {
    double now_ms = GetNowMs();
    if (!log_loaded_) LoadLog();
    if (log_dirty_ && now_ms - log_saved_ms_ >= 1000.0) { log_saved_ms_ = now_ms; SaveLog(); }

    ProcessPeriodicJobs(now_ms);
    ProcessBenchmark(now_ms);
    UpdateDevColumn();

    const float menu_h = RenderMenuBar();
    const ImVec2 display_size = ImGui::GetIO().DisplaySize;

    // the device table right under the menu bar; the other windows stay below it
    float top = menu_h;
    if (show_devices_window_) {
        RenderDevicesWindow(menu_h, display_size.x);
        top = devices_panel_bottom_;
    } else {
        devices_panel_bottom_ = 0.0f;
    }

    // the first placement of the workspace: RX statistics and RX side by side, TX history below
    const float pad = 4.0f;
    const float usable_w = std::max(600.0f, display_size.x - pad * 3.0f);
    const float usable_h = std::max(450.0f, display_size.y - top - pad * 3.0f);
    const float left_w = std::floor(usable_w * 0.5f);
    const float top_h = std::floor(usable_h * 0.62f);
    const float y1 = top + pad, y2 = y1 + top_h + pad;

    if (show_trace_window_) {
        PlaceWindow(pad, y1, left_w, top_h);
        RenderRxTraceWindow();
    }
    if (show_id_table_window_) {
        PlaceWindow(pad * 2.0f + left_w, y1, usable_w - left_w, top_h);
        RenderRxStatsWindow(now_ms);
    }
    if (show_history_window_) {
        PlaceWindow(pad, y2, usable_w + pad, usable_h - top_h);
        RenderTxHistoryWindow(now_ms);
    }
    if (show_dev_settings_) RenderDeviceSettingsWindow();
    if (show_composer_)     RenderComposerWindow(now_ms);
    if (show_log_window_)   RenderLogWindow();
    if (show_bench_window_) RenderBenchmarkWindow();
}
