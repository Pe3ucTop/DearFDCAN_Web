#pragma once
#include "can_protocol_common.h"
#include <cstdint>
#include <string>
#include <vector>

// Transmit stress test (the idea is the "100% bus load" demo of the ElmueSoft firmware): one adapter sends numbered frames with an ID of its own
// as fast as the bus takes them, or at a fixed rate; what came back (tx echoes of that adapter, the frames a second adapter on the same bus
// received) says how many were really sent and whether any were lost. The class holds the logic only (pacing, bus time, evaluation); the
// window and the counters it is fed come from the user interface, so it can be tested without a browser.

struct BenchConfig {
    int tx_dev = -1;             // adapter that sends
    int rx_dev = -1;             // adapter on the same bus that counts what it receives, -1 = none (the tx echoes count only)
    bool fd = true;
    bool brs = true;
    bool extended = false;
    int bytes = 8;               // data bytes: 0..8, or a CAN FD length up to 64
    int rate_fps = 0;            // 0 = as fast as the echoes allow; else frames per second (no echo needed)
    int window = 150;            // frames that may wait for their echo (max mode); below 255, the marker space of the protocol
    int duration_s = 10;
    uint32_t id = 0x500;         // ID of the test frames; the adapter number is added so that two adapters never collide
    bool no_echo = false;        // the frames go without a tx echo (gs_usb Elmue, marker 0): only the receiver counts them
    // rate 0 and above 0: keep this many frames waiting in the worker's transmit queue instead of a window of echoes. The worker puts them on
    // the wire as fast as the adapter takes them (its transmit queue, the echoes or the NAK of its USB endpoint), so the rate is the adapter's
    // and not the page's round trip.
    int queue_fill = 0;
};

struct BenchStart {              // the counters at the start; the results are the differences
    uint64_t echo = 0;           // tx echoes of the sender with the test ID
    uint64_t rx = 0;             // frames of the receiver with the test ID
    uint32_t tx_errors = 0, tx_dropped = 0;
    uint32_t tx_gate_ms = 0, tx_transfers = 0, tx_frames = 0;     // the sender's transport counters (cumulative)
    uint32_t tx_out_ms = 0;
    uint32_t tx_taken = 0, tx_queue_dropped = 0;                  // the live counters of the worker's queue (UsbDeviceStats::tx_taken)
};

struct BenchCounters {           // the counters now
    uint64_t echo = 0;
    uint64_t rx = 0;
    // Sequence number (first four data bytes) of the newest frame the table has for the sender's echoes and for the receiver, -1 = none.
    // The frames of one ID reach the bus in order, so every frame before it has arrived or never will.
    int64_t echo_seq = -1, rx_seq = -1;
    double rx_max_gap_ms = 0.0;  // largest gap between two frames at the receiver (the table keeps it for the ID)
    uint32_t tx_errors = 0, tx_dropped = 0;
    uint32_t tx_gate_ms = 0, tx_transfers = 0, tx_frames = 0;
    uint32_t tx_out_ms = 0;      // time the transmit transfers took (cumulative): the adapter holds them back (NAK) while its queue is full
    uint32_t tx_out_max_ms = 0;  // the longest transfer of the last second
    uint32_t tx_taken = 0, tx_queue_dropped = 0;     // frames the worker's queue gave to the adapter / dropped, cumulative, ~60 times a second
    int bus_load_pct = -1;       // reported by the sender's adapter, -1 = not
};

