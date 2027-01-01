// The safety monitor by its pins: the select's frames, the microcontroller's error output and the time.
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

#include "hand_clock.h"
#include "mctest/test.h"
#include "mk60e5/board/safety_monitor.h"

using namespace sim;
using namespace sim::mk60e5;
using State = SafetyMonitor::State;

namespace {

constexpr uint8_t kFirstStep = 0x13;
constexpr uint32_t kFoundRunning = 0x4080;
constexpr uint32_t kFoundReset = 0xC000;
constexpr uint32_t kFoundError = 0xC010;

// The steps of the challenge register as the software sends them.
struct Sequence {
    uint8_t value = SafetyMonitor::kSeedB;
    uint8_t x = 0;

    uint8_t next() {
        const uint8_t following = SafetyMonitor::lfsr_next(value, x);
        x = (value >> 3) & 1;
        value = following;
        return value;
    }
};

struct Bench : test::HandClock {
    SafetyMonitor monitor;
    Sequence sequence;
    bool configured = true;  // the replies, by the ASIC's register
    bool late_reset = false;
    bool over_voltage = false;
    int output_changes = 0;
    int errors = 0;  // entered: the CAN transceivers switched off

    explicit Bench(const common::FaultSite& site = {}) : monitor(site) {
        monitor.connect_clock(clock());
        monitor.replies_configured = [this] { return configured; };
        monitor.reset_delayed = [this] { return late_reset; };
        monitor.report_over_voltage = [this] { return over_voltage; };
        monitor.before_change = [this] { output_changes++; };
        monitor.on_error_entered = [this] { errors++; };
    }

    void error_pulse() {
        monitor.err_line(true);
        monitor.err_line(false);
    }
    // One select, with the error between its first two frames. The first two replies.
    uint32_t select(const std::vector<uint8_t>& frames, bool error = true) {
        uint32_t replies = 0;
        monitor.begin();
        for (size_t i = 0; i < frames.size(); i++) {
            const uint32_t reply = monitor.xfer(frames[i], 8);
            if (i < 2) {
                replies = replies << 8 | reply;
            } else {
                CHECK_EQ(reply, 0u);
            }
            if (i == 0 && error) {
                monitor.err_line(true);
            }
        }
        monitor.end();
        monitor.err_line(false);
        return replies;
    }
    uint32_t send(uint8_t challenge, double after_ms = 10, bool error = true) {
        wait_ms(after_ms);
        return select({0x00, challenge}, error);
    }
    uint32_t feed(double after_ms = 10, bool error = true) {
        return send(sequence.next(), after_ms, error);
    }
    // To Run.
    void seed() {
        send(SafetyMonitor::kSeedA);
        send(SafetyMonitor::kSeedB);
        sequence = {};
        feed();
        CHECK_EQ(monitor.state(), State::Run);
    }
    uint32_t status() {
        return monitor.read_status();
    }
};

void reload(const SafetyMonitor& from, SafetyMonitor& into) {
    std::vector<uint8_t> saved;
    from.save(saved);
    const uint8_t* in = saved.data();
    into.load(in);
    CHECK(in == saved.data() + saved.size());
}

}  // namespace

TEST(challenge_register) {
    Sequence sequence;
    for (const uint8_t expected : std::vector<uint8_t>{0x13, 0x26, 0x4D, 0x9B, 0x37, 0x6F}) {
        CHECK_EQ(sequence.next(), expected);
    }
    sequence = {};
    int period = 0;
    do {
        sequence.next();
        CHECK(sequence.value != SafetyMonitor::kSeedA);
        CHECK(sequence.value != 0);
        period++;
    } while ((sequence.value != SafetyMonitor::kSeedB || sequence.x != 0) && period < 1000);
    CHECK_EQ(period, 210);
}

