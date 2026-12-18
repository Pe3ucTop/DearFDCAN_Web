#pragma once
#include "can_adapter.h"
#include "can_protocol.h"
#include "can_wire.h"
#include "benchmark.h"
#include "webusb_bridge.h"
#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <vector>
#include <string>
#include <cstdint>

// Transmit target meaning "every adapter whose CAN channel is open"
constexpr int kTargetAllDevices = -1;

// Sorts a table view, but only when it is not in order already: rows that arrive in a growing sequence (the trace in time order, IDs
// in ascending order) are checked in one pass instead of being sorted again every frame. `less` must be a strict weak order.
template <typename It, typename Less>
void SortUnlessSorted(It first, It last, Less less) {
    if (!std::is_sorted(first, last, less)) std::sort(first, last, less);
}

// Frames the worker may have on an Elmue gs_usb adapter at most (usb_worker.js): a firmware without a transmit ring holds 64
// (ELM_TX_QUEUE_SLOTS), one with a ring holds frames by their size, up to the marker space of the echoes
constexpr int kElmueTxFramesMax = 250;

// How the frame times are shown (the same in the RX, RX statistics and TX history windows)
enum TimeFormat : int {
    TIME_RELATIVE = 0,    // seconds since the page was loaded, "12.345678"
    TIME_EPOCH,           // Unix time in seconds, "1765790493.123456"
    TIME_DATETIME         // local date and time, "2026-12-15 10:21:33.123456"
};

// One row of the frame tables (RX, RX statistics, TX history, periodic jobs): the columns are the same in all of them (FrameColumn),
// a cell a window has nothing for stays empty
struct FrameRow {
    const CanMessage* msg = nullptr;
    double time_ms = -1.0;        // page time of the frame (ms since the page was loaded), < 0: none
    int dev = kTargetAllDevices;  // slot of the adapter, kTargetAllDevices = "all"
    char dir = 'R';               // 'R' received, 'T' transmitted (echo or sent), 'E' error report of the adapter, 'P' periodic job, 'p' paused job
    uint64_t count = 0;           // 0: none
    double cycle_ms = 0.0;        // <= 0: none
    const std::string* info = nullptr;     // comment of a sent frame
    const CanPayload* prev = nullptr;      // RX statistics: the payload before, changed bytes are marked while `fresh`
    bool fresh = false;
    uint64_t key = 0;             // identifies the row for the selection (stable while the row exists)
    size_t index = 0;             // the window's own index of the row (history entry, job)
};

// What a click in a frame table asks for
struct FrameTableResult {
    int row = -1;                 // the row (index into the rows given) clicked / right-clicked
    bool use_as_template = false; // the selected row was clicked again (or "Use as template" in its menu): open the composer with it
};

// Sent History item for re-selection and quick re-transmission
struct TxHistoryEntry {
    CanMessage msg;
    int target = kTargetAllDevices;   // device number or kTargetAllDevices
    int cycle_time_ms = 0;
    uint32_t sent_count = 0;
    double last_sent_sec = 0.0;
    std::string comment;
};

// Periodic transmit job (PCAN-View Transmit List item)
struct PeriodicTxJob {
    bool enabled = true;
    CanMessage msg;
    int target = kTargetAllDevices;   // device number or kTargetAllDevices
    int cycle_ms = 100;
    int auto_inc_byte_index = -1; // -1 = disabled, 0..63 = payload byte index to increment
    double next_send_ms = 0.0;
    uint64_t tx_count = 0;
    std::string comment;
};

// The transfers of one adapter's driver, sent through the page's bridge to the worker
class BridgeTransport : public ITransport {
public:
    explicit BridgeTransport(int dev = 0) : dev_(dev) {}
    void ControlOut(uint8_t request, uint16_t value, uint16_t index, const uint8_t* data, int length, int id = -1) override;
    void ControlIn(uint8_t request, uint16_t value, uint16_t index, uint16_t length, int id = -1) override;
    void CommandOut(int id, const uint8_t* data, int length) override;
    void StartRx(int endpoint, int size, int flags, int tx_queue_bytes = 0) override;
    void StopRx() override;
private:
    int dev_;
};

