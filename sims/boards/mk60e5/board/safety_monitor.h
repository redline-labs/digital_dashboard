// The safety monitor on SPI select 1: a challenge and response watchdog that enables the valve supply relay, the valve
// drivers and the pump only while the microcontroller proves that it is alive. What it does was measured on a unit
// (docs/sims/mk60e5-power.md). It sees its pins only: the select and its frames, the microcontroller's error output,
// and its own clock.
//
//   A challenge  one select of two 8-bit frames, 0x00 and the challenge byte. The bytes are the steps of a 9-bit shift
//                register (lfsr_next) that the chip runs too and compares. During the select the error output must rise
//                once: the software provokes an error between the two frames, which proves the error path.
//   The seed     0x05 and 0x81 load the register; its first step, 0x13, starts the watchdog. From 0x81 the sequence
//                has the period 210 and holds neither 0x05 nor 0x00, so 0x05 is always a seed and 0x00 always wrong.
//   The window   a challenge has to follow the last one by 5 to 10 ms, the seed's two bytes too.
//
//   state     outputs  left by
//   Reset     off      the seed
//   seeding   off      the first step, a wrong byte, a timeout
//   Run       on       a wrong byte, an early one, a timeout (to Reset); no error edge in a challenge (to Error)
//   Error     off      the seed only. The state at power-on and after a reset of the microcontroller
//
// An error edge outside a select leads to Error from every state. Entering Error switches the CAN transceivers off.
// An over-voltage, which the ASIC detects, holds the chip in Reset (or in Error) while it lasts.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "common/faults.h"
#include "sc560002/spi_chip.h"

namespace sim::mk60e5 {

// Whether the monitor's select line is cut. A fault opens it.
struct LineOpen {
    bool open = false;
};
bool apply_effect(LineOpen& line, const common::Effect& effect, const common::FaultContext& context);

class SafetyMonitor : public sc560002::SpiSlave {
   public:
    enum class State : uint8_t {
        Reset = 0,
        SeedStarted = 1,          // 0x05 seen, waiting for 0x81
        AwaitFirstChallenge = 2,  // 0x81 seen, the register loaded: waiting for its first step
        Run = 3,
        Error = 4,
    };
    static constexpr uint8_t kSeedA = 0x05;
    static constexpr uint8_t kSeedB = 0x81;

    // The monitor's bits of the status word in the ASIC's replies; the ASIC adds its own (bits 5, 6 and 8).
    static constexpr uint16_t kStatusRunning = 0x004;     // the sequence is right, the outputs enabled
    static constexpr uint16_t kStatusOutputsOff = 0x200;  // relay, valve drivers and pump off
    static constexpr uint16_t kStatusError = 0x280;       // bit 7: error; and the outputs off

    // The two reply bytes of a challenge tell the state it found.
    static constexpr std::array<uint8_t, 2> kReplyRunning{0x40, 0x80};
    static constexpr std::array<uint8_t, 2> kReplyReset{0xC0, 0x00};  // or seeding
    static constexpr std::array<uint8_t, 2> kReplyError{0xC0, 0x10};
    // In the first of them:
    static constexpr uint8_t kReplyUnconfigured = 0x14;  // set until replies_configured
    static constexpr uint8_t kReplyDriversHeld = 0x40;   // running: cleared by release_drivers()
    static constexpr uint8_t kReplyOverVoltage = 0x08;   // the ASIC's over-voltage latch

    // How long after a wrong byte or a timeout the running chip resets while reset_delayed (measured: 5 to 5.5 ms).
    static constexpr double kDelayedResetSeconds = 0.00525;

    // `site`: where the fault points register (.challenge, .select, .clock).
    explicit SafetyMonitor(const common::FaultSite& site = {});

    common::FaultPointBase& challenge_point() {
        return challenge_fault_;
    }
    common::FaultPointBase& select_point() {
        return select_fault_;
    }
    common::FaultPointBase& clock_point() {
        return clock_fault_;
    }

    // One step of the challenge register (b, x) to (b', x'). Returns b'; x' is bit 3 of b.
    static constexpr uint8_t lfsr_next(uint8_t b, uint8_t x) {
        const auto shifted = uint8_t((b & 0x77) * 2);
        const auto feedback_bit4 = uint8_t(((b >> 3) ^ (b >> 2)) & 0x10);
        const auto feedback_bit0 = uint8_t((x ^ (b >> 1) ^ b) & 1);
        return uint8_t(shifted + feedback_bit4 + feedback_bit0);
    }

    // Without a clock no time passes and no challenge is judged.
    void connect_clock(common::Clock clock) {
        clock_ = std::move(clock);
    }

    // The select and its frames.
    const char* name() const override {
        return "monitor";
    }
    void begin() override;
    uint32_t xfer(uint32_t word, unsigned bits) override;
    void end() override;
    // The microcontroller's error output, at every change.
    void err_line(bool level);

    // The outputs at `t`, which is not before the last event.
    bool enabled(uint64_t t) const {
        return state_at(t) == State::Run;
    }
    uint16_t status(uint64_t t) const;
    // The status now; a timeout that has passed is taken (and counted).
    uint16_t read_status();
    // When the outputs drop by themselves (the timeout), kNever if they do not.
    uint64_t enable_ends() const;