TEST(seed_starts_it_and_the_sequence_keeps_it_running) {
    Bench bench;
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));  // power-on
    CHECK_EQ(bench.send(0x05), kFoundError);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    CHECK_EQ(bench.send(0x81), kFoundReset);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    CHECK_EQ(bench.output_changes, 0);
    CHECK_EQ(bench.send(kFirstStep), kFoundReset);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusRunning));
    CHECK(bench.monitor.enabled(bench.now));
    CHECK_EQ(bench.output_changes, 1);
    bench.sequence.next();
    for (int i = 0; i < 420; i++) {
        CHECK_EQ(bench.feed(), kFoundRunning);
    }
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusRunning));
    CHECK_EQ(bench.monitor.counts().good, 421u);
    CHECK_EQ(bench.monitor.counts().seeds, 1u);
    CHECK_EQ(bench.monitor.enable_ends(), bench.now + bench.ticks(10.5));
}

TEST(seed_that_goes_wrong) {
    Bench bench;
    bench.send(0x05);
    bench.send(0x05);  // repeated: no harm
    bench.send(0x81);
    bench.send(0x05);  // a new seed
    CHECK_EQ(bench.monitor.state(), State::SeedStarted);
    bench.send(0x81);
    bench.send(0x26);  // not the first step
    CHECK_EQ(bench.monitor.state(), State::Reset);
    bench.send(0x05);
    bench.send(0x13);  // not the second byte
    CHECK_EQ(bench.monitor.state(), State::Reset);
    CHECK_EQ(bench.monitor.counts().seeds, 3u);
    // its bytes time out as challenges do
    bench.send(0x05);
    bench.send(0x81, 30);
    bench.send(0x13);
    CHECK_EQ(bench.monitor.state(), State::Reset);
    bench.send(0x05);
    bench.send(0x81);
    bench.send(0x13, 30);
    CHECK_EQ(bench.monitor.state(), State::Reset);
    CHECK_EQ(bench.monitor.counts().timeouts, 2u);
}

TEST(window) {
    for (const double gap : {4.0, 4.4, 4.6, 5.0, 10.0, 10.4, 10.6, 11.0}) {
        Bench bench;
        bench.seed();
        bench.feed();
        const bool taken = gap > 4.5 && gap < 10.5;
        CHECK_EQ(bench.feed(gap), gap < 10.5 ? kFoundRunning : kFoundReset);
        CHECK_EQ(bench.monitor.state(), taken ? State::Run : State::Reset);
        CHECK_EQ(bench.monitor.counts().early, gap < 4.5 ? 1u : 0u);
        CHECK_EQ(bench.monitor.counts().timeouts, gap > 10.5 ? 1u : 0u);
        CHECK_EQ(bench.feed(), taken ? kFoundRunning : kFoundReset);  // only the seed leaves Reset
    }
    Bench bench;
    bench.seed();
    bench.wait_ms(10.4);  // it runs out while the select is low
    bench.monitor.begin();
    bench.monitor.xfer(0x00, 8);
    bench.monitor.err_line(true);
    bench.monitor.xfer(bench.sequence.next(), 8);
    bench.wait_ms(0.2);
    bench.monitor.end();
    bench.monitor.err_line(false);
    CHECK_EQ(bench.monitor.state(), State::Reset);
    CHECK_EQ(bench.monitor.counts().timeouts, 1u);
    bench.seed();
    CHECK(bench.monitor.enabled(bench.monitor.enable_ends()));
    CHECK(!bench.monitor.enabled(bench.monitor.enable_ends() + 1));
}

TEST(wrong_byte_resets) {
    Bench bench;
    bench.seed();
    bench.send(0x00);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    CHECK_EQ(bench.monitor.counts().wrong, 1u);
    CHECK_EQ(bench.output_changes, 2);
    CHECK_EQ(bench.errors, 0);
}

TEST(seed_byte_while_running_resets_and_seeds) {
    for (const double after : {10.0, 3.0}) {
        Bench bench;
        bench.late_reset = true;  // it does not delay this one
        bench.seed();
        CHECK_EQ(bench.send(0x05, after), kFoundRunning);
        CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
        bench.send(0x81);
        bench.send(0x13);
        CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusRunning));
    }
}