// One adapter slot (every adapter has its own clock, bus settings and statistics). What the adapter is and does (AdapterState, written
// by its driver) and what the user wants from it (ChannelConfig) are the two base structures from can_adapter.h, so the interface can
// show and edit them directly; the slot adds what only the interface needs. `adapter` is the driver: it refers to the state and the
// configuration inside this slot, so a slot that has a driver must stay where it is (the slots live in a fixed array).
struct DeviceSlot : AdapterState, ChannelConfig {
    using HwFilter = AdapterHwFilter;

    bool used = false;            // slot is occupied (listed in the Devices window)
    bool connecting = false;      // the worker is opening the adapter
    bool connected = false;       // USB interface claimed by the worker
    UsbDeviceInfo info;
    std::string endpoints;        // data interface endpoints as read from the descriptor
    std::string status;           // reason of the last disconnect
    int serial_baud = 115200;     // serial adapters: matters for real UARTs only
    int dev_no = 0;               // the adapter's number as the user sees it (1..); the channels of an adapter share it

    BridgeTransport transport;
    std::unique_ptr<CanAdapter> adapter;   // the driver, created when the adapter is added (serial) or opened (USB)
};

class AppUI : public IAdapterListener {
public:
    AppUI();

    // Render all workspace windows and process periodic transmit timers
    void Render();

    // Presets the nominal/data bit rate and sample point from the page URL query string
    // (baudrate, sample_point, data_baudrate, data_sample_point); formats are in url_params.h.
    // They become the defaults of every adapter that is added afterwards.
    void ApplyUrlParameters();

    // Device events from the bridge (dev = device number / slot)
    void OnDeviceAdded(int dev, const UsbDeviceInfo& info);
    void OnDeviceOpened(int dev, const DeviceOpenInfo& open);
    void OnDeviceClosed(int dev, const std::string& reason);
    void OnNotice(const std::string& text);
    void OnNotice(int dev, const std::string& text) override;      // "Device <name>: text"
    // How a slot is shown: "N" for a single-channel adapter, "N.C" for channel C of the multi-channel adapter N (USB hub style). The
    // number belongs to the adapter (DeviceSlot::dev_no, the smallest free one when it was added); its channels share it.
    std::string DevName(int dev) const;
    bool IsMultiChannel(int dev) const;
    int DevOrder(int dev) const;                   // sort key: adapter number, then channel
    std::vector<int> DevicesInOrder() const;       // the used slots in that order
    // Applies a snapshot from the worker core: changed ID table rows and new trace entries
    void OnSnapshot(const SnapshotView& snapshot);
    void OnControlDataReceived(int dev, int request, const uint8_t* data, int length);
    void OnControlOutDone(int dev, int request, bool ok);
    // Elmue protocol: lines from the worker core ("U<percent>", "T<text>", "E<id>:<data>")
    void OnAdapterEvents(int dev, const std::string& lines);
    // A warning (level 1) or error (2) of the transport in the worker; goes to the event log
    void OnLog(int dev, int level, const std::string& text);

private:
    void SetTermination(int dev, bool on);
    void RecoverBusOff(int dev);     // gs_usb firmware 0x261213: take the channel out of bus off now
    void RenderHwFilters(DeviceSlot& d);
    void StartCanChannel(int dev);
    void StopCanChannel(int dev);
    void RemoveDevice(int dev);

    // Device slots
    static bool ValidDevice(int dev) { return dev >= 0 && dev < kMaxDevices; }
    void InitDeviceDefaults(DeviceSlot& d) const;
    static void RecalculateTimings(DeviceSlot& d);
    static void ApplyProtocol(DeviceSlot& d, CanProtocolType protocol);
    // Dialect an SLCAN adapter is driven in (the user's choice, else what the probe found, else classic)
    static SlcanDialect EffectiveDialect(const DeviceSlot& d) { return ::EffectiveDialect(d, d); }
    // Gives the slot the driver of a protocol (replacing the one it had)
    void CreateDriver(int dev, CanProtocolType protocol);
    bool IsBusOn(int dev) const;
    int ConnectedDeviceCount() const;
    int BusOnDeviceCount() const;
    // "2: CANable 2.0 (S/N 1234)"
    std::string DeviceLabel(int dev) const;
    // Combo box over "all" plus every occupied slot; value is a device number or kTargetAllDevices
    void DeviceCombo(const char* label, int& value, const char* all_label, float width);

