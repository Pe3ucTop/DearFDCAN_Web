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

// Benchmark: transmit stress test
// ----------------------------------------------------------------------------

BenchCounters AppUI::BenchNow() const {
    BenchCounters c;
    const BenchConfig& cfg = bench_.config();
    auto entry = [&](int dev) -> const IdTableEntry* {
        if (dev < 0 || dev >= kMaxDevices) return nullptr;
        auto it = id_table_.find(MakeCanIdKey(static_cast<uint8_t>(dev), bench_.TestId(), cfg.extended));
        return it == id_table_.end() ? nullptr : &it->second;
    };
    // the sequence number the test frames carry in their first four data bytes (TxBenchmark::NextFrame)
    auto seq = [](const IdTableEntry& e) -> int64_t {
        const CanPayload& p = e.last_msg.payload;
        if (p.size() < 4) return -1;
        return static_cast<int64_t>(static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
                                    static_cast<uint32_t>(p[3]) << 24);
    };
    if (const IdTableEntry* e = entry(cfg.tx_dev)) {
        c.echo = e->count;
        c.echo_seq = seq(*e);
    }
    if (const IdTableEntry* e = entry(cfg.rx_dev)) {
        c.rx = e->count;
        c.rx_seq = seq(*e);
        c.rx_max_gap_ms = e->max_cycle_ms;
    }
    if (cfg.tx_dev >= 0 && cfg.tx_dev < kMaxDevices) {
        const UsbDeviceStats& ds = WebUsbBridge::GetInstance().GetDeviceStats(cfg.tx_dev);
        c.tx_errors = ds.tx_errors;
        c.tx_dropped = ds.tx_dropped;
        c.tx_gate_ms = ds.tx_gate_ms;
        c.tx_transfers = ds.tx_transfers;
        c.tx_frames = ds.tx_frames;
        c.tx_out_ms = ds.tx_out_ms;
        c.tx_out_max_ms = ds.tx_out_max_ms;
        c.tx_taken = ds.tx_taken;
        c.tx_queue_dropped = ds.tx_queue_dropped;
        c.bus_load_pct = devices_[cfg.tx_dev].bus_load;
    }
    return c;
}

