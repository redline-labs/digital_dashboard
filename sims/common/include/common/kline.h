// The K-line: the single wire between the ECU's SCI (through its transceiver) and a diagnostic tester.
//
// Idle high; two parties can pull it low, so the level is the wired-AND of what they send. Each party drives it with
// UART characters (`LineFrame`s) that the line remembers until no receiver needs them any more. Receivers sample the
// line (`level`) and look for the falling edge of a start bit (`next_fall`, `UartRx`). Everything is a function of
// time: nothing is stored per cycle, so the line costs nothing while nobody sends.
//
// It is a `Net` for a wire with a whole character on it instead of one level: one driver per party, any number of
// listeners told in the order they were added, and an (empty) tap for the later fault point. The wire's own physical
// faults (a short to ground or to the battery, an open receive path) are set through `inject`.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/common.h"
#include "common/snapshot_io.h"

namespace sim::common {

// The two ends of the wire. A party drives the line and a receiver listens to it; what the ECU's receiver sees can
// differ from what the tester sees (the receive-path fault).
enum class Party : uint8_t { Ecu = 0, Tester = 1 };

// One UART character on the wire: `nbits` bit cells of `bit` ticks from `start`; bit k of `pattern` is the level
// of cell k (cell 0 the start bit, the last cell the stop bit).
struct LineFrame {
    uint64_t start = 0;
    uint32_t bit = 0;
    uint16_t pattern = 0;
    uint8_t nbits = 0;
    uint8_t padding = 0;  // (a snapshot's bytes are all members: put_value)

    uint64_t end() const {
        return start + uint64_t(bit) * nbits;
    }

    // A character with `data_bits` data bits (LSB first) between a start bit (0) and a stop bit (1).
    static LineFrame uart_character(uint64_t start, uint32_t bit, uint16_t data, int data_bits) {
        LineFrame frame;
        frame.start = start;
        frame.bit = bit;
        frame.nbits = uint8_t(data_bits + 2);
        const uint32_t data_mask = (1u << data_bits) - 1;
        const uint32_t stop_bit = 1u << (data_bits + 1);
        frame.pattern = uint16_t(((data & data_mask) << 1) | stop_bit);
        return frame;
    }
};

// What a physical fault of the wire does while it lasts.
enum class LineFaultKind : uint8_t {
    // held low whatever the parties send: every receiver sees a break (framing errors)
    ShortToGround,
    // held high: no party can pull it low, so the ECU never sees the echo of its own bytes and the tester hears nothing
    ShortToBattery,
    // the ECU's receive path is open (the transceiver's RXD output or its trace interrupted): the SCI's input reads
    // idle, so it misses the echo of its own bytes and the tester's; the wire itself is fine and the tester hears the
    // ECU
    ReceiveOpen,
};

// A fault of the wire (scenario inject kind "kline"): the line is as `kind` says from `t0` to `t1`.
//
// A fault may be anchored to a character instead of a time: from the `nth` character (1 = the first) that `anchor`
// starts at or after `from`, the window begins `delay` cycles after that character's start (the ECU's, so that its own
// echo can be hit) or its end (the tester's: "after its frame") and lasts `width` cycles. The line resolves the window
// when that character is driven; `seen` counts the characters so far. The window of an anchored fault is unknown (both
// times kNever) until then.
struct LineFault {
    LineFaultKind kind = LineFaultKind::ShortToGround;
    uint64_t t0 = 0;
    uint64_t t1 = 0;
    bool anchored = false;
    Party anchor = Party::Ecu;
    int nth = 0;
    int seen = 0;
    uint64_t from = 0;
    uint64_t delay = 0;
    uint64_t width = 0;

    static LineFault window(LineFaultKind kind, uint64_t t0, uint64_t t1) {
        LineFault fault;
        fault.kind = kind;
        fault.t0 = t0;
        fault.t1 = t1;
        return fault;
    }

    static LineFault after_character(LineFaultKind kind, Party anchor, int nth, uint64_t from, uint64_t delay,
                                     uint64_t width) {
        LineFault fault;
        fault.kind = kind;
        fault.t0 = kNever;
        fault.t1 = kNever;
        fault.anchored = true;
        fault.anchor = anchor;
        fault.nth = nth;
        fault.from = from;
        fault.delay = delay;
        fault.width = width;
        return fault;
    }
};

class KLine {
   public:
    // Called after a character was driven: the receivers re-plan. Listeners run in the order they were added.
    using Listener = std::function<void()>;
    // The fault point: the level `receiver` sees at time `t` for the level the line has (after the wire faults). Empty
    // unless a fault is attached; an empty tap costs one test. It acts on `level` only: `next_fall` finds the edges of
    // the parties' characters and of the wire faults, so a tap that creates edges of its own needs `next_fall` taught
    // about it when the fault point is added.
    using Tap = std::function<int(int level, Party receiver, uint64_t t)>;

    KLine() = default;
    // listeners capture addresses of the devices on the line
    KLine(const KLine&) = delete;
    KLine& operator=(const KLine&) = delete;