    // Monotonic time in milliseconds since startup, on the same timeline the worker core uses for
    // frame times (performance.now() minus start_time_ms_)
    double GetNowMs() const;

    // Transmit helpers. A frame goes to one adapter (or to all open ones); returns how many received it.
    int SendFrame(const CanMessage& msg, int target);
    bool TargetHasOpenChannel(int target) const;
    void TransmitSingleMessage(const CanMessage& msg, int target, bool record_in_history, int associated_cycle_ms = 0, const std::string& comment = "");
    void ProcessPeriodicJobs(double now_ms);
    CanMessage BuildComposerMessage() const;
    void LoadMessageIntoComposer(const CanMessage& msg, int target, int cycle_ms, const std::string& comment);

    // Windows (one file each in ui/). The workspace has three: RX (trace), RX statistics (by ID), TX history; the others open from
    // the menu or a click: devices, device settings, the composer, the event log, the benchmark.
    float RenderMenuBar();
    void RenderAddDeviceMenu();                       // items of the "add a device" popup / menu
    // The device table: right under the menu bar, the width of the page, as high as its rows (devices_panel_bottom_ is where it ends)
    void RenderDevicesWindow(float y, float width);
    // The settings of a row of the device table (a table in the cell): editable while the channel is stopped, text while it runs.
    // `adapter_part`: what belongs to the whole adapter (protocol, serial port); `channel_part`: bit rates, mode, options.
    void RenderSettingsCell(int dev, bool adapter_part, bool channel_part);
    // Keeps the current window below the device table (call after Begin)
    void KeepBelowDevicePanel();
    // GPIO pins of the adapter of `dev` (section of the settings window, ui/gpio_pins.cpp)
    void RenderPinsSection(int dev);
    void RenderDeviceSettingsWindow();
    void RenderComposerWindow(double now_ms);
    void RenderTxHistoryWindow(double now_ms);
    void RenderRxStatsWindow(double now_ms);
    void RenderRxTraceWindow();
    void RenderLogWindow();
    void ShowClipboardStatus();
    // Places a workspace window: tiled (auto layout) or only at its first use
    void PlaceWindow(float x, float y, float w, float h);
    bool WorkspaceTiled() const { return auto_tile_layout_; }

    // Frame tables (ui/frame_table.cpp): the common columns, sorting and rows of the RX, RX statistics and TX history windows.
    // `selected` is the key of the selected row of the window (updated on a click); `context` adds the window's own items to a
    // row's context menu. Returns what was clicked.
    // `time_ordered`: the rows come in time order (no sorting needed by time); `default_sort`: 't' time ascending, 'T' time descending,
    // 'i' CAN ID (until the user clicks a header).
    FrameTableResult FrameTable(const char* id, std::vector<FrameRow>& rows, uint64_t& selected, bool time_ordered, char default_sort,
                                int* rows_built = nullptr, bool autoscroll = false,
                                void (*context)(AppUI& app, const FrameRow& row) = nullptr);
public:
    // GPIO pins of developer boards (gs_usb Elmue, firmware 0x261213): `dev` is any slot of the adapter, the pins are the adapter's
    std::string PinsUnavailable(int dev) const;      // why the adapter cannot now, "" if it can
    void SetPin(int dev, uint16_t pin, ElmPinOp op);
    void ReadPin(int dev, uint16_t pin);
private:
    // A time as chosen in View > Time format
    std::string FormatTime(double page_ms) const;
    // Opens the composer, with a frame as its template (null: as it was) and the adapter it went to / came from
    void OpenComposer(const CanMessage* tmpl, int target, int cycle_ms = 0, const std::string& comment = std::string());