bool AppUI::StartBenchmark(const SweepRun* run, int duration_s) {
    bench_note_.clear();
    if (!ValidDevice(bench_tx_) || !IsBusOn(bench_tx_)) { bench_note_ = "Choose a sender that is BUS ON."; return false; }
    const int rx = (ValidDevice(bench_rx_) && devices_[bench_rx_].used) ? bench_rx_ : -1;
    if (rx == bench_tx_) { bench_note_ = "The receiver must be another adapter."; return false; }
    if (rx >= 0 && !IsBusOn(rx)) { bench_note_ = "The receiver is not BUS ON."; return false; }
    const bool no_echo = run ? run->no_echo : bench_no_echo_;
    if (no_echo && rx < 0) { bench_note_ = "Without tx echoes a receiver has to count the frames."; return false; }
    if (no_echo && !devices_[bench_tx_].elmue_active) { bench_note_ = "Without tx echoes: only a gs_usb sender in the Elmue protocol."; return false; }

    BenchConfig cfg;
    cfg.tx_dev = bench_tx_;
    cfg.rx_dev = rx;
    cfg.fd = bench_fd_;
    cfg.brs = bench_brs_;
    cfg.extended = bench_ext_;
    cfg.bytes = bench_bytes_;
    cfg.rate_fps = run ? run->rate : bench_rate_;
    cfg.window = run && run->window > 0 ? run->window : bench_window_;
    cfg.queue_fill = run ? run->fill : (bench_fill_mode_ ? bench_queue_fill_ : 0);
    cfg.no_echo = no_echo;
    cfg.duration_s = duration_s > 0 ? duration_s : bench_duration_;
    // Every run gets IDs of its own, in steps of 8 (the sender's device number is added) over what is left of the ID space above the first ID
    const uint32_t id_top = bench_ext_ ? 0x1FFFFFFFU : 0x7FFU;
    const uint32_t id_slots = std::max<uint32_t>(1U, (id_top - std::min<uint32_t>(id_top, static_cast<uint32_t>(bench_id_)) - 7U) / 8U + 1U);
    cfg.id = static_cast<uint32_t>(bench_id_) + (static_cast<uint32_t>(bench_runs_++) % id_slots) * 8U;
    if (cfg.fd && !devices_[cfg.tx_dev].enable_fd) cfg.fd = false;       // the channel was not started with CAN FD
    const DeviceSlot& d = devices_[cfg.tx_dev];

    // The counters are cumulative: the transport's, and the table rows of the IDs if they were used before (the ID space wraps after many
    // runs, and the table keeps its rows), so all are remembered as the base
    const UsbDeviceStats& ds = WebUsbBridge::GetInstance().GetDeviceStats(cfg.tx_dev);
    BenchStart base;
    auto row_count = [&](int dev) -> uint64_t {
        if (dev < 0) return 0;
        auto it = id_table_.find(MakeCanIdKey(static_cast<uint8_t>(dev), TxBenchmark::TestIdOf(cfg, cfg.tx_dev), cfg.extended));
        return it == id_table_.end() ? 0 : it->second.count;
    };
    base.echo = row_count(cfg.tx_dev);
    base.rx = row_count(cfg.rx_dev);
    base.tx_errors = ds.tx_errors;
    base.tx_dropped = ds.tx_dropped;
    base.tx_gate_ms = ds.tx_gate_ms;
    base.tx_transfers = ds.tx_transfers;
    base.tx_frames = ds.tx_frames;
    base.tx_out_ms = ds.tx_out_ms;
    base.tx_taken = ds.tx_taken;
    base.tx_queue_dropped = ds.tx_queue_dropped;
    bench_.Start(cfg, d.target_nom_kbps, d.target_data_kbps, GetNowMs(), base);
    bench_run_fifo_ = run ? run->fifo_slots : bench_fifo_;
    bench_legacy_echo_ = LegacyGsEchoes(cfg.tx_dev);
    bench_adapters_ = BenchAdapterLine("sender", cfg.tx_dev) + (cfg.rx_dev >= 0 ? BenchAdapterLine("receiver", cfg.rx_dev) : std::string());
    bench_run_inflight_ = run && run->inflight > 0 ? run->inflight : bench_inflight_;
    WebUsbBridge::GetInstance().SetTxMode(cfg.tx_dev, bench_run_fifo_, cfg.no_echo, bench_run_inflight_);
    bench_rate_ms_ = GetNowMs();
    bench_rate_n_ = 0;
    bench_rate_now_ = 0.0;
    AddLog(0, cfg.tx_dev, "benchmark started: " + std::to_string(cfg.bytes) + " bytes " + (cfg.fd ? (cfg.brs ? "FD+BRS" : "FD") : "classic") +
                          ", " + (cfg.rate_fps > 0 ? std::to_string(cfg.rate_fps) + " frames/s" : std::string("as fast as possible")) +
                          ", ID 0x" + [&] { char b[16]; std::snprintf(b, sizeof(b), "%X", static_cast<unsigned>(bench_.TestId())); return std::string(b); }() +
                          (bench_run_fifo_ > 0 ? ", at most " + std::to_string(bench_run_fifo_) + " frames on the adapter" : std::string()) +
                          (bench_run_inflight_ > 1 ? ", " + std::to_string(bench_run_inflight_) + " USB transfers in flight" : std::string()) +
                          (cfg.no_echo ? ", without tx echoes" : "") +
                          (cfg.rate_fps > 0 ? std::string() : bench_.config().queue_fill > 0 ? ", " + std::to_string(bench_.config().queue_fill) + " frames kept in the worker's queue"
                                                                                               : ", window " + std::to_string(cfg.window)));
    return true;
}

