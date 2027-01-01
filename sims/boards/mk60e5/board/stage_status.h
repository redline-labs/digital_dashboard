// What the driver stage reports of the relay, the pump and the test supply in the ASIC's register 0x2F0: conditions of
// the drive, each behind a filter in time.
//
//   bit 0   the relay is requested with its driver shut and its contact open. After 19.5 ms this latches, through a
//           release of the request too, and holds the relay open until the output control is written with its bit 5,
//           which starts the 19.5 ms again. The next transfer of 0x2F0 after that write still reports it.
//   bit 2   open load: the pump is driven and draws no current.
//   bit 3   the test supply is on with the relay open, and a coil loads it.
//   bit 6   clear while the pump motor draws current.
//
// The times are measured (November 2026) against samples every 1 ms, but for bit 6's, which come from reads every 8 us.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "common/clock.h"

namespace sim::mk60e5 {

// A level, when it was taken, and how long it was high the last time. (A snapshot takes the bytes: no padding.)
struct TimedLevel {
    bool high = false;
    std::array<uint8_t, 7> unused = {};
    uint64_t since = 0;
    uint64_t last_high_ticks = 0;

    void set(bool level, uint64_t t);
};

class StageStatus {
   public:
    // `clock` outlives this; only its rate is used.
    explicit StageStatus(const common::Clock& clock) : clock_(clock) {
    }

    struct Conditions {
        bool unanswered;    // bit 0's
        bool loaded;        // bit 3's
        bool open_load;     // bit 2's
        bool pump_current;  // bit 6's
    };
    // The conditions from `t` on.
    void track(const Conditions& conditions, uint64_t t);
    // Time has come to `t`: bit 0 latches.
    void settle(uint64_t t);

    // The relay can close: no request went unanswered, and the driver has not shut under one.
    bool relay_allowed() const {
        return state_.request_armed && !state_.unanswered_latched;
    }
    // The driver has shut with the relay requested: the relay stays open until rearm().
    void disarm_request() {
        state_.request_armed = false;
    }
    // The output control was written with bit 5. Everything is tracked up to `t`.
    void rearm(uint64_t t);

    // The bits at `t`, tracked up to there.
    bool relay_unanswered(uint64_t t);  // takes the report that rearm() left
    bool pump_open_load(uint64_t t) const;
    bool pump_conducting(uint64_t t) const;
    bool test_supply_loaded(uint64_t t) const;
    bool test_supply_loaded_lately(uint64_t t) const;  // now or within the last 2 ms, without the filter

    // The filters: 19.5 ms, or within the next millisecond. Bit 2's applies from the next drive without current on.
    void set_open_load_filter(bool slow) {
        state_.open_load_slow = slow;
    }
    // Bit 0's report alone: it latches, and holds the relay, after 19.5 ms either way. Assumed.
    void set_unanswered_filter(bool slow) {
        state_.unanswered_slow = slow;
    }

    void power_lost() {
        state_ = {};
    }

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    uint64_t ticks(double seconds) const {
        return uint64_t(seconds * double(clock_.hz()));
    }

    struct State {
        TimedLevel unanswered;
        TimedLevel loaded;
        TimedLevel open_load;
        TimedLevel pump_current;
        bool unanswered_latched = false;
        bool report_pending = false;  // rearm() cleared the bit: reported once more
        bool request_armed = true;
        bool unanswered_slow = true;  // the power-up value of register 0x2E0
        bool open_load_slow = false;  // ... and of 0x2E8
        bool open_load_slow_at_onset = false;
        std::array<uint8_t, 2> unused = {};
    };
    const common::Clock& clock_;
    State state_;
};

}  // namespace sim::mk60e5
