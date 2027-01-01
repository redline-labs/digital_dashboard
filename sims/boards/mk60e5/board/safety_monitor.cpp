#include "mk60e5/board/safety_monitor.h"

#include <cmath>
#include <cstdint>
#include <stdexcept>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

constexpr uint8_t kChallengeFrames = 2;
constexpr uint8_t kChallengeCommand = 0x00;
constexpr uint64_t kSequencePeriod = 210;

// The period of the sequence from the seed, 0 if it holds a byte that has to stay outside it.
constexpr uint64_t sequence_period() {
    uint8_t value = SafetyMonitor::kSeedB;
    uint8_t x = 0;
    uint64_t steps = 0;
    do {
        const uint8_t next = SafetyMonitor::lfsr_next(value, x);
        x = (value >> 3) & 1;
        value = next;
        steps++;
        if (value == SafetyMonitor::kSeedA || value == 0x00) {
            return 0;
        }
    } while ((value != SafetyMonitor::kSeedB || x != 0) && steps <= kSequencePeriod);
    return steps;
}
static_assert(SafetyMonitor::lfsr_next(SafetyMonitor::kSeedB, 0) == 0x13);
static_assert(sequence_period() == kSequencePeriod);

}  // namespace

bool apply_effect(LineOpen& line, const common::Effect& effect, const common::FaultContext&) {
    if (effect.kind != common::EffectKind::Open) {
        return false;
    }
    line.open = true;
    return true;
}

SafetyMonitor::SafetyMonitor(const common::FaultSite& site)
    : challenge_fault_(site, "challenge", "bits of the challenge byte flipped on the way to the chip (a wrong answer)",
                       "flip", common::FlipBits{},
                       [this](int, const common::FlipBits& corrupt) { flipped_bits_ = uint8_t(corrupt.flip); }),
      select_fault_(site, "select", "the chip's select line open: no challenge reaches it (missed answers)", "open",
                    LineOpen{}, [this](int, const LineOpen& line) { select_open_ = line.open; }),
      clock_fault_(site, "clock",
                   "the chip's oscillator at a multiple of nominal (value: the ratio, above 0): the firmware's 10 ms "
                   "fall outside the chip's window",
                   "stuck", 1.0, [this](int, const double& ratio) {
                       if (checked_clock_scale(ratio) != clock_scale_ && before_change) {
                           before_change();  // the timeout moves
                       }
                       clock_scale_ = ratio;
                   }) {
}

void SafetyMonitor::set_line_faults(uint8_t xor_bits, bool select_open, double clock_scale) {
    flipped_bits_ = xor_bits;
    select_open_ = select_open;
    clock_scale_ = checked_clock_scale(clock_scale);
}

double SafetyMonitor::checked_clock_scale(double ratio) {
    if (!(ratio > 0) || !std::isfinite(ratio)) {
        throw std::runtime_error("board.monitor.clock: the ratio must be a positive number");
    }
    return ratio;
}

// ------------------------------------------------------------------------------------------------ time and outputs

// A time of the chip's own clock in the machine's ticks.
uint64_t SafetyMonitor::ticks(double chip_seconds) const {
    return uint64_t(chip_seconds / clock_scale_ * double(clock_.hz()));
}

// The last tick of the present state if no challenge comes, kNever if it does not end by itself.
uint64_t SafetyMonitor::deadline() const {
    const bool timed = state_ == State::Run || state_ == State::SeedStarted || state_ == State::AwaitFirstChallenge;
    if (!timed || !clock_.connected()) {
        return kNever;
    }
    // A wrong byte's reset replaces the timeout (measured: 6 ms after a byte that came 10 ms after the last).
    if (pending_reset_ != kNever) {
        return pending_reset_ - 1;
    }
    const bool late = state_ == State::Run && reset_delayed && reset_delayed();
    return last_challenge_ + ticks(challenge_max_s + (late ? kDelayedResetSeconds : 0.0));
}

SafetyMonitor::State SafetyMonitor::state_at(uint64_t t) const {
    return t > deadline() ? State::Reset : state_;
}

uint64_t SafetyMonitor::enable_ends() const {
    return state_ == State::Run ? deadline() : kNever;
}

uint16_t SafetyMonitor::status(uint64_t t) const {
    switch (state_at(t)) {
        case State::Run: return kStatusRunning;
        case State::Error: return kStatusError;
        case State::Reset:
        case State::SeedStarted:
        case State::AwaitFirstChallenge: return kStatusOutputsOff;
    }
    return kStatusOutputsOff;
}

uint16_t SafetyMonitor::read_status() {
    settle_now();
    return status(clock_.now());
}

// Takes a timeout or a delayed reset that has passed by `now`.
void SafetyMonitor::settle(uint64_t now) {
    if (now <= deadline()) {
        return;
    }
    const bool timed_out = pending_reset_ == kNever;
    go(State::Reset);
    if (timed_out) {
        counts_.timeouts++;
    }
}