void AppUI::StartSweep() {
    bench_note_.clear();
    if (!ValidDevice(bench_tx_) || !IsBusOn(bench_tx_)) { bench_note_ = "Choose a sender that is BUS ON."; return; }
    const DeviceSlot& d = devices_[bench_tx_];
    const bool fd = bench_fd_ && d.enable_fd;
    SweepConfig sc;
    sc.start_fps = bench_sweep_start_;
    sc.loss_limit_pct = bench_loss_limit_;
    const double us = TxBenchmark::FrameBusUs(fd, fd && bench_brs_, bench_ext_, TxBenchmark::NormalizeBytes(fd, bench_bytes_), d.target_nom_kbps, d.target_data_kbps);
    sc.max_fps = us > 0.0 ? 1e6 / us : 0.0;
    // A firmware with a transmit ring: its whole ring against the 64 frames of the older firmware, else fewer frames than the 64
    const bool ring = d.has_board && d.board.tx_queue_bytes > 0;
    sc.fifo_slots = bench_sweep_slots_ ? (ring ? std::vector<int>{0, ELM_TX_QUEUE_SLOTS, 32} : std::vector<int>{0, 32, 16}) : std::vector<int>{bench_fifo_};
    sc.also_no_echo = bench_sweep_no_echo_;
    if (bench_sweep_windows_) sc.windows = {50, 100, 150, 200};
    if (bench_sweep_fill_) { sc.fill = bench_queue_fill_; sc.fill_inflight = {1, 2, 3}; }
    if (sc.also_no_echo) {
        const int rx = (ValidDevice(bench_rx_) && devices_[bench_rx_].used) ? bench_rx_ : -1;
        if (rx < 0 || rx == bench_tx_ || !d.elmue_active) {
            bench_note_ = "Without tx echoes: a receiver and a gs_usb sender in the Elmue protocol are needed.";
            return;
        }
    }
    sweep_.Start(sc);
    AddLog(0, bench_tx_, "find the maximum: fixed-rate runs of " + std::to_string(bench_sweep_step_s_) + " s from " + std::to_string(sc.start_fps) +
                         " frames/s, at most " + std::to_string(static_cast<int>(sc.max_fps)) + " (the bit rates)");
    StartSweepRun();
}

static std::string SweepSlots(int slots);

void AppUI::StartSweepRun() {
    SweepRun run;
    if (sweep_.Next(run)) {
        if (!StartBenchmark(&run, bench_sweep_step_s_)) {
            sweep_.Stop();
            AddLog(1, bench_tx_, "find the maximum stopped: " + bench_note_);
        }
        return;
    }
    for (const SweepBest& b : sweep_.best()) {
        char line[200];
        std::snprintf(line, sizeof(line), "find the maximum, %s%s: %d frames/s without losses (%.0f on the bus)%s", SweepSlots(b.fifo_slots).c_str(),
                      b.no_echo ? " without echoes" : "", b.rate, b.fps,
                      b.bus_limited ? ", the most the bit rates allow" : (b.rate == 0 ? ", even the first rate lost frames" : ""));
        AddLog(0, bench_.config().tx_dev, line);
    }
}

// The frame limit of a sweep variant: "the adapter's queue" or "N frames"
static std::string SweepSlots(int slots) {
    return slots > 0 ? "at most " + std::to_string(slots) + " frames on the adapter" : std::string("the adapter's whole queue");
}

// "echo", "no echo", or "w 150" for an echo-paced run with that window
static std::string SweepMode(const SweepPoint& p) {
    if (p.window > 0) return "w " + std::to_string(p.window);
    if (p.fill > 0) return std::string(p.no_echo ? "fill ne" : "fill") + (p.inflight > 0 ? " x" + std::to_string(p.inflight) : std::string());
    return p.no_echo ? "no echo" : "echo";
}

std::string AppUI::SweepReportText() const {
    if (sweep_.points().empty()) return std::string();
    char b[256];
    std::snprintf(b, sizeof(b), "Find the maximum: runs of %d s, a run passes with at most %.2f %% lost%s\n"
                  "  frames  mode       rate  on bus  lost %%  dropped  echoes missing  queue full %%  frames/transfer  transfer ms avg/max\n",
                  bench_sweep_step_s_, sweep_.config().loss_limit_pct, sweep_.Active() ? " (still running)" : "");
    std::string text = b;
    for (const SweepPoint& p : sweep_.points()) {
        std::snprintf(b, sizeof(b), "  %6s  %-8s  %6d  %6.0f  %6.2f  %7u  %14lld  %12.0f  %15.1f  %9.1f / %-5u  %s\n",
                      p.fifo_slots > 0 ? std::to_string(p.fifo_slots).c_str() : "all", SweepMode(p).c_str(), p.rate, p.fps, p.loss_pct,
                      static_cast<unsigned>(p.tx_dropped), static_cast<long long>(p.echoes_missing), p.gate_closed_pct, p.frames_per_transfer,
                      p.tx_out_avg_ms, static_cast<unsigned>(p.tx_out_max_ms), p.pass ? "ok" : "LOSSES");
        text += b;
    }
    for (const SweepBest& s : sweep_.best()) {
        std::snprintf(b, sizeof(b), "  result with %s%s: %d frames/s without losses (%.0f on the bus)%s\n", SweepSlots(s.fifo_slots).c_str(),
                      s.no_echo ? " without echoes" : "", s.rate, s.fps,
                      s.bus_limited ? ", the most the bit rates allow" : "");
        text += b;
    }
    return text;
}

