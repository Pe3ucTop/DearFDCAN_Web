#include "benchmark.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr double kDrainMs = 1200.0;         // after the last frame: time for the echoes, the receiver's frames and the worker's once-a-second statistics
constexpr double kNoEchoMs = 1000.0;        // max mode: no echo this long after the start means the adapter does not send any
constexpr int kMaxDueAtOnce = 4000;
constexpr int kMaxQueueFill = 3000;         // the worker's queue holds 4096 frames: room for what the page sends before the counters catch up
}

int TxBenchmark::NormalizeBytes(bool fd, int bytes) {
    bytes = std::clamp(bytes, 0, fd ? 64 : 8);
    if (!fd || bytes <= 8) return bytes;
    static const int sizes[] = {12, 16, 20, 24, 32, 48, 64};
    for (int s : sizes) if (bytes <= s) return s;
    return 64;
}

double TxBenchmark::FrameBusUs(bool fd, bool brs, bool extended, int bytes, int nom_kbps, int data_kbps) {
    bytes = NormalizeBytes(fd, bytes);
    nom_kbps = std::max(nom_kbps, 1);
    data_kbps = std::max(data_kbps, 1);
    if (!fd) return (((extended ? 67 : 47) + 8 * bytes) * 1000.0) / nom_kbps;
    // CAN FD: the arbitration part, BRS bit, ACK, EOF and the interframe space at the nominal rate; ESI, DLC, data, CRC (with its stuff count
    // and delimiter) at the data rate when bit rate switching is on
    const int head = (extended ? 35 : 16) + 13;
    const int crc = bytes <= 16 ? 17 : 21;
    const int data = 10 + 8 * bytes + crc;
    if (!brs) return ((head + data) * 1000.0) / nom_kbps;
    return (head * 1000.0) / nom_kbps + (data * 1000.0) / data_kbps;
}

void TxBenchmark::Start(const BenchConfig& cfg, int nom_kbps, int data_kbps, double now_ms, const BenchStart& base) {
    cfg_ = cfg;
    cfg_.bytes = NormalizeBytes(cfg_.fd, cfg_.bytes);
    cfg_.window = std::clamp(cfg_.window, 1, 250);
    cfg_.queue_fill = cfg_.rate_fps > 0 ? 0 : std::clamp(cfg_.queue_fill, 0, kMaxQueueFill);
    cfg_.duration_s = std::max(cfg_.duration_s, 1);
    if (!cfg_.fd) cfg_.brs = false;
    nom_kbps_ = nom_kbps;
    data_kbps_ = data_kbps;
    base_ = base;
    state_ = State::Running;
    start_ms_ = now_ms;
    last_due_ms_ = now_ms;
    rate_credit_ = 0.0;
    sent_ = 0;
    feeds_ = 0;
    tx_out_max_ms_ = 0;
    stop_counts_ = false;
    stop_echo_ = stop_rx_ = 0;
    waiting_sum_ = 0.0;
    stop_ms_ = 0.0;
    reason_.clear();
    result_ = BenchResult();
}

void TxBenchmark::Stop(double now_ms, const char* reason) {
    if (state_ != State::Running) return;
    state_ = State::Draining;
    stop_ms_ = now_ms;
    reason_ = reason ? reason : "stopped";
}

int TxBenchmark::Due(double now_ms, uint64_t echo, uint64_t rx) {
    BenchCounters now;
    now.echo = echo;
    now.rx = rx;
    return Due(now_ms, now);
}