void SafetyMonitor::settle_now() {
    if (clock_.connected()) {
        settle(clock_.now());
    }
}

void SafetyMonitor::go(State next) {
    if (next == state_) {
        return;
    }
    const bool was_running = state_ == State::Run;
    if (was_running != (next == State::Run) && before_change) {
        before_change();
    }
    if (was_running) {
        pending_reset_ = kNever;
    }
    state_ = next;
}

void SafetyMonitor::enter_error() {
    const bool entered = state_ != State::Error;
    go(State::Error);
    if (entered && on_error_entered) {
        on_error_entered();
    }
}

// ------------------------------------------------------------------------------------------------------ the select

void SafetyMonitor::begin() {
    select_.frames = 0;
    select_.ignored = select_open_;
    if (select_.ignored) {
        return;
    }
    select_.asserted = true;
    select_.err_seen = false;
    settle_now();
    select_.found = state_;
}

uint8_t SafetyMonitor::first_reply() const {
    const bool found_running = select_.found == State::Run;
    uint8_t reply = found_running ? kReplyRunning[0] : kReplyReset[0];
    static_assert(kReplyReset[0] == kReplyError[0]);
    if (replies_configured && !replies_configured()) {
        reply |= kReplyUnconfigured;
    }
    if (found_running && drivers_released_) {
        reply &= uint8_t(~kReplyDriversHeld);
    }
    if (report_over_voltage && report_over_voltage()) {
        reply |= kReplyOverVoltage;
    }
    return reply;
}

uint32_t SafetyMonitor::xfer(uint32_t word, unsigned) {
    if (select_.ignored) {
        return 0;
    }
    const uint8_t frame = select_.frames;
    if (frame < 0xFF) {
        select_.frames++;
    }
    if (frame == 0) {
        select_.command = uint8_t(word);
        return first_reply();
    }
    if (frame == 1) {
        select_.challenge = uint8_t(word) ^ flipped_bits_;
        return select_.found == State::Run     ? kReplyRunning[1]
               : select_.found == State::Error ? kReplyError[1]
                                               : kReplyReset[1];
    }
    return 0;
}

void SafetyMonitor::end() {
    if (select_.ignored) {
        return;
    }
    select_.asserted = false;
    if (!clock_.connected()) {
        return;
    }
    const uint64_t now = clock_.now();
    settle(now);

    // Measured while running: one frame is a challenge without its error edge, even with an edge right after it, and of
    // three frames the third is ignored.
    if (select_.frames == 1 && state_ == State::Run) {
        counts_.err_missing++;
        enter_error();
        return;
    }
    const bool is_challenge = select_.command == kChallengeCommand &&
                              (select_.frames == kChallengeFrames || select_.frames == kChallengeFrames + 1);
    if (!is_challenge) {
        on_unknown_select();
        return;
    }
    on_challenge(select_.challenge, now);
}

void SafetyMonitor::on_unknown_select() {
    static model_gap::Once<1> gap;
    model_gap::warn(gap,
                    "monitor: select with {} frames, first byte 0x{:02x}, in state {}: not measured; treated as a "
                    "sequence error",
                    select_.frames, select_.command, int(state_));
    if (state_ == State::Run) {
        counts_.wrong++;
        go(State::Reset);
    }
}

void SafetyMonitor::err_line(bool level) {
    const bool rising = level && !err_level_;
    err_level_ = level;
    if (!rising) {
        return;
    }
    if (select_.asserted) {
        select_.err_seen = true;
        return;
    }
    if (!clock_.connected()) {
        return;
    }
    // Measured while running and in Reset; seeding is taken to be as Reset.
    settle(clock_.now());
    if (state_ != State::Error) {
        counts_.err_outside++;
        enter_error();
    }
}

// -------------------------------------------------------------------------------------------------- the challenges

void SafetyMonitor::on_challenge(uint8_t challenge, uint64_t now) {
    if (held_) {
        return;
    }
    switch (state_) {
        case State::Run: on_challenge_while_running(challenge, now); return;
        case State::SeedStarted: on_second_seed_byte(challenge, now); return;
        case State::AwaitFirstChallenge: on_first_challenge(challenge, now); return;
        case State::Reset:
        case State::Error:
            if (challenge == kSeedA) {
                start_seed(now);
            }
            return;
    }
}

void SafetyMonitor::start_seed(uint64_t now) {
    counts_.seeds++;
    last_challenge_ = now;
    go(State::SeedStarted);
}

