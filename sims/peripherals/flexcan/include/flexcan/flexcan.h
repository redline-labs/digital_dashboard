// FlexCAN2, the CAN controller of the MPC5554 and others of its time (MPC5554 RM, chapter 22). Where the manual is
// silent or wrong the model follows what a part with this module did on the bench; those places say "measured".
//
// The bus is timed on this side of the connection. A frame of ours or another node's is an attempt on the wire: it
// waits for the bus, wins or loses arbitration, lasts as long as its stuffed bits do at CR's bit rate, and ends valid
// or with an error, which moves the error counters, the error state and ESR, and is sent again. The other nodes run
// at our rate and acknowledge, unless a fault of the wire (common::BusFault) says otherwise.
//
//   transmit  A buffer written with CODE 0xC is requested. The winner among the requests moves out into the serial
//             message buffer (SMB); once it has, a CS write no longer stops the frame, and only keeps it from setting
//             the CODE and the flag. The buffer is served when the frame is valid.
//   receive   A frame goes to the lowest free buffer whose ID matches under its mask, else over the highest match.
//             Reading a buffer's CS word locks it until another's CS or TIMER is read: a matching frame waits in the
//             SMB meanwhile.
//
// Not modelled: BUSY codes (a move-in takes no time), overload frames, the wake-up filter and doze mode.
//
//   flexcan.cpp  the registers, the module's modes (freeze, disable, soft reset), interrupts, snapshots
//   bus.cpp      the attempts on the wire and what follows from them; fault confinement
//   buffers.cpp  matching, moving in and out, the lock
//   faults.cpp   what goes wrong: the wire's faults and the controller's own
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/can_bus.h"
#include "common/irq_line.h"
#include "common/mmio.h"
#include "common/registers.h"
#include "flexcan/frame.h"
#include "flexcan/registers.h"
#include "flexcan/variant.h"

namespace sim::peripherals {

class FlexCan final : public common::MmioDevice, public common::CanNode {
   public:
    using Frame = flexcan::Frame;

    enum class FaultState : uint8_t { ErrorActive, ErrorPassive, BusOff };

    // `variant` has to be sound (flexcan::is_sound, which the SoC asserts) and outlive the controller.
    FlexCan(std::string name, const flexcan::Variant& variant, flexcan::Clocks clocks);

    // The interrupt lines: the buffers' by the variant's groups, then the error (ERRINT), bus-off and wake-up ones.
    std::vector<common::IrqLine> buffer_irq;
    common::IrqLine error_irq;
    common::IrqLine bus_off_irq;
    common::IrqLine wake_irq;

    void attach(common::CanBus& bus) {
        bus_ = &bus;
        bus.attach(*this);
    }

    flexcan::Mcr mcr() const {
        return flexcan::Mcr(regs_.get(flexcan::kMcr, 2));
    }
    // The bit rate on the wire (bit/s), 0 while the module is disabled or frozen.
    uint32_t bit_rate() const;
    uint64_t bit_ticks() const {
        return bit_ticks_;
    }
    uint32_t tec() const {
        return state_.tec;
    }
    uint32_t rec() const {
        return state_.rec;
    }
    FaultState fault_state() const {
        return state_.fault_state;
    }

    // Counted since construction, for diagnosis: not the device's state.
    struct Statistics {
        uint64_t sent = 0;
        uint64_t received = 0;
        uint64_t dropped = 0;  // frames of other nodes that reached no buffer
        uint64_t overrun = 0;
        uint64_t tx_errors = 0;
        uint64_t rx_errors = 0;
        uint64_t passive_entries = 0;
        uint64_t bus_off_entries = 0;
    };
    const Statistics& statistics() const {
        return statistics_;
    }
    uint64_t frames_sent() const {
        return statistics_.sent;
    }
    uint64_t frames_received() const {
        return statistics_.received;
    }