struct BenchResult {
    bool valid = false;
    std::string stop_reason;     // "finished", "stopped", or why it was aborted
    double seconds = 0.0;
    uint64_t sent = 0;           // frames handed to the adapter
    uint64_t echoed = 0;         // frames the sender reports as put on the bus
    uint64_t received = 0;       // frames the receiver got (when there is one)
    bool has_receiver = false;
    int64_t lost = 0;            // frames that never reached the receiver: sent (or echoed, if more) minus received
    int64_t echoes_missing = 0;  // frames the receiver got although the sender reported no echo for them (needs a receiver)
    double fps = 0.0;            // frames per second that were on the bus: received, else echoed, else sent
    double data_kbps = 0.0;      // payload bytes per second * 8 / 1000
    double bus_us_per_frame = 0.0;
    double max_fps = 0.0;        // what the bit rates allow at most (no stuff bits)
    double efficiency_pct = 0.0; // fps / max_fps
    double busload_pct = 0.0;    // computed from the achieved rate
    double rx_max_gap_ms = 0.0;  // -1: not known (the receiver's row of the ID was used before)
    uint32_t tx_errors = 0, tx_dropped = 0;
    int adapter_busload_pct = -1;
    // Where the rate is limited: the sender is fed once per page frame, so a slow page limits it (max mode: window / time between frames)
    double ui_fps = 0.0;         // times per second the page fed the sender
    double avg_waiting = 0.0;    // average number of frames that waited for their echo when the page fed the sender (max mode)
    int window = 0;              // the window of this run (0 in the fixed rate mode and with queue_fill)
    int queue_fill = 0;          // the frames kept in the worker's queue (0: not this mode); avg_waiting is then the average queue
    int64_t unechoed = 0;        // sent minus echoed: frames that never reached the bus (a failed transfer loses all frames in it)
    // Where the rate is limited below the page: how long the adapter's FIFO had no free slot (echoes come back late), and how many frames
    // one USB transfer carried (a TX blob). Both are counted by the worker for the time of the run and the drain.
    double gate_closed_pct = 0.0;
    uint32_t tx_transfers = 0, tx_frames = 0;
    double frames_per_transfer = 0.0;
    // How long a transmit transfer took on average and at most: a firmware with a transmit ring keeps a transfer waiting (NAK) until its
    // frames fit, which is back pressure, not an error
    double tx_out_avg_ms = 0.0;
    uint32_t tx_out_max_ms = 0;
};

class TxBenchmark {
public:
    enum class State { Idle, Running, Draining, Done };

    // nom_kbps / data_kbps: the bit rates of the sender's channel
    void Start(const BenchConfig& cfg, int nom_kbps, int data_kbps, double now_ms, const BenchStart& base);
    // Ends the sending early (the result is evaluated after the drain time)
    void Stop(double now_ms, const char* reason);

    State state() const { return state_; }
    bool Active() const { return state_ == State::Running || state_ == State::Draining; }
    const BenchConfig& config() const { return cfg_; }
    uint32_t TestId() const { return TestIdOf(cfg_, cfg_.tx_dev); }
    uint64_t sent() const { return sent_; }
    // Time of the sending so far; once it is stopped (draining) the time stands still, so the average rate does not fall during the drain
    double elapsed_ms(double now_ms) const { return (state_ == State::Running ? now_ms : stop_ms_) - start_ms_; }

    // How many frames to hand to the adapter now (0 while waiting, finished or draining). `echo` = echoes so far (absolute).
    // In the max mode a frame counts as done when its tx echo came or the receiver got it (the sender's echoes can go missing under load although
    // the frames are on the bus, which would fill the window with frames nobody waits for): done = the larger of the two counts.
    int Due(double now_ms, uint64_t echo, uint64_t rx = 0);
    // The same with the sequence numbers of the newest echo and received frame: a frame counts as done once a later one came back, so frames
    // that were lost (no echo, dropped, rejected by the adapter) do not keep their place in the window for the rest of the run
    int Due(double now_ms, const BenchCounters& now);
    // The next frame; its first four data bytes are a little-endian sequence number
    CanMessage NextFrame();
    // Call regularly: ends the drain time and evaluates
    void Update(double now_ms, const BenchCounters& now);
    const BenchResult& result() const { return result_; }

    // Time on the bus and the most frames per second the bit rates allow (no stuff bits, interframe space included)
    static double FrameBusUs(bool fd, bool brs, bool extended, int bytes, int nom_kbps, int data_kbps);
    static uint32_t TestIdOf(const BenchConfig& cfg, int dev) { return cfg.id + static_cast<uint32_t>(dev < 0 ? 0 : dev); }
    static int NormalizeBytes(bool fd, int bytes);       // a length the DLC can express

private:
    BenchConfig cfg_;
    BenchStart base_;
    State state_ = State::Idle;
    double start_ms_ = 0.0, stop_ms_ = 0.0, last_due_ms_ = 0.0, rate_credit_ = 0.0;
    uint64_t sent_ = 0, feeds_ = 0;
    uint32_t tx_out_max_ms_ = 0;     // the longest transmit transfer seen during the run and the drain
    bool stop_counts_ = false;       // queue_fill: the echoes and received frames when the sending ended (the queue drains afterwards)
    uint64_t stop_echo_ = 0, stop_rx_ = 0;
    void NoteStop(const BenchCounters& now) { stop_counts_ = true; stop_echo_ = now.echo; stop_rx_ = now.rx; }
    double waiting_sum_ = 0.0;
    int nom_kbps_ = 500, data_kbps_ = 2000;
    std::string reason_;
    BenchResult result_;
};