TEST(challenge_without_the_error_edge_is_an_error) {
    Bench bench;
    bench.seed();
    bench.feed(10, false);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));
    CHECK_EQ(bench.monitor.counts().err_missing, 1u);
    CHECK_EQ(bench.errors, 1);
    // an edge counts for its own select only
    bench.seed();
    bench.wait_ms(10);
    bench.monitor.begin();
    bench.error_pulse();
    bench.monitor.end();  // no frame: a sequence error
    CHECK_EQ(bench.monitor.state(), State::Reset);
    // the seed needs none
    bench.send(0x05, 10, false);
    bench.send(0x81, 10, false);
    bench.send(0x13, 10, false);
    CHECK_EQ(bench.monitor.state(), State::Run);
    bench.sequence = {};
    bench.sequence.next();
    bench.feed(10, false);
    CHECK_EQ(bench.monitor.state(), State::Error);
}

TEST(error_edge_outside_a_select) {
    Bench bench;
    bench.error_pulse();  // in Error: nothing
    CHECK_EQ(bench.errors, 0);
    bench.seed();
    bench.wait_ms(5);
    bench.error_pulse();
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));
    CHECK_EQ(bench.errors, 1);
    // what does not leave it
    CHECK_EQ(bench.feed(5), kFoundError);
    CHECK_EQ(bench.send(0x00), kFoundError);
    bench.wait_ms(80);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));
    // from Reset, and from a seed begun
    CHECK_EQ(bench.send(0x05), kFoundError);
    bench.error_pulse();
    CHECK_EQ(bench.monitor.state(), State::Error);
    bench.seed();
    bench.send(0x00);
    bench.wait_ms(5);
    bench.error_pulse();
    CHECK_EQ(bench.monitor.state(), State::Error);
    CHECK_EQ(bench.monitor.counts().err_outside, 3u);
    CHECK_EQ(bench.errors, 3);
    bench.seed();
    bench.wait_ms(30);  // after a timeout
    bench.error_pulse();
    CHECK_EQ(bench.monitor.state(), State::Error);
    CHECK_EQ(bench.monitor.counts().timeouts, 1u);
    // a level that stays is no edge
    bench.wait_ms(10);
    bench.monitor.err_line(true);
    bench.send(0x05, 0, false);
    bench.monitor.err_line(false);
    CHECK_EQ(bench.monitor.state(), State::SeedStarted);
}

TEST(selects_of_other_lengths) {
    Bench one;
    one.seed();
    one.wait_ms(10);
    one.select({one.sequence.next()});
    CHECK_EQ(one.monitor.state(), State::Error);
    CHECK_EQ(one.monitor.counts().err_missing, 1u);

    Bench three;
    three.seed();
    three.wait_ms(10);
    CHECK_EQ(three.select({0x00, three.sequence.next(), 0x00}), kFoundRunning);
    for (int i = 0; i < 4; i++) {
        three.feed();
    }
    CHECK_EQ(three.monitor.state(), State::Run);

    // not measured: a sequence error
    std::vector<uint8_t> many(258);
    many[1] = 0x26;
    for (const auto& frames : {std::vector<uint8_t>{0, 0x26, 0, 0}, {0x01, 0x26}, {}, many}) {
        Bench bench;
        bench.seed();
        bench.wait_ms(10);
        bench.select(frames);
        CHECK_EQ(bench.monitor.state(), State::Reset);
        CHECK_EQ(bench.monitor.counts().wrong, 1u);
        bench.select(frames);
        CHECK_EQ(bench.monitor.counts().wrong, 1u);
    }
}

// From power-on a wrong byte acts at once; with the ASIC's register written, 5.25 ms later.
TEST(delayed_reset_of_a_wrong_byte) {
    Bench bench;
    bench.late_reset = true;
    for (int good = 1; good <= 8; good++) {
        bench.seed();
        for (int i = 1; i < good; i++) {
            bench.feed();
        }
        bench.send(0x00);
        CHECK_EQ(bench.monitor.enable_ends() + 1, bench.now + bench.ticks(5.25));
        bench.wait_ms(5.15);
        CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusRunning));
        bench.wait_ms(0.2);
        CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    }
    CHECK_EQ(bench.monitor.counts().wrong, 8u);
    CHECK_EQ(bench.monitor.counts().timeouts, 0u);
    CHECK_EQ(bench.output_changes, 24);  // on, the end moved, off

    bench.seed();
    bench.feed(4);  // an early one: at once
    CHECK_EQ(bench.monitor.state(), State::Reset);

    bench.seed();
    bench.send(0x00);
    bench.feed(2);  // any challenge before the delayed reset: at once, and no seed
    CHECK_EQ(bench.monitor.state(), State::Reset);
    bench.seed();
    bench.send(0x00);
    bench.send(0x05, 2);
    CHECK_EQ(bench.monitor.state(), State::Reset);
    bench.seed();
    bench.send(0x00, 5);
    bench.feed(2);  // the right byte, in the window
    CHECK_EQ(bench.monitor.state(), State::Reset);

    bench.seed();
    bench.send(0x00);
    bench.monitor.power_reset();  // forgets it
    bench.seed();
    CHECK_EQ(bench.monitor.enable_ends(), bench.now + bench.ticks(15.75));
}