    // Another value of MCR's high half out of reset than the variant's, now and at each reset: for a board whose boot
    // loader has run before the program that is simulated. Said before the run, and not in a snapshot.
    void set_mcr_out_of_reset(uint32_t mcr);

    // The system clock changed (CR's CLK_SRC = 1 runs from it). The tick's rate does not change.
    void set_system_clock(uint64_t hz, uint64_t now);

    // The transceiver between the pins and the bus. In standby it drives nothing, and RX reads recessive: a frame of
    // ours fails at its start, and climbs to bus off. An input of the board's, which a reset does not change.
    void set_transceiver(bool on, uint64_t now);
    bool transceiver_on() const {
        return !transceiver_off_;
    }

    // ---- the controller's own faults, each from `from_s` to `until_s` (seconds): configuration, not state

    // How long a request is held: `delay_us` after it (negative: until the fault ends), or, with `polls` >= 0, until
    // the (polls + 1)-th read of MCR after it, which is the same at any CPU speed.
    struct Delay {
        double delay_us = -1;
        int polls = -1;
    };
    // A soft reset never completes: SOFTRST stays set and nothing is reset. A write of MCR after the fault completes it.
    void hang_soft_reset(double from_s, double until_s);
    // Stuck cells: the bits `mask` of the word at `offset` (a buffer or an individual mask) hold `value`.
    void stick_buffer_bits(double from_s, double until_s, uint32_t offset, uint32_t mask, uint32_t value);
    // The acknowledge of MDIS, or of a freeze, or a soft reset's end comes late. The module runs on meanwhile.
    void delay_disable_ack(double from_s, double until_s, Delay delay);
    void delay_freeze_ack(double from_s, double until_s, Delay delay);
    void delay_soft_reset(double from_s, double until_s, Delay delay);
    // The random times of a faulty node's error flags (BusFault::Mode::Errors) follow from this, and by themselves from
    // the controller's name: two controllers should differ, and two runs should not.
    void seed_error_flags(uint64_t seed) {
        error_seed_ = seed;
    }
    // Is there a cell to stick at `offset`: a buffer or an individual mask?
    bool has_cell(uint32_t offset) const {
        return in_buffers(offset & ~3u) || in_individual_masks(offset & ~3u);
    }
    void clear_controller_faults() {
        controller_faults_.clear();
        update_stuck_cells(state_.present);
    }

    // ---- observers

    struct Sent {
        uint64_t time;  // when the frame was valid
        size_t buffer;
        Frame frame;
    };
    std::function<void(const Sent&)> on_sent;
    // A received frame the CPU took: the first read of its buffer's CS word since it moved in. A frame overwritten
    // before that is never taken. `sent` is when its node put it on the bus.
    struct Taken {
        uint64_t time;
        uint64_t sent;
        size_t buffer;
        Frame frame;
    };
    std::function<void(const Taken&)> on_taken;
    std::function<void(FaultState)> on_fault_state;

    // CanNode. True if the frame is on the bus as this controller hears it: it waits, and may match no buffer.
    bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override;
    void wire_faults_changed(const std::vector<common::BusFault>& faults) override;

    // MmioDevice
    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override {
        return state_.next_event;
    }
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    static constexpr size_t kMaxWireFaults = 8;
    // What the other nodes may have waiting for the bus: a host can send faster than the bus carries, for good.
    static constexpr size_t kMaxQueuedFrames = 1024;

   private:
    // The registers and the buffers' RAM. A stuck cell is the memory's: whoever writes, the CPU or the module, the bits
    // `mask` of the word at `offset` hold `value`.
    class Registers : public common::RegisterFile<std::endian::big> {
       public:
        struct StuckCells {
            uint32_t offset;
            uint32_t mask;
            uint32_t value;
        };
        using RegisterFile::RegisterFile;
        void set(uint32_t offset, unsigned size, uint32_t value) {
            RegisterFile::set(offset, size, value);
            hold();
        }
        void set32(uint32_t offset, uint32_t value) {
            RegisterFile::set32(offset, value);
            hold();
        }
        void clear() {
            RegisterFile::clear();
            hold();
        }
        void stick(std::vector<StuckCells> cells) {
            stuck_ = std::move(cells);
            hold();
        }