int TxBenchmark::Due(double now_ms, const BenchCounters& now) {
    const uint64_t echo = now.echo, rx = now.rx;
    if (state_ != State::Running) return 0;
    const double elapsed = now_ms - start_ms_;
    if (elapsed >= cfg_.duration_s * 1000.0) { NoteStop(now); Stop(now_ms, "finished"); return 0; }

    ++feeds_;
    if (cfg_.queue_fill > 0) {
        // frames in the worker's queue: handed over minus taken onto the wire minus dropped (the worker's counters lag a display frame or two,
        // so this is rather too many than too few: the queue never overflows)
        const uint64_t taken = now.tx_taken >= base_.tx_taken ? now.tx_taken - base_.tx_taken : 0;
        const uint64_t dropped = now.tx_queue_dropped >= base_.tx_queue_dropped ? now.tx_queue_dropped - base_.tx_queue_dropped : 0;
        const uint64_t queued = sent_ > taken + dropped ? sent_ - taken - dropped : 0;
        waiting_sum_ += static_cast<double>(queued);
        if (queued >= static_cast<uint64_t>(cfg_.queue_fill)) return 0;
        return std::min(static_cast<int>(cfg_.queue_fill - queued), kMaxDueAtOnce);
    }
    if (cfg_.rate_fps > 0) {
        rate_credit_ += (now_ms - last_due_ms_) * cfg_.rate_fps / 1000.0;
        last_due_ms_ = now_ms;
        rate_credit_ = std::min(rate_credit_, std::max(1.0, cfg_.rate_fps / 10.0));      // after a stall: no more than 100 ms of catching up
        const int n = std::min(static_cast<int>(rate_credit_), kMaxDueAtOnce);
        rate_credit_ -= n;
        return n;
    }

    const uint64_t echoed = echo >= base_.echo ? echo - base_.echo : 0;
    const uint64_t received = cfg_.rx_dev >= 0 && rx >= base_.rx ? rx - base_.rx : 0;
    uint64_t done = std::max(echoed, received);
    // the newest sequence number that came back (a row reused from an earlier run counts only once a frame of this run arrived)
    if (echoed > 0 && now.echo_seq >= 0) done = std::max(done, static_cast<uint64_t>(now.echo_seq) + 1);
    if (received > 0 && now.rx_seq >= 0) done = std::max(done, static_cast<uint64_t>(now.rx_seq) + 1);
    done = std::min(done, sent_);
    if (elapsed >= kNoEchoMs && done == 0) { Stop(now_ms, "aborted: the adapter returns no tx echo (use a fixed rate)"); return 0; }
    const uint64_t waiting = sent_ > done ? sent_ - done : 0;
    waiting_sum_ += static_cast<double>(waiting);
    return waiting >= static_cast<uint64_t>(cfg_.window) ? 0 : static_cast<int>(cfg_.window - waiting);
}

CanMessage TxBenchmark::NextFrame() {
    CanMessage m;
    m.id = TestId();
    m.is_extended = cfg_.extended;
    m.is_fd = cfg_.fd;
    m.is_brs = cfg_.fd && cfg_.brs;
    m.dlc = cfg_.fd ? CanProtocolUtils::BytesToDlc(static_cast<uint8_t>(cfg_.bytes)) : static_cast<uint8_t>(cfg_.bytes);
    m.payload.resize(static_cast<size_t>(cfg_.bytes));
    const uint32_t seq = static_cast<uint32_t>(sent_);
    for (int i = 0; i < cfg_.bytes; ++i) m.payload[i] = i < 4 ? static_cast<uint8_t>(seq >> (8 * i)) : static_cast<uint8_t>(i);
    m.dev = static_cast<uint8_t>(cfg_.tx_dev < 0 ? 0 : cfg_.tx_dev);
    ++sent_;
    return m;
}