void AppUI::ProcessBenchmark(double now_ms) {
    if (!bench_.Active()) return;
    if (bench_.state() == TxBenchmark::State::Running && !IsBusOn(bench_.config().tx_dev)) bench_.Stop(now_ms, "aborted: the sender is not BUS ON any more");
    const BenchCounters now = BenchNow();
    const int n = bench_.Due(now_ms, now);
    for (int i = 0; i < n; ++i) SendFrame(bench_.NextFrame(), bench_.config().tx_dev);
    const bool was_active = bench_.Active();
    bench_.Update(now_ms, now);
    if (was_active && bench_.state() == TxBenchmark::State::Done) {
        const BenchResult& r = bench_.result();
        WebUsbBridge::GetInstance().SetTxMode(bench_.config().tx_dev, 0, false);
        char b[240];
        std::snprintf(b, sizeof(b), "benchmark %s: %llu sent, %llu echoed, %.0f frames/s (%.0f %% of the bit rate's maximum)%s%s",
                      r.stop_reason.c_str(), static_cast<unsigned long long>(r.sent), static_cast<unsigned long long>(r.echoed), r.fps,
                      r.efficiency_pct, r.has_receiver ? (r.lost == 0 ? ", nothing lost" : ", FRAMES LOST") : "",
                      r.has_receiver && r.echoes_missing != 0 ? (", " + std::to_string(r.echoes_missing) + " echoes missing").c_str() : "");
        AddLog(r.has_receiver && r.lost != 0 && !sweep_.Active() ? 2 : 0, bench_.config().tx_dev, b);
        if (sweep_.Active()) {
            sweep_.Report(r);
            StartSweepRun();
        }
    }
}

std::string AppUI::BenchAdapterLine(const char* role, int dev) const {
    if (!ValidDevice(dev)) return std::string();
    const DeviceSlot& d = devices_[dev];
    std::string line = std::string("  ") + role + " " + DeviceLabel(dev);
    if (d.has_board) line += ", " + std::string(d.board.mcu_name) + " " + d.board.board_name;
    if (d.has_config && d.config.sw_version) { char v[24]; std::snprintf(v, sizeof(v), ", firmware 0x%X", static_cast<unsigned>(d.config.sw_version)); line += v; }
    if (d.elmue_active) line += ", tx queue " + TxQueueText(dev);
    auto timing = [&](int kbps, float sp, const GsDeviceBittiming& bt) {
        char b[96];
        std::snprintf(b, sizeof(b), "%d kbit/s %.1f %% (brp %u, %u tq)", kbps, sp, static_cast<unsigned>(bt.brp),
                      static_cast<unsigned>(1 + bt.prop_seg + bt.phase_seg1 + bt.phase_seg2));
        return std::string(b);
    };
    line += ", " + timing(d.target_nom_kbps, d.target_nom_sp, d.nom_bt);
    if (d.enable_fd) line += ", data " + timing(d.target_data_kbps, d.target_data_sp, d.data_bt);
    if (d.elmue_active) line += ", Elmue";
    else if (LegacyGsEchoes(dev)) line += ", legacy gs_usb (an echo: the adapter took the frame)";
    return line + "\n";
}

// A gs_usb adapter running the legacy protocol: its tx echo is sent when the frame is stored in its transmit FIFO (the "fake echo" of the
// candleLight firmware), not when it was on the bus; a frame it discards gets no echo but an error frame (CANable 2.5 firmware 0x261119)
bool AppUI::LegacyGsEchoes(int dev) const {
    if (!ValidDevice(dev)) return false;
    const DeviceSlot& d = devices_[dev];
    return d.protocol == PROTOCOL_GS_USB_CANDLELIGHT && !d.elmue_active && !d.is_serial;
}

int AppUI::TxQueueFrames(int dev, int bytes) const {
    if (!ValidDevice(dev)) return ELM_TX_QUEUE_SLOTS;
    const DeviceSlot& d = devices_[dev];
    if (!d.has_board || d.board.tx_queue_bytes == 0) return ELM_TX_QUEUE_SLOTS;
    const int room = static_cast<int>(d.board.tx_queue_bytes) - ELM_TX_QUEUE_RESERVE;
    return std::clamp(room / ElmTxQueueCost(bytes), 1, kElmueTxFramesMax);
}

std::string AppUI::TxQueueText(int dev) const {
    if (!ValidDevice(dev) || !devices_[dev].elmue_supported || !devices_[dev].has_board) return std::string();
    const DeviceSlot& d = devices_[dev];
    if (d.board.tx_queue_bytes == 0) return std::to_string(ELM_TX_QUEUE_SLOTS) + " frames";
    return std::to_string(d.board.tx_queue_bytes) + " bytes ring";
}