    // Before every change of the outputs: what they drive is integrated up to now.
    std::function<void()> before_change;
    // Entering Error, from any other state: both CAN transceivers switch off.
    std::function<void()> on_error_entered;
    // What the ASIC's registers configure here. None connected: as if the first were true and the others false.
    std::function<bool()> replies_configured;   // register 0x2D0 was written 0x001
    std::function<bool()> reset_delayed;        // register 0x2C8 was written 0x010: kDelayedResetSeconds
    std::function<bool()> report_over_voltage;  // the over-voltage latch, asked at the first reply of every select

    // The supply crossed the ASIC's over-voltage threshold. Over it the chip takes no challenge.
    void hold_in_reset(bool held);
    bool held_in_reset() const {
        return held_;
    }

    // A supply path of the valve drivers was switched on. While running this releases the drivers, for the rest of the
    // power cycle, whatever the chip's state does; after an over-voltage nothing releases them until the next one.
    void release_drivers();
    bool drivers_released() const {
        return drivers_released_ && state_ == State::Run;
    }

    // The window in seconds of the chip's clock: the midpoints of what was measured (4 ms early, 5 and 10 ms taken,
    // 11 ms a timeout).
    double challenge_min_s = 0.0045;
    double challenge_max_s = 0.0105;

    // The line faults, all at once: bits of the challenge byte flipped, the select line open, the chip's oscillator as
    // a ratio to nominal (2: twice as fast). Throws std::runtime_error unless the ratio is positive.
    void set_line_faults(uint8_t xor_bits, bool select_open, double clock_scale);
    static double checked_clock_scale(double ratio);
    double clock_scale() const {
        return clock_scale_;
    }

    // A reset output, which the unit's chip does not have (measured): off at 0. Otherwise, once the chip has run, no
    // accepted challenge for `seconds` of its clock pulses the microcontroller's reset.
    void set_reset_after(double seconds) {
        reset_after_ = seconds;
    }
    // When that pulse is due, kNever if it is not.
    uint64_t reset_due() const;
    // The microcontroller took it.
    void on_reset_pulse() {
        resets_++;
        reset_armed_ = false;
    }
    uint64_t resets() const {
        return resets_;
    }

    // The microcontroller went through a reset, of any cause: to Error.
    void on_mcu_reset();
    // The chip's supply was lost.
    void power_reset();
    // The ASIC's soft reset (register 0x00C bit 0): to Reset, and the microcontroller runs on.
    void asic_reset();

    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    struct Counts {
        uint64_t good = 0;
        uint64_t wrong = 0;
        uint64_t early = 0;
        uint64_t timeouts = 0;
        uint64_t err_missing = 0;  // no error edge in a challenge
        uint64_t err_outside = 0;  // one outside
        uint64_t seeds = 0;
    };
    const Counts& counts() const {
        return counts_;
    }
    State state() const {
        return state_;
    }

   private:
    // The chip's copy of the challenge register.
    struct ChallengeRegister {
        uint8_t value = 0;
        uint8_t x = 0;

        uint8_t expected() const {
            return lfsr_next(value, x);
        }
        void accept(uint8_t challenge) {
            x = (value >> 3) & 1;
            value = challenge;
        }
    };
    // The select in progress, or the last one.
    struct Select {
        State found = State::Error;  // the state it found: its reply
        bool asserted = false;
        bool err_seen = false;  // the error output rose
        bool ignored = false;   // the line is open: the chip does not see it
        uint8_t frames = 0;
        uint8_t command = 0;
        uint8_t challenge = 0;
    };

    uint64_t ticks(double chip_seconds) const;
    State state_at(uint64_t t) const;
    uint64_t deadline() const;
    void settle(uint64_t now);
    void settle_now();
    void go(State next);
    void enter_error();
    void start_seed(uint64_t now);
    uint8_t first_reply() const;
    void on_unknown_select();
    void on_challenge(uint8_t challenge, uint64_t now);
    void on_challenge_while_running(uint8_t challenge, uint64_t now);
    void refuse_challenge(uint8_t challenge, bool early, uint64_t now);
    void on_second_seed_byte(uint8_t challenge, uint64_t now);
    void on_first_challenge(uint8_t challenge, uint64_t now);
    void accept_challenge(uint8_t challenge, uint64_t now);

    common::Clock clock_;
    double reset_after_ = 0;

    // Set by the fault points.
    uint8_t flipped_bits_ = 0;
    bool select_open_ = false;
    double clock_scale_ = 1.0;
    common::FaultPoint<common::FlipBits> challenge_fault_;
    common::FaultPoint<LineOpen> select_fault_;
    common::FaultPoint<double> clock_fault_;

    State state_ = State::Error;
    ChallengeRegister register_;
    Select select_;
    uint64_t last_challenge_ = 0;  // the last accepted challenge or seed byte
    // A delayed reset that is decided: the chip runs on until then.
    uint64_t pending_reset_ = kNever;
    bool err_level_ = false;
    bool drivers_released_ = false;
    bool held_ = false;          // by an over-voltage
    bool drivers_held_ = false;  // an over-voltage since power-on
    bool reset_armed_ = false;   // the chip has run since the microcontroller's last reset
    uint64_t resets_ = 0;
    Counts counts_;
};

}  // namespace sim::mk60e5