TEST(delayed_reset_of_a_timeout) {
    Bench bench;
    bench.seed();
    bench.late_reset = true;
    bench.wait_ms(15.65);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusRunning));
    bench.wait_ms(0.2);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    CHECK_EQ(bench.monitor.counts().timeouts, 1u);
    // the seed's bytes are not delayed
    bench.send(0x05);
    bench.wait_ms(10.6);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    CHECK_EQ(bench.monitor.state(), State::Reset);
    // a challenge after the timeout, still running: reset at once
    bench.seed();
    CHECK_EQ(bench.feed(12), kFoundRunning);
    CHECK_EQ(bench.monitor.state(), State::Reset);
}

TEST(replies_by_configuration) {
    Bench bench;
    bench.configured = false;
    CHECK_EQ(bench.send(0x05), 0xD410u);
    CHECK_EQ(bench.send(0x81), 0xD400u);
    CHECK_EQ(bench.send(0x13), 0xD400u);
    bench.sequence.next();
    CHECK_EQ(bench.feed(), 0x5480u);
    bench.monitor.release_drivers();
    CHECK_EQ(bench.feed(), 0x1480u);
    bench.configured = true;
    CHECK_EQ(bench.feed(), 0x0080u);
}

TEST(drivers_stay_released_for_the_power_cycle) {
    Bench bench;
    bench.monitor.release_drivers();  // not running: nothing
    bench.seed();
    CHECK(!bench.monitor.drivers_released());
    bench.monitor.release_drivers();
    CHECK(bench.monitor.drivers_released());
    bench.send(0x00);
    CHECK(!bench.monitor.drivers_released());
    CHECK_EQ(bench.send(0x05), kFoundReset);
    bench.seed();
    CHECK(bench.monitor.drivers_released());
    CHECK_EQ(bench.feed(), 0x0080u);
    bench.monitor.power_reset();
    bench.seed();
    CHECK(!bench.monitor.drivers_released());
    // a timeout that has passed is taken first
    bench.wait_ms(20);
    bench.monitor.release_drivers();
    bench.seed();
    CHECK(!bench.monitor.drivers_released());
}

TEST(over_voltage_holds_it) {
    Bench bench;
    bench.seed();
    bench.monitor.release_drivers();
    bench.over_voltage = true;
    bench.monitor.hold_in_reset(true);
    CHECK(bench.monitor.held_in_reset());
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    CHECK_EQ(bench.errors, 0);
    for (const uint8_t byte : std::vector<uint8_t>{0x05, 0x81, 0x13}) {
        CHECK_EQ(bench.send(byte), 0xC800u);
    }
    CHECK_EQ(bench.monitor.state(), State::Reset);

    SafetyMonitor other;
    reload(bench.monitor, other);
    CHECK(other.held_in_reset());

    bench.monitor.hold_in_reset(false);
    bench.over_voltage = false;
    CHECK_EQ(bench.send(0x05), kFoundReset);
    bench.seed();
    bench.monitor.release_drivers();  // no more in this power cycle
    CHECK(!bench.monitor.drivers_released());
    bench.monitor.power_reset();
    bench.seed();
    bench.monitor.release_drivers();
    CHECK(bench.monitor.drivers_released());

    Bench from_power_on;
    from_power_on.over_voltage = true;
    from_power_on.monitor.hold_in_reset(true);
    CHECK_EQ(from_power_on.send(0x05), 0xC810u);
    CHECK_EQ(from_power_on.status(), uint32_t(SafetyMonitor::kStatusError));
}