    void listen(Listener fn) {
        listeners_.push_back(std::move(fn));
    }

    // `party` sends a character. A party's characters follow one another.
    void drive(Party party, const LineFrame& frame) {
        resolve_anchored_faults(party, frame);
        std::deque<LineFrame>& sent = sent_[index(party)];
        sent.push_back(frame);

        if (sent.size() > kFramesKept) {
            forgotten_before_ = std::max(forgotten_before_, sent.front().end());
            sent.pop_front();
        }

        for (const Listener& fn : listeners_) {
            fn();
        }
    }

    // A physical fault of the wire from now on.
    void inject(const LineFault& fault) {
        faults_.push_back(fault);
    }

    const std::vector<LineFault>& faults() const {
        return faults_;
    }

    // the level (0 or 1) `receiver` sees at time `t`
    int level(uint64_t t, Party receiver = Party::Ecu) const {
        int seen = wire_level(t, receiver);

        if (tap) {
            seen = tap(seen, receiver, t);
        }

        return seen;
    }

    // the first time >= t0 at which the line falls from 1 to 0 for `receiver` (kNever: none known yet)
    // Throws if a character that ended after `t0` was dropped for lack of room: the receiver would silently miss it.
    uint64_t next_fall(uint64_t t0, Party receiver = Party::Ecu) const {
        if (t0 < forgotten_before_) {
            throw std::logic_error("KLine: a receiver looks for a start bit from " + std::to_string(t0) +
                                   ", but characters up to " + std::to_string(forgotten_before_) +
                                   " were dropped (more than " + std::to_string(kFramesKept) +
                                   " characters from one party in that span)");
        }

        // the line can fall only where a party's character does
        uint64_t candidates[2 * kFramesKept * kMaxCells];
        int count = 0;
        const auto add_candidate = [&](uint64_t t) {
            if (count < int(std::size(candidates))) {
                candidates[count++] = t;
            }
        };

        for (const std::deque<LineFrame>& sent : sent_) {
            for (const LineFrame& frame : sent) {
                if (frame.end() <= t0) {
                    continue;
                }

                for (int cell = 0; cell < frame.nbits; cell++) {
                    const uint64_t cell_start = frame.start + uint64_t(frame.bit) * uint64_t(cell);
                    if (cell_start < t0) {
                        continue;
                    }

                    const bool cell_is_low = !((frame.pattern >> cell) & 1);
                    const bool previous_is_high = cell == 0 || ((frame.pattern >> (cell - 1)) & 1);
                    if (cell_is_low && previous_is_high) {
                        add_candidate(cell_start);
                    }
                }
            }
        }

        // and where a fault takes the line: a short to ground begins, a short to the battery ends (an open receive
        // path ends: for the ECU's receiver like a short to the battery)
        for (const LineFault& fault : faults_) {
            if (fault.kind == LineFaultKind::ReceiveOpen && receiver != Party::Ecu) {
                continue;
            }

            const uint64_t edge = fault.kind == LineFaultKind::ShortToGround ? fault.t0 : fault.t1;
            if (edge >= t0 && edge != kNever) {
                add_candidate(edge);
            }
        }

        std::sort(candidates, candidates + count);

        for (int i = 0; i < count; i++) {
            const uint64_t t = candidates[i];
            if (level(t, receiver) == 0 && (t == 0 || level(t - 1, receiver) == 1)) {
                return t;
            }
        }

        return kNever;
    }

    // forget the characters that ended before `before`
    void prune(uint64_t before) {
        for (std::deque<LineFrame>& sent : sent_) {
            while (!sent.empty() && sent.front().end() < before) {
                sent.pop_front();
            }
        }
    }

    // `party` is sending at `t`
    bool busy(Party party, uint64_t t) const {
        for (const LineFrame& frame : sent_[index(party)]) {
            if (t >= frame.start && t < frame.end()) {
                return true;
            }
        }

        return false;
    }

    // The faults' resolved windows and the characters on the wire; the fault list itself is configuration.
    void save(std::vector<uint8_t>& out) const {
        put_value(out, forgotten_before_);

        for (const LineFault& fault : faults_) {
            put_value(out, fault.t0);
            put_value(out, fault.t1);
            put_value(out, fault.seen);
        }

        for (const std::deque<LineFrame>& sent : sent_) {
            put_value(out, uint32_t(sent.size()));

            for (const LineFrame& frame : sent) {
                put_value(out, frame);
            }
        }
    }

    void load(const uint8_t*& p) {
        get_value(p, forgotten_before_);

        for (LineFault& fault : faults_) {
            get_value(p, fault.t0);
            get_value(p, fault.t1);
            get_value(p, fault.seen);
        }

        for (std::deque<LineFrame>& sent : sent_) {
            uint32_t count = 0;
            get_value(p, count);
            sent.clear();

            for (uint32_t i = 0; i < count; i++) {
                LineFrame frame;
                get_value(p, frame);
                sent.push_back(frame);
            }
        }
    }

    Tap tap;