void SafetyMonitor::on_second_seed_byte(uint8_t challenge, uint64_t now) {
    if (challenge == kSeedB) {
        last_challenge_ = now;
        register_ = {.value = kSeedB, .x = 0};
        go(State::AwaitFirstChallenge);
    } else if (challenge == kSeedA) {
        last_challenge_ = now;  // repeated, it does no harm (measured)
    } else {
        go(State::Reset);
    }
}

void SafetyMonitor::on_first_challenge(uint8_t challenge, uint64_t now) {
    if (challenge == register_.expected()) {
        accept_challenge(challenge, now);
        reset_armed_ = true;
        go(State::Run);
    } else if (challenge == kSeedA) {
        start_seed(now);
    } else {
        go(State::Reset);
    }
}

void SafetyMonitor::accept_challenge(uint8_t challenge, uint64_t now) {
    register_.accept(challenge);
    last_challenge_ = now;
    counts_.good++;
}

void SafetyMonitor::on_challenge_while_running(uint8_t challenge, uint64_t now) {
    const double since_last = double(now - last_challenge_) * clock_scale_ / double(clock_.hz());
    // The reset is decided already, by a wrong byte or the timeout, and only delayed: any challenge brings it at once
    // (measured: a byte 2 ms after a wrong one, reset within 1 ms of it).
    if (pending_reset_ != kNever || since_last > challenge_max_s) {
        pending_reset_ = kNever;
        go(State::Reset);
        return;
    }

    const bool early = since_last < challenge_min_s;
    if (early || challenge != register_.expected()) {
        refuse_challenge(challenge, early, now);
        return;
    }
    accept_challenge(challenge, now);
    if (!select_.err_seen) {
        counts_.err_missing++;
        enter_error();
    }
}

void SafetyMonitor::refuse_challenge(uint8_t challenge, bool early, uint64_t now) {
    (early ? counts_.early : counts_.wrong)++;
    if (challenge == kSeedA) {
        start_seed(now);  // it resets the chip and counts as the seed's first byte, early or not (measured)
        return;
    }
    // Whether an early challenge's reset is delayed too was not measured.
    if (!early && reset_delayed && reset_delayed()) {
        if (before_change) {
            before_change();  // the end of the enable moves
        }
        pending_reset_ = now + ticks(kDelayedResetSeconds);
        return;
    }
    go(State::Reset);
}

// ----------------------------------------------------------------------------------------- the chips and lines around

void SafetyMonitor::hold_in_reset(bool held) {
    if (held && !held_) {
        settle_now();
        if (state_ != State::Error) {
            go(State::Reset);
        }
        drivers_released_ = false;
        drivers_held_ = true;
    }
    held_ = held;
}

void SafetyMonitor::release_drivers() {
    settle_now();
    if (state_ == State::Run && !drivers_held_) {
        drivers_released_ = true;
    }
}

uint64_t SafetyMonitor::reset_due() const {
    if (!reset_armed_ || reset_after_ <= 0 || !clock_.connected()) {
        return kNever;
    }
    return last_challenge_ + ticks(reset_after_);
}

// That Error is entered at the reset itself is inferred: the first status read after one shows it, and a boot loader
// that switches the CAN transceivers on can use them.
void SafetyMonitor::on_mcu_reset() {
    reset_armed_ = false;
    settle_now();
    enter_error();
}

void SafetyMonitor::power_reset() {
    if (before_change) {
        before_change();
    }
    state_ = State::Error;
    select_ = {.found = select_.found};
    drivers_released_ = false;
    drivers_held_ = false;
    pending_reset_ = kNever;
    reset_armed_ = false;
}

void SafetyMonitor::asic_reset() {
    settle_now();
    go(State::Reset);
}

// ------------------------------------------------------------------------------------------------------- snapshots

void SafetyMonitor::save(std::vector<uint8_t>& out) const {
    put_value(out, flipped_bits_);
    put_value(out, select_open_);
    put_value(out, clock_scale_);
    put_value(out, state_);
    put_value(out, register_);
    put_value(out, select_);
    put_value(out, last_challenge_);
    put_value(out, pending_reset_);
    put_value(out, err_level_);
    put_value(out, drivers_released_);
    put_value(out, held_);
    put_value(out, drivers_held_);
    put_value(out, reset_armed_);
    put_value(out, resets_);
    put_value(out, counts_);
}

void SafetyMonitor::load(const uint8_t*& in) {
    get_value(in, flipped_bits_);
    get_value(in, select_open_);
    get_value(in, clock_scale_);
    get_value(in, state_);
    get_value(in, register_);
    get_value(in, select_);
    get_value(in, last_challenge_);
    get_value(in, pending_reset_);
    get_value(in, err_level_);
    get_value(in, drivers_released_);
    get_value(in, held_);
    get_value(in, drivers_held_);
    get_value(in, reset_armed_);
    get_value(in, resets_);
    get_value(in, counts_);
}

}  // namespace sim::mk60e5