TEST(resets_from_outside) {
    for (const bool timed_out : {false, true}) {
        Bench bench;
        bench.seed();
        bench.wait_ms(timed_out ? 30 : 1);
        bench.monitor.on_mcu_reset();
        CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));
        CHECK_EQ(bench.errors, 1);
        CHECK_EQ(bench.monitor.counts().timeouts, timed_out ? 1u : 0u);
        bench.monitor.on_mcu_reset();
        CHECK_EQ(bench.errors, 1);
        bench.seed();
    }
    Bench bench;
    bench.monitor.asic_reset();
    CHECK_EQ(bench.monitor.state(), State::Reset);
    bench.seed();
    bench.monitor.asic_reset();
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusOutputsOff));
    bench.seed();
    const int changes = bench.output_changes;
    bench.monitor.power_reset();
    CHECK_EQ(bench.output_changes, changes + 1);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));
    // in the middle of a select
    bench.monitor.begin();
    bench.monitor.xfer(0x00, 8);
    bench.monitor.xfer(0x05, 8);
    bench.monitor.power_reset();
    bench.monitor.end();
    CHECK_EQ(bench.monitor.state(), State::Error);
}

// Not on the unit: for a board whose monitor resets the microcontroller.
TEST(reset_output) {
    Bench bench;
    bench.seed();
    CHECK_EQ(bench.monitor.reset_due(), kNever);
    bench.monitor.set_reset_after(0.1);
    CHECK_EQ(bench.monitor.reset_due(), bench.now + bench.ticks(100));
    bench.monitor.on_reset_pulse();
    bench.monitor.on_mcu_reset();
    CHECK_EQ(bench.monitor.resets(), 1u);
    CHECK_EQ(bench.monitor.reset_due(), kNever);
    bench.seed();
    CHECK(bench.monitor.reset_due() != kNever);
    bench.monitor.on_mcu_reset();  // of another cause
    CHECK_EQ(bench.monitor.reset_due(), kNever);
    bench.seed();
    bench.monitor.power_reset();
    CHECK_EQ(bench.monitor.reset_due(), kNever);
}

TEST(line_faults) {
    Bench bench;
    bench.seed();
    bench.monitor.set_line_faults(1, false, 1.0);
    bench.feed();
    CHECK_EQ(bench.monitor.state(), State::Reset);
    bench.monitor.set_line_faults(0, false, 1.0);

    bench.seed();
    bench.monitor.set_line_faults(0, false, 2.0);
    bench.wait_ms(5.2);
    CHECK(bench.monitor.enabled(bench.now));
    bench.wait_ms(0.1);
    CHECK(!bench.monitor.enabled(bench.now));
    bench.monitor.set_line_faults(0, false, 1.0);

    // the select open: no reply, and the error comes outside a select
    bench.seed();
    bench.monitor.set_line_faults(0, true, 1.0);
    CHECK_EQ(bench.feed(), 0u);
    CHECK_EQ(bench.status(), uint32_t(SafetyMonitor::kStatusError));
}