// Search for the highest fixed rate the sender takes without losses ("find the maximum"): fixed-rate runs that start low and grow by a
// factor while they pass, then halve the interval between the last rate that passed and the first that failed. Once for every variant:
// every number of FIFO slots in the list, with tx echoes and (optionally) without them. Then, optionally, one echo-paced run for every
// window in the list. A run passes when it finished and lost at most `loss_limit_pct` of its frames (counted by the receiver; without
// one, the frames that got no echo). The class only plans the runs and evaluates them; the window starts them (TxBenchmark) and reports
// their results.
struct SweepConfig {
    int start_fps = 1000;
    double factor = 1.3;           // growth while the runs pass
    int refine_steps = 4;          // halvings after the first failure
    double loss_limit_pct = 0.1;
    double max_fps = 0.0;          // what the bit rates allow: no run above it
    std::vector<int> fifo_slots = {0};     // frames the worker may have on the adapter, 0 = what its queue holds
    bool also_no_echo = false;     // every slot count again without tx echoes (needs a receiver)
    std::vector<int> windows;      // echo-paced runs after the search, one per window
    int fill = 0;                  // then runs that keep this many frames in the worker's queue (and without echoes with also_no_echo) ...
    std::vector<int> fill_inflight = {0};   // ... one for every number of USB transfers in flight (0 = the run's default)
};

struct SweepRun {                  // what the next run is
    int rate = 0;                  // offered frames/s; 0 with a window: echo paced
    int fifo_slots = 0;
    bool no_echo = false;
    int window = 0;
    int fill = 0;                  // > 0: keep this many frames in the worker's queue (rate 0)
    int inflight = 0;              // USB transfers in flight (TX blobs), 0 = the default of the window
};

struct SweepPoint {                // one run
    int fifo_slots = 0;
    bool no_echo = false;
    int window = 0;                // > 0: an echo-paced run with this window (rate 0)
    int fill = 0;                  // > 0: a run that kept this many frames in the worker's queue (rate 0)
    int inflight = 0;              // the USB transfers in flight of a fill run (0: the default)
    int rate = 0;                  // offered frames/s
    double fps = 0.0;              // frames/s on the bus (BenchResult::fps)
    double loss_pct = 0.0;
    int64_t echoes_missing = 0;
    uint32_t tx_dropped = 0;       // frames the worker's queue dropped (the page offered more than the adapter took)
    double gate_closed_pct = 0.0;
    double frames_per_transfer = 0.0;
    double tx_out_avg_ms = 0.0;
    uint32_t tx_out_max_ms = 0;
    bool pass = false;
};

struct SweepBest {                 // the outcome for one variant
    int fifo_slots = 0;
    bool no_echo = false;
    int rate = 0;                  // the highest offered rate that passed (0: none)
    double fps = 0.0;              // what that run put on the bus
    bool bus_limited = false;      // it passed at the most the bit rates allow
};

class BenchSweep {
public:
    void Start(const SweepConfig& cfg);
    void Stop() { active_ = false; }
    bool Active() const { return active_; }
    // The next run to start; false when the search is over (or stopped)
    bool Next(SweepRun& run) const;
    // The result of the run that Next() asked for
    void Report(const BenchResult& r);
    static bool Passed(const BenchResult& r, double loss_limit_pct, double* loss_pct = nullptr);

    const SweepConfig& config() const { return cfg_; }
    const std::vector<SweepPoint>& points() const { return points_; }
    const std::vector<SweepBest>& best() const { return best_; }
    int runs_planned_hint() const;   // a rough number of runs still to go, for the progress text

private:
    struct Variant { int fifo_slots; bool no_echo; };
    void FinishVariant(bool bus_limited);
    SweepConfig cfg_;
    std::vector<Variant> variants_;
    bool active_ = false;
    size_t variant_ = 0;           // index into variants_; == size(): the window runs
    size_t window_ = 0;            // index into tail_
    std::vector<SweepRun> tail_;   // the runs after the search: the windows, then the queue-filling runs
    bool refining_ = false;
    int refine_left_ = 0;
    int rate_ = 0, lo_ = 0, hi_ = 0;
    double lo_fps_ = 0.0;
    std::vector<SweepPoint> points_;
    std::vector<SweepBest> best_;
};