       private:
        void hold() {
            for (const StuckCells& c : stuck_) {
                RegisterFile::set32(c.offset, (get32(c.offset) & ~c.mask) | c.value);
            }
        }
        std::vector<StuckCells> stuck_;
    };
    class MessageBuffer;
    static constexpr uint8_t kNoBuffer = 0xFF;

    enum class Attempt : uint8_t { None, Own, Peer };  // the frame on the bus: none, ours, another node's
    enum class Outcome : uint8_t { Ok, AckError, Bit0Error, DominantTx, Destroyed, Unacknowledged };
    using FaultTimes = std::array<uint64_t, kMaxWireFaults>;
    static constexpr FaultTimes never() {
        FaultTimes times{};
        times.fill(kNever);
        return times;
    }
    using BufferTimes = std::array<uint64_t, flexcan::kMaxBuffers>;

    // Saved as its bytes. A time of kNever: not planned, not pending.
    struct State {
        // the attempt on the wire
        uint64_t attempt_start = 0;
        uint64_t attempt_match = 0;  // the start of its CRC field: a buffer armed from here on does not take it
        uint64_t attempt_valid = 0;  // (Outcome::Ok)
        uint64_t attempt_end = 0;    // the bus is free: after the intermission, or the error frame
        // our next frame: chosen among the requests armed before next_choice_before, moved out of its buffer at
        // next_copy_at, started when the bus allows but not before own_start_at
        uint64_t next_choice_before = kNever;
        uint64_t next_copy_at = kNever;
        uint64_t own_start_at = 0;
        uint64_t own_suspend_until = 0;  // an error-passive transmitter waits this long; 0: no suspend
        uint64_t integrated_at = 0;      // after a freeze, 11 bit times pass before a frame of ours
        // bus off
        uint64_t recessive_since = kNever;  // the start of the recessive run being counted
        uint64_t bus_off_traffic_until = 0;
        uint64_t bus_off_shown_from = 0;  // ESR shows it a bit time late
        // the wire's faults, by their index
        FaultTimes dominant_since = never();
        FaultTimes next_error_flag = never();
        FaultTimes error_rng{};
        // BusFault::Mode::Alone
        uint64_t lone_tail_start = kNever;  // where the last unacknowledged frame left the bus recessive
        uint64_t lone_try_time = 0;         // bus time a slower module's tries have accumulated
        uint64_t lone_bit_ticks = 0;        // the other node's bit time, as of that frame
        // requests waiting to be granted
        uint64_t freeze_request_at = kNever;
        uint64_t freeze_earliest = 0;
        uint64_t left_freeze_at = kNever;
        uint64_t disable_request_at = kNever;
        uint64_t soft_reset_request_at = kNever;
        // TIMER read timer_base_value at timer_base_time, and counts on from there while the module runs
        uint64_t timer_base_time = 0;
        uint64_t timer_base_value = 0;
        uint64_t next_event = kNever;
        uint64_t present = 0;  // the time the module was brought up to
        // the buffers
        uint64_t flags = 0;             // IFRH and IFRL
        uint64_t read_since_frame = 0;  // CS read since its last frame: the next one makes it FULL, not OVERRUN
        uint64_t smb_sent = 0;
        uint64_t move_in_at = kNever;  // a frame released from the SMB moves into move_in_mb
        BufferTimes sent{};            // when each buffer's frame was put on the bus
        BufferTimes rx_armed_at{};     // when the CPU last made it an active receive buffer
        BufferTimes tx_armed_at{};     // when its transmit request was made
        Frame tx_frame;                // ours on the wire, as it moved out
        Frame next_frame;              // moved out, not started
        Frame smb_frame;               // received, waiting for a locked buffer