TEST(fault_points) {
    common::FaultList faults;
    Bench bench({.list = &faults, .prefix = "board.monitor"});
    const auto attach = [&faults](const char* path, common::EffectKind kind, double value, double from) {
        common::FaultRecord record{.path = path, .effect = {}, .activation = {}};
        record.effect.kind = kind;
        record.effect.value = value;
        record.effect.mask = 0x40;
        record.activation.from = from;
        record.activation.until = from + 1;
        faults.attach(record);
    };
    attach("board.monitor.challenge", common::EffectKind::Flip, 0, 1);
    attach("board.monitor.select", common::EffectKind::Open, 0, 3);
    attach("board.monitor.clock", common::EffectKind::Stuck, 2, 5);
    bool refused = false;
    try {
        attach("board.monitor.select", common::EffectKind::Stuck, 0, 3);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    CHECK(refused);

    bench.seed();
    faults.tick(1, common::FaultPhase::Inputs);
    bench.feed();
    CHECK_EQ(bench.monitor.counts().wrong, 1u);
    faults.tick(3, common::FaultPhase::Inputs);
    CHECK_EQ(bench.send(0x05), 0u);
    faults.tick(4, common::FaultPhase::Inputs);
    bench.seed();
    const int changes = bench.output_changes;
    faults.tick(5, common::FaultPhase::Inputs);
    faults.tick(5.1, common::FaultPhase::Inputs);
    CHECK_EQ(bench.monitor.clock_scale(), 2.0);
    CHECK_EQ(bench.output_changes, changes + 1);  // the timeout moved, once
}

TEST(clock_ratio_has_to_be_positive) {
    SafetyMonitor monitor;
    for (const double ratio : {0.0, -1.0, std::nan(""), std::numeric_limits<double>::infinity()}) {
        bool refused = false;
        try {
            monitor.set_line_faults(0, false, ratio);
        } catch (const std::runtime_error&) {
            refused = true;
        }
        CHECK(refused);
    }
    monitor.set_line_faults(0, false, 0.5);
    CHECK_EQ(monitor.clock_scale(), 0.5);
}

TEST(without_a_clock_nothing_is_judged) {
    SafetyMonitor monitor;
    monitor.begin();
    CHECK_EQ(monitor.xfer(0x00, 8), 0xC0u);
    monitor.xfer(0x05, 8);
    monitor.end();
    monitor.err_line(true);
    CHECK_EQ(monitor.state(), State::Error);
    CHECK_EQ(monitor.read_status(), uint32_t(SafetyMonitor::kStatusError));
}

// Everything that decides what comes next is in a snapshot: two monitors, one restored, go on alike.
TEST(snapshot) {
    Bench bench;
    bench.late_reset = true;
    bench.seed();
    bench.monitor.release_drivers();
    bench.monitor.set_reset_after(0.1);
    bench.monitor.on_reset_pulse();
    bench.send(0x00);  // a delayed reset is pending

    Bench copy;
    copy.late_reset = true;
    copy.now = bench.now;
    reload(bench.monitor, copy.monitor);
    CHECK_EQ(copy.monitor.enable_ends(), bench.monitor.enable_ends());
    CHECK(copy.monitor.drivers_released());
    CHECK_EQ(copy.monitor.resets(), 1u);
    CHECK_EQ(copy.monitor.counts().wrong, 1u);

    // in the middle of a select, after the error's edge
    bench.seed();
    bench.wait_ms(10);
    bench.monitor.begin();
    bench.monitor.xfer(0x00, 8);
    bench.monitor.err_line(true);
    bench.monitor.xfer(bench.sequence.next(), 8);
    reload(bench.monitor, copy.monitor);
    copy.now = bench.now;
    copy.monitor.end();
    CHECK_EQ(copy.monitor.state(), State::Run);
    copy.monitor.err_line(true);  // the line is high already
    CHECK_EQ(copy.monitor.state(), State::Run);
    bench.monitor.end();
    bench.monitor.err_line(false);

    // between two challenges: the register, and the reset output that is armed
    reload(bench.monitor, copy.monitor);
    copy.monitor.set_reset_after(0.1);
    CHECK_EQ(copy.monitor.reset_due(), bench.monitor.reset_due());
    CHECK(copy.monitor.reset_due() != kNever);
    copy.sequence = bench.sequence;
    copy.feed();
    CHECK_EQ(copy.monitor.counts().good, bench.monitor.counts().good + 1);

    // the line faults, and the drivers held by an over-voltage that is over
    bench.monitor.hold_in_reset(true);
    bench.monitor.hold_in_reset(false);
    reload(bench.monitor, copy.monitor);
    copy.seed();
    copy.monitor.release_drivers();
    CHECK(!copy.monitor.drivers_released());
    bench.monitor.set_line_faults(1, false, 0.5);
    reload(bench.monitor, copy.monitor);
    CHECK_EQ(copy.monitor.clock_scale(), 0.5);
    copy.send(0x04);  // 0x05 to the chip
    CHECK_EQ(copy.monitor.state(), State::SeedStarted);
    bench.monitor.set_line_faults(0, true, 1.0);
    reload(bench.monitor, copy.monitor);
    CHECK_EQ(copy.send(0x05), 0u);
}