std::string AppUI::BenchReportText() const {
    const BenchResult& r = bench_.result();
    const BenchConfig& c = bench_.config();
    char b[1024];
    std::snprintf(b, sizeof(b),
        "Benchmark (%s): sender %s, %s, %d bytes, %s%s, ID 0x%X\n"
        "  time %.2f s, sent %llu, echoed %llu%s\n"
        "  %.0f frames/s, payload %.0f kbit/s, bus time per frame %.1f us, at most %.0f frames/s -> %.0f %% of it, bus load %.0f %%\n"
        "  tx errors %u, dropped %u%s\n",
        r.stop_reason.c_str(), DevName(c.tx_dev).c_str(), c.fd ? (c.brs ? "CAN FD + BRS" : "CAN FD") : "classic CAN", c.bytes,
        c.rate_fps > 0 ? (std::to_string(c.rate_fps) + " frames/s").c_str() : "as fast as possible", c.no_echo ? ", without tx echoes" : "",
        static_cast<unsigned>(bench_.TestId()),
        r.seconds, static_cast<unsigned long long>(r.sent), static_cast<unsigned long long>(r.echoed),
        r.has_receiver ? (", received by " + DevName(c.rx_dev) + ": " + std::to_string(r.received) + ", lost " + std::to_string(r.lost) +
                          ", longest gap " + (r.rx_max_gap_ms >= 0.0 ? std::to_string(static_cast<int>(r.rx_max_gap_ms)) + " ms" : std::string("n/a (ID used before)"))).c_str() : "",
        r.fps, r.data_kbps, r.bus_us_per_frame, r.max_fps, r.efficiency_pct, r.busload_pct,
        r.tx_errors, r.tx_dropped, r.adapter_busload_pct >= 0 ? (", the adapter reports a bus load of " + std::to_string(r.adapter_busload_pct) + " %").c_str() : "");
    std::string text = b + bench_adapters_;
    if (bench_legacy_echo_)
        text += "  the sender runs the legacy gs_usb protocol: an echo says the adapter took the frame, not that it was on the bus" +
                std::string(r.has_receiver ? "" : " (choose a receiver to count the frames on the bus)") + "\n";
    const int holds = TxQueueFrames(c.tx_dev, c.bytes);
    const int used = bench_run_fifo_ > 0 ? std::min(bench_run_fifo_, holds) : holds;
    char more[640];
    std::snprintf(more, sizeof(more), "  page fed the sender %.0f times/s%s, %s: %lld\n"
                  "  adapter queue (%d of the %d frames it holds%s) without room %.0f %% of the time, %u USB transfers with %.1f frames each, %d at once\n"
                  "  a transfer took %.1f ms on average, %u ms at most (a full queue holds it back: no error)\n", r.ui_fps,
                  r.window > 0 ? (", window " + std::to_string(r.window) + ", " + std::to_string(static_cast<int>(r.avg_waiting)) + " waiting on average").c_str()
                  : r.queue_fill > 0 ? (", " + std::to_string(r.queue_fill) + " frames kept in the worker's queue, " + std::to_string(static_cast<int>(r.avg_waiting)) +
                                        " there on average (the adapter sets the pace)").c_str()
                  : ", fixed rate",
                  r.has_receiver ? "echoes missing (the frames arrived without one)" : "sent without an echo",
                  static_cast<long long>(r.has_receiver ? r.echoes_missing : r.unechoed), used, holds,
                  TxQueueText(c.tx_dev).empty() ? "" : (" of this size, " + TxQueueText(c.tx_dev)).c_str(), r.gate_closed_pct,
                  static_cast<unsigned>(r.tx_transfers), r.frames_per_transfer, bench_run_inflight_, r.tx_out_avg_ms, static_cast<unsigned>(r.tx_out_max_ms));
    return text + more;
}