        uint32_t tec = 0;
        uint32_t rec = 0;
        uint32_t latched_esr = 0;  // ESR's error bits and interrupt flags
        uint32_t attempt_esr = 0;  // what a failing attempt sets, and the counters after it
        uint32_t attempt_tec = 0;
        uint32_t attempt_rec = 0;
        uint32_t attempt_stamp = 0;  // TIMER at the start of its identifier
        uint32_t smb_stamp = 0;
        uint32_t next_boundary = 0;  // the boundaries_ passed
        uint32_t bus_off_sequences_done = 0;
        uint32_t taken_cr = 0;  // CR as the module last left freeze: the bit timing on the wire
        uint32_t freeze_request_reads = 0;
        uint32_t disable_request_reads = 0;
        uint32_t soft_reset_request_reads = 0;

        FaultState fault_state = FaultState::ErrorActive;
        Attempt attempt = Attempt::None;
        Outcome attempt_outcome = Outcome::Ok;
        uint8_t attempt_mb = 0;
        uint8_t next_mb = 0;
        uint8_t move_in_mb = 0;
        uint8_t locked_mb = kNoBuffer;
        bool smb_valid = false;
        bool tx_pending = false;              // a transmit request may be waiting
        bool attempt_mb_deactivated = false;  // the CPU wrote the CS word of the buffer whose frame is out
        bool attempt_unseen = false;          // another node's frame that began while the module was stopped
        bool attempt_completed = false;       // valid and served; the bus is in its last bits
        bool attempt_from_idle = false;       // ours, started on an idle bus: IDLE clears a bit late
        bool own_received = false;            // ours reached our own receive buffers
        bool next_copied = false;
        bool next_deactivated = false;
        bool lone_integrated = false;      // 11 recessive bits seen since the module started
        bool lone_suspended = false;       // it tried in the last frame, and waits one
        bool lone_sender_passive = false;  // the last unacknowledged frame's sender was error passive
        uint8_t unused[5] = {};
    };

    // Another node's frame waiting for the bus.
    struct QueuedFrame {
        uint64_t sent = 0;  // when its node sent it, kept through retransmissions
        Frame frame;
        uint32_t transmitter = 0;  // the PeerTransmitter's key
        common::CanSenderQueue sender = common::CanSenderQueue::OneFramePerId;
        uint8_t unused[3] = {};
    };
    // Another transmitter's error counter (common::CanTransmitter says whose). It recovers from bus off by itself.
    struct PeerTransmitter {
        uint32_t key = 0;
        uint32_t tec = 0;
        uint64_t off_until = 0;  // 0: on the bus
    };

    // ---- the faults, in ticks
    enum class ControllerFaultKind : uint8_t {
        SoftResetHang,
        BufferBitsStuck,
        DisableAckDelay,
        FreezeAckDelay,
        SoftResetDelay
    };
    struct ControllerFault {
        ControllerFaultKind kind;
        uint64_t from;
        uint64_t until;
        uint32_t offset = 0;
        uint32_t mask = 0;
        uint32_t value = 0;
        uint64_t delay = kNever;
        std::optional<uint32_t> polls = std::nullopt;
    };
    struct WireFault {
        common::BusFault::Mode mode;
        common::BusErrorKind error;
        uint64_t from;
        uint64_t until;
        uint64_t error_period;  // Errors: mean ticks between flags; kNever: none
        uint64_t bit_ticks;     // Alone: the other node's bit time

        bool operator==(const WireFault&) const = default;
        bool active(uint64_t t) const {
            return t >= from && t < until;
        }
    };
    // A time the bus is held dominant; none: from kNever.
    struct DominantTime {
        uint64_t from = kNever;
        uint64_t until = kNever;
    };
    // A fault's window starts or ends.
    struct Boundary {
        uint64_t time;
        size_t fault;
        bool is_end;
    };