    // Event log: connections, losses and their reasons, the transport's warnings, user notices. It is kept in the browser's
    // localStorage, so what happened before a reload (or a crash of the page) can still be read.
    struct LogLine { int level; std::string text; };   // level 0 info, 1 warning, 2 error
    void AddLog(int level, int dev, const std::string& text);
    void SaveLog();
    void LoadLog();                // the lines of the previous session, once, at the first frame
    std::deque<LogLine> log_;
    bool log_loaded_ = false;
    bool log_dirty_ = false;
    double log_saved_ms_ = 0.0;
    std::array<uint32_t, kMaxDevices> err_seen_ = {};      // error reports of the adapters that are in the log already
    std::array<double, kMaxDevices> err_log_ms_ = {};
    // Rows the Receive Table and the Trace built in the last frame (only the visible ones, see ImGuiListClipper); read by the tests
    int id_table_rows_built_ = 0, trace_rows_built_ = 0;
    bool show_log_window_ = false;
    bool log_autoscroll_ = true;

    // Benchmark window: transmit stress test of one adapter, evaluated from its tx echoes and the frames a second adapter receives
    void RenderBenchmarkWindow();
    // Starts a run with the window's settings; a sweep run gives its rate, FIFO slots and duration. Returns false (bench_note_ says why) if refused.
    bool StartBenchmark(const SweepRun* run = nullptr, int duration_s = -1);
    // "Find the maximum": a series of fixed-rate runs (BenchSweep)
    void StartSweep();
    void StartSweepRun();          // the next run of the sweep, or its summary when it is over
    std::string SweepReportText() const;
    BenchSweep sweep_;
    bool bench_find_max_ = false;
    int bench_sweep_start_ = 1000, bench_sweep_step_s_ = 3;
    float bench_loss_limit_ = 0.1f;   // percent
    bool bench_sweep_slots_ = false;  // also with 32 and 16 FIFO slots
    bool bench_sweep_no_echo_ = false;   // every variant again without tx echoes
    bool bench_sweep_windows_ = false;   // then echo-paced runs with windows 50, 100, 150, 200
    bool bench_no_echo_ = false;      // a single run without tx echoes (needs a receiver; gs_usb Elmue)
    bool bench_fill_mode_ = true;     // rate 0: keep the worker's transmit queue full (the adapter paces) instead of a window of echoes
    int bench_queue_fill_ = 1000;     // frames kept in the worker's queue
    bool bench_sweep_fill_ = true;    // "find the maximum": then runs that keep the worker's queue full, with 1, 2 and 3 transfers in flight
    int bench_inflight_ = 1;          // USB transfers in flight to the sender (TX blobs, gs_usb Elmue), 1..4
    int bench_run_inflight_ = 1;      // the value of the run that was started last
    bool bench_legacy_echo_ = false;  // the sender of the last run ran the legacy gs_usb protocol (its echoes do not mean "on the bus")
    void ProcessBenchmark(double now_ms);
    BenchCounters BenchNow() const;
    std::string BenchReportText() const;
    // "  sender 1: CANable 2.5, STM32G431 Multiboard, firmware 0x261001, 500 kbit/s 87.5 % (brp 20, 16 tq), data 2000 kbit/s 75 % (brp 2, 40 tq)"
    std::string BenchAdapterLine(const char* role, int dev) const;
    // Multi-channel adapters: a slot per channel (see OpenFurtherChannels)
    int ChannelRoot(int dev) const;
    std::vector<int> ChannelSiblings(int dev) const;
    void OpenFurtherChannels(int dev);
    // Frames of `bytes` data bytes the transmit queue of the adapter holds (Elmue): by the size of its ring, else 64
    int TxQueueFrames(int dev, int bytes) const;
    std::string TxQueueText(int dev) const;
    bool LegacyGsEchoes(int dev) const;                // the sender's echoes are the legacy "fake echo" (taken, not on the bus)            // "8192 bytes ring" / "64 frames", empty if not an Elmue adapter
    std::string bench_adapters_;   // the lines of the sender and the receiver as they were at the start of the run
    TxBenchmark bench_;
    bool show_bench_window_ = false;
    int bench_tx_ = kTargetAllDevices, bench_rx_ = kTargetAllDevices;     // device numbers; kTargetAllDevices = not chosen / no receiver
    bool bench_fd_ = true, bench_brs_ = true, bench_ext_ = false;
    int bench_bytes_ = 8, bench_rate_ = 0, bench_window_ = 150, bench_duration_ = 10, bench_id_ = 0x500;
    int bench_run_fifo_ = 0;       // the value of the run that was started last
    int bench_fifo_ = 0;          // frames the worker may have on the sender during the run (0 = what its queue holds; gs_usb / Elmue only)
    int bench_runs_ = 0;           // every run gets IDs of its own, so the counters of the table start at zero
    std::string bench_note_;       // why a start was refused
    double bench_rate_ms_ = 0.0, bench_rate_now_ = 0.0;    // the rate of the last second while a run is shown: time and count of the last sample
    uint64_t bench_rate_n_ = 0;