void TxBenchmark::Update(double now_ms, const BenchCounters& now) {
    if (Active()) tx_out_max_ms_ = std::max(tx_out_max_ms_, now.tx_out_max_ms);
    if (state_ == State::Running) {
        if (now_ms - start_ms_ >= cfg_.duration_s * 1000.0) { NoteStop(now); Stop(now_ms, "finished"); }
        return;
    }
    if (state_ != State::Draining || now_ms - stop_ms_ < kDrainMs) return;

    BenchResult r;
    r.valid = true;
    r.stop_reason = reason_;
    r.seconds = std::max((stop_ms_ - start_ms_) / 1000.0, 0.001);
    r.sent = sent_;
    r.echoed = now.echo >= base_.echo ? now.echo - base_.echo : 0;
    r.has_receiver = cfg_.rx_dev >= 0;
    r.received = now.rx >= base_.rx ? now.rx - base_.rx : 0;
    // What was on the bus: the receiver's count when there is one (the sender's echoes can go missing although the frames arrive), else the echoes
    const uint64_t basis = r.has_receiver && r.received > 0 ? r.received : (r.echoed > 0 ? r.echoed : r.sent);
    const uint64_t known = std::max(r.sent, r.echoed);
    r.lost = r.has_receiver ? static_cast<int64_t>(known) - static_cast<int64_t>(r.received) : 0;
    r.echoes_missing = !cfg_.no_echo && r.has_receiver && r.received > r.echoed ? static_cast<int64_t>(r.received - r.echoed) : 0;
    r.fps = basis / r.seconds;
    if (cfg_.queue_fill > 0 && stop_counts_) {
        // up to queue_fill frames were still queued when the time was over and go out during the drain: the rate counts what had come back
        // by then (the counters lag at the start as much as at the end)
        const uint64_t rx_then = stop_rx_ >= base_.rx ? stop_rx_ - base_.rx : 0;
        const uint64_t echo_then = stop_echo_ >= base_.echo ? stop_echo_ - base_.echo : 0;
        r.fps = (r.has_receiver && r.received > 0 ? rx_then : echo_then) / r.seconds;
    }
    r.data_kbps = r.fps * cfg_.bytes * 8.0 / 1000.0;
    r.bus_us_per_frame = FrameBusUs(cfg_.fd, cfg_.brs, cfg_.extended, cfg_.bytes, nom_kbps_, data_kbps_);
    r.max_fps = r.bus_us_per_frame > 0.0 ? 1e6 / r.bus_us_per_frame : 0.0;
    r.efficiency_pct = r.max_fps > 0.0 ? 100.0 * r.fps / r.max_fps : 0.0;
    r.busload_pct = r.fps * r.bus_us_per_frame / 1e4;
    r.rx_max_gap_ms = base_.rx > 0 ? -1.0 : now.rx_max_gap_ms;     // the row's largest gap includes the time since the ID's earlier run
    r.tx_errors = now.tx_errors >= base_.tx_errors ? now.tx_errors - base_.tx_errors : 0;
    r.tx_dropped = now.tx_dropped >= base_.tx_dropped ? now.tx_dropped - base_.tx_dropped : 0;
    r.adapter_busload_pct = now.bus_load_pct;
    r.ui_fps = feeds_ / r.seconds;
    r.avg_waiting = feeds_ > 0 ? waiting_sum_ / feeds_ : 0.0;
    r.window = cfg_.rate_fps > 0 || cfg_.queue_fill > 0 ? 0 : cfg_.window;
    r.queue_fill = cfg_.queue_fill;
    r.unechoed = cfg_.no_echo ? 0 : static_cast<int64_t>(r.sent) - static_cast<int64_t>(r.echoed);
    const uint32_t gate_ms = now.tx_gate_ms >= base_.tx_gate_ms ? now.tx_gate_ms - base_.tx_gate_ms : 0;
    r.gate_closed_pct = std::min(100.0, gate_ms / ((stop_ms_ - start_ms_) > 1.0 ? (stop_ms_ - start_ms_) : 1.0) * 100.0);
    r.tx_transfers = now.tx_transfers >= base_.tx_transfers ? now.tx_transfers - base_.tx_transfers : 0;
    r.tx_frames = now.tx_frames >= base_.tx_frames ? now.tx_frames - base_.tx_frames : 0;
    r.frames_per_transfer = r.tx_transfers > 0 ? static_cast<double>(r.tx_frames) / r.tx_transfers : 0.0;
    const uint32_t out_ms = now.tx_out_ms >= base_.tx_out_ms ? now.tx_out_ms - base_.tx_out_ms : 0;
    r.tx_out_avg_ms = r.tx_transfers > 0 ? static_cast<double>(out_ms) / r.tx_transfers : 0.0;
    r.tx_out_max_ms = tx_out_max_ms_;
    result_ = r;
    state_ = State::Done;
}

// ----------------------------------------------------------------------------
// BenchSweep
// ----------------------------------------------------------------------------

void BenchSweep::Start(const SweepConfig& cfg) {
    cfg_ = cfg;
    if (cfg_.fifo_slots.empty()) cfg_.fifo_slots.push_back(0);
    cfg_.factor = std::max(cfg_.factor, 1.05);
    cfg_.start_fps = std::max(cfg_.start_fps, 10);
    if (cfg_.max_fps > 0.0) cfg_.start_fps = std::min(cfg_.start_fps, static_cast<int>(cfg_.max_fps));
    variants_.clear();
    for (int slots : cfg_.fifo_slots) variants_.push_back({slots, false});
    if (cfg_.also_no_echo) for (int slots : cfg_.fifo_slots) variants_.push_back({slots, true});
    points_.clear();
    best_.clear();
    variant_ = 0;
    window_ = 0;
    tail_.clear();
    for (int w : cfg_.windows) { SweepRun t; t.fifo_slots = cfg_.fifo_slots.front(); t.window = w; tail_.push_back(t); }
    if (cfg_.fill > 0) {
        if (cfg_.fill_inflight.empty()) cfg_.fill_inflight.push_back(0);
        for (int inflight : cfg_.fill_inflight) {
            SweepRun t;
            t.fill = cfg_.fill;
            t.inflight = inflight;
            tail_.push_back(t);
            if (cfg_.also_no_echo) { t.no_echo = true; tail_.push_back(t); }
        }
    }
    refining_ = false;
    refine_left_ = 0;
    rate_ = cfg_.start_fps;
    lo_ = hi_ = 0;
    lo_fps_ = 0.0;
    active_ = true;
}