    // What the module does next by itself.
    enum class Event : uint8_t {
        StuckCells,
        MoveIn,
        OwnReception,
        FrameValid,
        AttemptEnd,
        Recovery,
        FaultBoundary,
        ErrorFlag,
        SoftReset,
        Freeze,
        Disable,
        MoveOut,
        OwnStart,
        SuspendEnd,
    };
    struct Next {
        uint64_t time = kNever;
        Event event = Event::AttemptEnd;
        size_t fault = 0;  // ErrorFlag
    };

    // ---- flexcan.cpp
    uint64_t now() const {
        return host ? host->now() : state_.present;
    }
    void replan();
    void set_mcr(flexcan::Mcr mcr) {
        regs_.set(flexcan::kMcr, 2, mcr.bits());
    }
    flexcan::Control control() const {
        return flexcan::Control(regs_.get32(flexcan::kCr));
    }
    bool running() const;
    bool loop_back() const;
    bool listen_only() const;
    bool in_buffers(uint32_t offset) const;
    bool in_individual_masks(uint32_t offset) const;
    void check_modelled(uint32_t offset, bool is_write) const;
    void check_mcr_bits() const;
    uint32_t word_value(uint32_t word, uint64_t t) const;
    uint32_t read_word(uint32_t offset, unsigned size);
    void write_word(uint32_t offset, unsigned size, uint32_t value);
    void write_ecr(uint32_t offset, unsigned size, uint32_t value);
    void write_buffer(uint32_t offset, unsigned size, uint32_t value);
    void mcr_written(flexcan::Mcr before, uint64_t t);
    void module_stop_changed(bool was_stopped, uint64_t t, bool timer_follows);
    void update_irq();
    uint32_t esr_value(uint64_t t) const;
    uint32_t climb_steps(uint64_t t) const;
    uint32_t tec_shown(uint64_t t) const;
    uint32_t timer_value(uint64_t t, bool stopped) const;
    uint32_t timer_value(uint64_t t) const;
    void set_timer(uint64_t t, uint32_t value);
    void take_bit_timing(uint64_t t);
    uint64_t next_bit_boundary(uint64_t t) const;
    uint64_t freeze_allowed_from() const;
    uint64_t freeze_due_time() const;
    void enter_freeze(uint64_t t);
    uint64_t disable_due_time() const;
    void enter_disable(uint64_t t);
    uint64_t soft_reset_due_time() const;
    bool soft_reset_completes_now(uint64_t t);
    void soft_reset(uint64_t t);
    void grant_on_mcr_read(uint64_t t);
    void keep_the_wire(const State& before);

    // ---- bus.cpp
    Next next() const;
    void run_to(uint64_t t);
    void run(const Next& next);
    void try_start(uint64_t t);
    std::deque<QueuedFrame>::const_iterator next_peer_frame() const;
    void complete();
    void finish(uint64_t t);
    void transmit(size_t mb, const Frame& frame, uint32_t stamp, uint64_t t);
    void destroy(uint64_t at, common::BusErrorKind kind);
    void suspend_after_own_frame(uint64_t bus_free, uint32_t tec, uint32_t rec);
    void requeue_peer_frame();
    void drop_queue();
    void drop_peer_frames();
    bool timed(uint64_t t) const;
    bool completion_due() const;
    uint64_t own_reception_time() const;
    uint64_t own_start_time() const;
    uint64_t suspend_end_time() const;
    bool listening_to_peer() const;
    uint32_t transmitter_key(const Frame& frame, const common::CanFrame& on_bus, const common::CanNode& from) const;
    PeerTransmitter& peer(uint32_t key);
    bool peer_bus_off(uint32_t key, uint64_t t) const;
    void set_fault_state(FaultState state);
    void update_fault_state();
    void tx_ok();
    void rx_ok();
    void enter_bus_off(uint64_t t);
    void recover();
    uint32_t bus_off_sequences(uint64_t t) const;
    uint64_t recessive_sequences(uint64_t from, uint64_t to) const;
    void end_recessive_run(uint64_t t);
    void bus_off_traffic(const Frame& frame, uint64_t t);
    uint64_t recovery_time() const;