   private:
    // a party keeps its last characters; a receiver needs at most one back
    static constexpr size_t kFramesKept = 64;
    // the most cells a character has (start, 9 data, stop) rounded up
    static constexpr int kMaxCells = 12;

    // everything that ended before this has been dropped because a party sent more than kFramesKept characters
    uint64_t forgotten_before_ = 0;

    static size_t index(Party party) {
        return size_t(party);
    }

    // the anchored faults: their window from the nth character of their party
    void resolve_anchored_faults(Party party, const LineFrame& frame) {
        for (LineFault& fault : faults_) {
            const bool waiting = fault.anchored && fault.anchor == party && fault.t0 == kNever;
            if (waiting && frame.start >= fault.from && ++fault.seen == fault.nth) {
                const uint64_t anchor_time = party == Party::Ecu ? frame.start : frame.end();
                fault.t0 = anchor_time + fault.delay;
                fault.t1 = fault.t0 + fault.width;
            }
        }
    }

    // what `party` itself is sending at `t` (idle high between and after its characters)
    int party_level(Party party, uint64_t t) const {
        const std::deque<LineFrame>& sent = sent_[index(party)];
        for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
            if (t >= it->end()) {
                return 1;  // after the last character that started before t
            }

            if (t >= it->start) {
                return (it->pattern >> ((t - it->start) / it->bit)) & 1;
            }
        }

        return 1;
    }

    // the wired-AND of the parties, or what a wire fault holds it at
    int wire_level(uint64_t t, Party receiver) const {
        for (const LineFault& fault : faults_) {
            if (t < fault.t0 || t >= fault.t1) {
                continue;
            }

            switch (fault.kind) {
                case LineFaultKind::ShortToGround: return 0;
                case LineFaultKind::ShortToBattery: return 1;
                case LineFaultKind::ReceiveOpen:
                    if (receiver == Party::Ecu) {
                        return 1;  // the ECU's input reads idle
                    }

                    break;
            }
        }

        for (const Party party : {Party::Ecu, Party::Tester}) {
            if (!party_level(party, t)) {
                return 0;
            }
        }

        return 1;
    }

    std::deque<LineFrame> sent_[2];
    std::vector<LineFault> faults_;
    std::vector<Listener> listeners_;
};

// A UART receiver on the line (the SCI's and the tester's): finds the start bit's falling edge, samples every cell at
// RT8/RT9/RT10 of 16 (majority; disagreement is noise) and completes at the stop bit's RT9.
struct UartRx {
    // the sample point RTn of 16 within a bit cell, in cycles
    static uint64_t rt(uint32_t bit, int n) {
        return (uint64_t(n) * uint64_t(bit)) / 16;
    }

    uint64_t hunt_from = 0;   // looks for a start bit from here
    uint64_t start = kNever;  // the start bit found (kNever: none)
    uint32_t bit = 0;         // cycles per bit, latched at the start bit
    uint8_t nbits = 10;       // cells: start, data (8 or 9), stop
    bool enabled = false;
    Party who = Party::Ecu;  // the receiver (KLine::level): the ECU's or the tester's
    uint8_t padding = 0;     // (a snapshot's bytes are all members: put_value)

    // when the character being received completes (kNever: none)
    uint64_t completion() const {
        return start == kNever ? kNever : start + uint64_t(bit) * (nbits - 1) + rt(bit, 9);
    }

    // Re-plan after a line change or a new hunt: the start bit (if not already in it).
    void plan(const KLine& line, uint64_t now, uint32_t bit_now, uint8_t nbits_now) {
        if (!enabled || bit_now == 0) {
            start = kNever;
            return;
        }

        if (start != kNever && start <= now) {
            return;  // receiving a character
        }

        start = line.next_fall(hunt_from, who);
        bit = bit_now;
        nbits = nbits_now;
    }

    struct Char {
        uint16_t data;       // the data cells (LSB first), without start and stop
        bool fe, nf, valid;  // framing error, noise, a real start bit
    };

    // Sample the frame that completes now; then hunt again from the completion.
    Char take(const KLine& line) {
        Char c{0, false, false, true};
        bool noise = false;
        const auto cell = [&](int k) {
            const uint64_t cell_start = start + uint64_t(bit) * uint64_t(k);
            const int early = line.level(cell_start + rt(bit, 8), who);
            const int middle = line.level(cell_start + rt(bit, 9), who);
            const int late = line.level(cell_start + rt(bit, 10), who);
            if (early != middle || middle != late) {
                noise = true;
            }

            return early + middle + late >= 2 ? 1 : 0;
        };

        if (cell(0)) {
            // not a start bit after all: hunt again from its RT10
            c.valid = false;
            hunt_from = start + rt(bit, 10);
            start = kNever;
            return c;
        }

        for (int k = 1; k < nbits - 1; k++) {
            if (cell(k)) {
                c.data |= uint16_t(1u << (k - 1));
            }
        }

        c.fe = !cell(nbits - 1);
        c.nf = noise;
        hunt_from = completion();
        start = kNever;
        return c;
    }
};

}  // namespace sim::common