bool BenchSweep::Next(SweepRun& run) const {
    if (!active_) return false;
    if (variant_ < variants_.size()) {
        run.rate = rate_;
        run.fifo_slots = variants_[variant_].fifo_slots;
        run.no_echo = variants_[variant_].no_echo;
        run.window = 0;
        return true;
    }
    if (window_ < tail_.size()) {
        run = tail_[window_];
        return true;
    }
    return false;
}

bool BenchSweep::Passed(const BenchResult& r, double loss_limit_pct, double* loss_pct) {
    const int64_t missing = r.has_receiver ? r.lost : r.unechoed;
    const double pct = r.sent > 0 ? 100.0 * static_cast<double>(std::max<int64_t>(missing, 0)) / static_cast<double>(r.sent) : 100.0;
    if (loss_pct) *loss_pct = pct;
    return r.valid && r.stop_reason == "finished" && r.sent > 0 && pct <= loss_limit_pct;
}

void BenchSweep::Report(const BenchResult& r) {
    SweepRun run;
    if (!Next(run)) return;
    SweepPoint p;
    p.fifo_slots = run.fifo_slots;
    p.no_echo = run.no_echo;
    p.window = run.window;
    p.fill = run.fill;
    p.inflight = run.inflight;
    p.rate = run.rate;
    p.fps = r.fps;
    p.pass = Passed(r, cfg_.loss_limit_pct, &p.loss_pct);
    p.echoes_missing = r.echoes_missing;
    p.tx_dropped = r.tx_dropped;
    p.gate_closed_pct = r.gate_closed_pct;
    p.frames_per_transfer = r.frames_per_transfer;
    p.tx_out_avg_ms = r.tx_out_avg_ms;
    p.tx_out_max_ms = r.tx_out_max_ms;
    points_.push_back(p);

    if (variant_ >= variants_.size()) {                  // one of the runs after the search (a window, a full queue)
        if (++window_ >= tail_.size()) active_ = false;
        return;
    }

    const int top = cfg_.max_fps > 0.0 ? static_cast<int>(cfg_.max_fps) : 1000000;
    if (p.pass) { lo_ = rate_; lo_fps_ = r.fps; }
    else        hi_ = rate_;

    if (!refining_) {
        if (p.pass) {
            if (rate_ >= top) { FinishVariant(true); return; }
            rate_ = std::min(top, static_cast<int>(std::ceil(rate_ * cfg_.factor)));
            return;
        }
        refining_ = true;
        refine_left_ = cfg_.refine_steps;
    } else {
        --refine_left_;
    }
    // halve the interval between the last rate that passed and the first that failed, down to 2 % of it
    if (refine_left_ <= 0 || hi_ - lo_ <= std::max(10, hi_ / 50)) { FinishVariant(false); return; }
    rate_ = (lo_ + hi_) / 2;
}

void BenchSweep::FinishVariant(bool bus_limited) {
    SweepBest b;
    b.fifo_slots = variants_[variant_].fifo_slots;
    b.no_echo = variants_[variant_].no_echo;
    b.rate = lo_;
    b.fps = lo_fps_;
    b.bus_limited = bus_limited;
    best_.push_back(b);
    ++variant_;
    refining_ = false;
    refine_left_ = 0;
    rate_ = cfg_.start_fps;
    lo_ = hi_ = 0;
    lo_fps_ = 0.0;
    if (variant_ >= variants_.size() && tail_.empty()) active_ = false;
}

int BenchSweep::runs_planned_hint() const {
    if (!active_) return 0;
    if (variant_ >= variants_.size()) return static_cast<int>(tail_.size() - window_) - 1;
    const int per_variant = refining_ ? refine_left_ : cfg_.refine_steps + 2;
    return per_variant + static_cast<int>(variants_.size() - variant_ - 1) * (cfg_.refine_steps + 8) + static_cast<int>(tail_.size());
}