    double start_time_ms_;

    // Adapters
    std::array<DeviceSlot, kMaxDevices> devices_;
    mutable std::array<std::string, kMaxDevices> dev_names_;   // the last name of every slot: rows of a removed adapter keep it
    DeviceSlot defaults_;          // template for a newly added adapter (URL parameters applied here)
    int selected_dev_;             // adapter shown in the details / settings pane, -1 = none
    int new_serial_baud_ = 115200; // baud rate for the next "Add Serial Port"
    std::string notice_;           // last user-facing message from the bridge
    double notice_time_ms_;

    // Layout mode: when true, the three workspace windows tile and resize with the browser window (default: they stay where they are)
    bool auto_tile_layout_;
    TimeFormat time_format_ = TIME_RELATIVE;
    double epoch_base_ms_ = 0.0;   // Unix time (ms) of page time 0 (the frame times are page times)

    // Window visibility toggles
    bool show_devices_window_;
    bool show_dev_settings_ = false;   // the settings window of selected_dev_
    bool show_composer_;
    bool composer_appearing_ = false;  // the composer was opened this frame: it appears at the mouse
    bool show_history_window_;
    bool show_id_table_window_;
    bool show_trace_window_;
    bool open_add_device_ = false;     // open the "add a device" popup in this frame
    float devices_panel_h_ = 0.0f;     // height the device table needs (measured in the frame before)
    float devices_panel_bottom_ = 0.0f;
    // The Dev column of the frame tables: shown once two channels ran (ran_slots_: the slots whose channel was ever open), and from then on
    bool show_dev_column_ = false;
    std::array<bool, kMaxDevices> ran_slots_ = {};
    void UpdateDevColumn();
    // GPIO pins (settings window)
    bool pins_autoread_ = false;
    double pins_read_ms_ = 0.0;
    int new_pin_port_ = 0, new_pin_no_ = 0;
    uint64_t trace_sel_ = 0, stats_sel_ = 0, history_sel_ = 0, jobs_sel_ = 0;   // selected rows (FrameRow::key)

    // Dedicated Transmit Window state (Composer + Extra Parameters)
    int tx_target_;                // device number or kTargetAllDevices
    int tx_id_;
    bool tx_is_ext_;
    bool tx_is_fd_;
    bool tx_is_brs_;
    bool tx_is_rtr_;
    int tx_dlc_;
    int tx_cycle_ms_;
    int tx_burst_count_;
    int tx_auto_inc_byte_;
    char tx_payload_[256];
    char tx_comment_[64];

    // Data containers for the 4 CAN views
    std::deque<TraceEntry> rx_trace_;
    bool trace_paused_;
    bool trace_autoscroll_;
    int trace_filter_id_;
    int trace_filter_dev_;         // device number or -1 = all
    int table_filter_dev_;         // device number or -1 = all

    std::map<uint64_t, IdTableEntry> id_table_;
    std::vector<TxHistoryEntry> tx_history_;
    std::vector<PeriodicTxJob> periodic_jobs_;
};