    // ---- buffers.cpp
    size_t last_buffer_in_use() const;
    uint32_t receive_mask(size_t mb) const;
    std::optional<size_t> pick_tx(uint64_t armed_before = kNever);
    uint64_t move_out_ticks() const;
    void plan_idle_request(uint64_t t);
    void move_out_next();
    void drop_next_frame();
    void answer_remote_request(const Frame& frame, uint64_t t);
    std::optional<size_t> matching_buffer(const Frame& frame, uint64_t matched_at);
    void store(const Frame& frame, uint32_t stamp, uint64_t t, uint64_t sent);
    void receive_own(const Frame& frame, uint32_t stamp, uint64_t t);
    void deliver(size_t mb, const Frame& frame, uint32_t stamp, uint64_t t, uint64_t sent);
    void wait_in_smb(const Frame& frame, uint32_t stamp, uint64_t sent);
    void move_in(size_t mb, const Frame& frame, uint32_t stamp, uint64_t t, uint64_t sent);
    void complete_move_in(uint64_t t);
    void lock_on_cs_read(size_t mb);
    void release_lock();
    void deactivate_locked(size_t mb);
    void clear_lock();

    // ---- faults.cpp
    void add_delay(ControllerFaultKind kind, double from_s, double until_s, Delay delay);
    const ControllerFault* controller_fault(ControllerFaultKind kind, uint64_t t) const;
    uint64_t delayed_due(ControllerFaultKind kind, uint64_t request_at, uint32_t reads) const;
    void update_stuck_cells(uint64_t t);
    const WireFault* active_wire_fault(uint64_t t) const;
    bool dominant(uint64_t t) const;
    DominantTime next_dominant(uint64_t t) const;
    uint64_t dominant_overlap(uint64_t from, uint64_t to) const;
    bool not_driven() const;
    void plan_bit0_climb(uint64_t t);
    void fault_boundary(uint64_t t);
    void stuck_dominant(uint64_t t);
    void error_flag(uint64_t t, size_t fault);
    void plan_error_flag(uint64_t t, size_t fault);
    const WireFault* alone(uint64_t t) const;
    int rate_mismatch(uint64_t bus_bit_ticks) const;
    bool acknowledges_peer(uint64_t bus_bit_ticks) const;
    bool integrated_alone(uint64_t t);
    void start_unacknowledged(uint64_t t, size_t queued);
    void plan_alone_counts(uint64_t frame_ticks, bool sender_passive);
    void finish_unacknowledged(uint64_t t);
    void rejoin_alone(uint64_t t);
    bool peer_frame_loses_its_ack(const State& state, uint64_t t) const;

    const flexcan::Variant& variant_;
    flexcan::Clocks clocks_;
    uint32_t mcr_out_of_reset_;
    uint64_t error_seed_;
    common::CanBus* bus_ = nullptr;
    Registers regs_;
    State state_;
    QueuedFrame peer_frame_;            // another node's frame in the attempt
    std::deque<QueuedFrame> rx_queue_;  // and those waiting for the bus
    std::vector<PeerTransmitter> peers_;
    bool transceiver_off_ = false;
    uint64_t bit_ticks_;  // on the wire, from state_.taken_cr

    std::vector<ControllerFault> controller_faults_;
    uint64_t cells_change_at_ = ~uint64_t{0};  // when a stuck cell's window next starts or ends
    std::vector<WireFault> wire_faults_;
    std::vector<Boundary> boundaries_;  // in time order, those passed first
    Statistics statistics_;
    uint32_t logged_timing_ = ~0u;
};

}  // namespace sim::peripherals