void AppUI::RenderBenchmarkWindow() {
    ImGui::SetNextWindowSize(ImVec2(560, 520), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(80, 100), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Benchmark (transmit stress test)###bench", &show_bench_window_)) {
        ImGui::End();
        return;
    }
    KeepBelowDevicePanel();
    const bool active = bench_.Active() || sweep_.Active();
    ImGui::TextWrapped("One adapter sends numbered frames with an ID of its own; the tx echoes of that adapter say how many were put on the bus, a second "
                       "adapter on the same bus (the receiver) says how many arrived. Every run uses new IDs, so the Receive Table gets rows of its own. "
                       "Connect both adapters to the same bus with termination.");
    ImGui::Separator();

    ImGui::BeginDisabled(active);
    DeviceCombo("Sender", bench_tx_, "(choose)", 260.0f);
    DeviceCombo("Receiver", bench_rx_, "(none: count the echoes only)", 260.0f);
    ImGui::Checkbox("CAN FD", &bench_fd_);
    ImGui::SameLine();
    ImGui::BeginDisabled(!bench_fd_);
    ImGui::Checkbox("BRS", &bench_brs_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Checkbox("29 bit ID", &bench_ext_);
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("Data bytes", &bench_bytes_, 1, 8);
    bench_bytes_ = TxBenchmark::NormalizeBytes(bench_fd_, bench_bytes_);
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("Duration (s)", &bench_duration_, 1, 10);
    bench_duration_ = std::clamp(bench_duration_, 1, 600);
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("Rate (frames/s, 0 = as fast as possible)", &bench_rate_, 100, 1000);
    bench_rate_ = std::clamp(bench_rate_, 0, 100000);
    ImGui::BeginDisabled(bench_rate_ > 0);
    if (ImGui::RadioButton("Keep the worker's queue full", bench_fill_mode_)) bench_fill_mode_ = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("Window of echoes", !bench_fill_mode_)) bench_fill_mode_ = false;
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the worker's queue full: the page keeps that many frames waiting in the worker, which puts them on the\n"
                                                  "wire as fast as the adapter takes them (its transmit queue, the echoes, the NAK of its USB endpoint):\n"
                                                  "the rate is the adapter's. Window of echoes: no more frames than the window wait for an echo; the\n"
                                                  "page refills it once per display frame, so the rate is about window / the page's round trip.");
    ImGui::SetNextItemWidth(120.0f);
    if (bench_fill_mode_) {
        ImGui::InputInt("Frames kept in the worker's queue", &bench_queue_fill_, 100, 500);
        bench_queue_fill_ = std::clamp(bench_queue_fill_, 50, 3000);
    } else {
        ImGui::InputInt("Frames waiting for their echo", &bench_window_, 10, 50);
        bench_window_ = std::clamp(bench_window_, 1, kElmueTxFramesMax);
    }
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("Frames on the adapter at most (0 = its queue; gs_usb / Elmue)", &bench_fifo_, 8, 16);
    bench_fifo_ = std::clamp(bench_fifo_, 0, kElmueTxFramesMax);
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The worker puts no more frames on the wire than the adapter's transmit queue has room for: 64 frames,\n"
                                                  "or with a newer firmware a ring of bytes (8 + the data rounded up to 4 per frame, board info).\n"
                                                  "A number above 0 limits it further, e.g. 64 to compare a ring with the older queue.");
    if (ValidDevice(bench_tx_) && !TxQueueText(bench_tx_).empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("sender: %s, %d frames of %d bytes", TxQueueText(bench_tx_).c_str(), TxQueueFrames(bench_tx_, bench_bytes_), bench_bytes_);
    }
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("USB transfers in flight (gs_usb / Elmue with blobs)", &bench_inflight_, 1, 1);
    bench_inflight_ = std::clamp(bench_inflight_, 1, 4);
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How many TX blobs the worker has on the way to the sender at once. With 1 the next blob is sent only\n"
                                                  "when the browser reported the previous one done: a late report leaves the adapter without frames.\n"
                                                  "With more the next one already waits at the USB host. Back to 1 when the run is over.");
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("First ID", &bench_id_, 16, 256, ImGuiInputTextFlags_CharsHexadecimal);
    bench_id_ = std::clamp(bench_id_, 1, 0x700);

    ImGui::Checkbox("Find the maximum", &bench_find_max_);
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Fixed-rate runs that grow by 30 %% while no frame is lost, then halve the interval between the last\n"
                                                  "rate that passed and the first that failed. The result is the highest rate the sender takes\n"
                                                  "without losses (a receiver counts them; without one, the frames that got no echo).");
    if (bench_find_max_) {
        ImGui::Indent();
        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputInt("First rate (frames/s)", &bench_sweep_start_, 500, 2000);
        bench_sweep_start_ = std::clamp(bench_sweep_start_, 10, 100000);
        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputInt("Seconds per run", &bench_sweep_step_s_, 1, 5);
        bench_sweep_step_s_ = std::clamp(bench_sweep_step_s_, 1, 60);
        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputFloat("Allowed loss (%)", &bench_loss_limit_, 0.05f, 0.5f, "%.2f");
        bench_loss_limit_ = std::clamp(bench_loss_limit_, 0.0f, 10.0f);
        ImGui::Checkbox("Repeat with fewer frames on the adapter (64 and 32 with a ring, else 32 and 16)", &bench_sweep_slots_);
        ImGui::Checkbox("Repeat without tx echoes", &bench_sweep_no_echo_);
        ImGui::Checkbox("Then echo-paced runs with windows 50, 100, 150, 200", &bench_sweep_windows_);
        ImGui::Checkbox("Then runs that keep the worker's queue full, with 1, 2 and 3 USB transfers in flight", &bench_sweep_fill_);
        ImGui::Unindent();
    } else {
        ImGui::Checkbox("Without tx echoes", &bench_no_echo_);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("gs_usb in the Elmue protocol: the frames go with marker 0, so the adapter sends no tx echo (less USB IN\n"
                                                  "traffic and work in the firmware). The receiver counts the frames; the worker cannot count the adapter's\n"
                                                  "FIFO then, so a blob holds at most the FIFO slots and the firmware's own back pressure decides the rest.");
    ImGui::EndDisabled();

    if (!active && !sweep_.Active()) {
        if (ImGui::Button("Start")) {
            if (bench_find_max_) StartSweep(); else StartBenchmark();
        }
    } else if (ImGui::Button("Stop")) {
        sweep_.Stop();
        bench_.Stop(GetNowMs(), "stopped");
    }
    if (sweep_.Active()) {
        ImGui::SameLine();
        ImGui::Text("finding the maximum: run %zu, about %d more", sweep_.points().size() + 1, sweep_.runs_planned_hint());
    }
    if (!bench_note_.empty()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "%s", bench_note_.c_str()); }
    ImGui::Separator();

    if (bench_.state() == TxBenchmark::State::Running || bench_.state() == TxBenchmark::State::Draining) {
        const BenchCounters now = BenchNow();
        const double now_ms = GetNowMs();
        const double sec = std::max(bench_.elapsed_ms(now_ms) / 1000.0, 0.001);
        // The same figure the result reports: frames on the bus (the receiver's count when there is one) over the time of the sending, so
        // the average does not fall while the run drains; the rate of the last second is shown next to it
        const bool by_receiver = bench_.config().rx_dev >= 0 && now.rx > 0;
        const uint64_t on_bus = by_receiver ? now.rx : now.echo;
        if (now_ms - bench_rate_ms_ >= 1000.0 || bench_rate_ms_ > now_ms) {
            bench_rate_now_ = bench_rate_ms_ > now_ms || on_bus < bench_rate_n_ ? 0.0 : (on_bus - bench_rate_n_) * 1000.0 / (now_ms - bench_rate_ms_);
            bench_rate_ms_ = now_ms;
            bench_rate_n_ = on_bus;
        }
        ImGui::Text("%s %.1f s: sent %llu, echoed %llu%s",
                    bench_.state() == TxBenchmark::State::Running ? "Running" : "Finishing", sec,
                    static_cast<unsigned long long>(bench_.sent()), static_cast<unsigned long long>(now.echo),
                    bench_.config().rx_dev >= 0 ? (", received " + std::to_string(now.rx)).c_str() : "");
        ImGui::Text("Average %.0f frames/s (the last second: %.0f)", on_bus / sec, bench_rate_now_);
        ImGui::ProgressBar(static_cast<float>(sec / bench_.config().duration_s), ImVec2(-1.0f, 0.0f));
    } else if (bench_.state() == TxBenchmark::State::Done && bench_.result().valid) {
        const BenchResult& r = bench_.result();
        ImGui::Text("Result (%s)", r.stop_reason.c_str());
        if (ImGui::BeginTable("##benchresult", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            auto row = [](const char* name, const std::string& value, bool bad = false) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(name);
                ImGui::TableNextColumn();
                if (bad) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.40f, 1.0f));
                ImGui::TextUnformatted(value.c_str());
                if (bad) ImGui::PopStyleColor();
            };
            auto num = [](double v, const char* fmt) { char b[48]; std::snprintf(b, sizeof(b), fmt, v); return std::string(b); };
            row("Time", num(r.seconds, "%.2f s"));
            row("Frames sent / echoed", std::to_string(r.sent) + " / " + std::to_string(r.echoed));
            if (r.has_receiver) {
                if (r.echoes_missing != 0) row("Echoes missing", std::to_string(r.echoes_missing) + " (the frames arrived, the sender reported no echo for them)", true);
            } else if (r.unechoed != 0) {
                row("Sent without an echo", std::to_string(r.unechoed) + " (a failed transfer loses every frame in it; choose a receiver to tell; see the Event log)", r.unechoed > 0);
            }
            row("Page feeds the sender", num(r.ui_fps, "%.0f times/s") + (r.window > 0 ? ", window " + std::to_string(r.window) + ", " + num(r.avg_waiting, "%.0f") + " waiting on average" : std::string(", fixed rate")));
            row("Adapter FIFO had no free slot", num(r.gate_closed_pct, "%.0f %% of the time") + " (the echoes come back too late to keep it full)");
            row("USB transfers carrying the frames", std::to_string(r.tx_transfers) + ", " + num(r.frames_per_transfer, "%.1f") + " frames each");
            row("Rate", num(r.fps, "%.0f frames/s") + ", payload " + num(r.data_kbps, "%.0f kbit/s"));
            row("What the bit rates allow", num(r.max_fps, "%.0f frames/s") + " (" + num(r.bus_us_per_frame, "%.1f us per frame, no stuff bits") + ")");
            row("Reached", num(r.efficiency_pct, "%.0f %% of it"));
            row("Computed bus load", num(r.busload_pct, "%.0f %%"));
            if (r.adapter_busload_pct >= 0) row("Bus load reported by the adapter", std::to_string(r.adapter_busload_pct) + " %");
            if (r.has_receiver) {
                row("Received by the receiver", std::to_string(r.received));
                row("Lost (never arrived)", std::to_string(r.lost), r.lost != 0);
                row("Longest gap at the receiver", r.rx_max_gap_ms >= 0.0 ? num(r.rx_max_gap_ms, "%.1f ms") : std::string("n/a (the ID was used before; Reset Table gives fresh rows)"));
            }
            row("Transmit errors / dropped", std::to_string(r.tx_errors) + " / " + std::to_string(r.tx_dropped), r.tx_errors != 0 || r.tx_dropped != 0);
            ImGui::EndTable();
        }
        if (ImGui::Button("Copy result")) ImGui::SetClipboardText((BenchReportText() + SweepReportText()).c_str());
        ShowClipboardStatus();
    } else {
        ImGui::TextDisabled("No run yet.");
    }

    // The runs of "find the maximum" and the result for every number of FIFO slots
    if (!sweep_.points().empty()) {
        ImGui::Separator();
        for (const SweepBest& b : sweep_.best())
            ImGui::Text("%s%s: %d frames/s without losses (%.0f on the bus)%s", SweepSlots(b.fifo_slots).c_str(), b.no_echo ? " without echoes" : "", b.rate, b.fps,
                        b.bus_limited ? ", the most the bit rates allow" : "");
        const ImGuiTableFlags tf = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY;
        if (ImGui::BeginTable("##sweep", 10, tf, ImVec2(0.0f, 180.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            for (const char* h : {"Frames", "Mode", "Rate", "On bus", "Lost %", "Dropped", "Echoes missing", "Queue full %", "Frames/transfer", ""}) ImGui::TableSetupColumn(h);
            ImGui::TableHeadersRow();
            for (const SweepPoint& p : sweep_.points()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); if (p.fifo_slots > 0) ImGui::Text("%d", p.fifo_slots); else ImGui::TextUnformatted("all");
                ImGui::TableNextColumn(); ImGui::TextUnformatted(SweepMode(p).c_str());
                ImGui::TableNextColumn(); ImGui::Text("%d", p.rate);
                ImGui::TableNextColumn(); ImGui::Text("%.0f", p.fps);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", p.loss_pct);
                ImGui::TableNextColumn(); ImGui::Text("%u", static_cast<unsigned>(p.tx_dropped));
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(p.echoes_missing));
                ImGui::TableNextColumn(); ImGui::Text("%.0f", p.gate_closed_pct);
                ImGui::TableNextColumn(); ImGui::Text("%.1f", p.frames_per_transfer);
                ImGui::TableNextColumn();
                if (p.pass) ImGui::TextUnformatted("ok"); else ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.40f, 1.0f), "losses");
            }
            ImGui::EndTable();
        }
        if (!bench_.Active() && !sweep_.Active() && ImGui::Button("Copy runs")) ImGui::SetClipboardText(SweepReportText().c_str());
    }
    ImGui::End();
}
