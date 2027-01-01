// What the ASIC and the safety monitor do to each other: the status word, the replies' configuration, the hold of the
// valve drivers, the CAN transceivers, the over-voltage. All of it as a unit does it (November 2026).
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "mctest/test.h"
#include "valve_bench.h"

using namespace sim::mk60e5;
using namespace sim::mk60e5::test;
using State = SafetyMonitor::State;

namespace {

constexpr uint32_t kError = 0x3E0;
constexpr uint32_t kReset = 0x360;  // and while seeding
constexpr uint32_t kRunningHeld = 0x124;
constexpr uint32_t kRunning = 0x024;  // the drivers are released

constexpr uint32_t kFoundRunning = 0x4080;
constexpr uint32_t kFoundRunningReleased = 0x0080;
constexpr uint32_t kFoundReset = 0xC000;
constexpr uint32_t kOverVoltageReply = 0xC800;

constexpr uint32_t kCanOn = 0x040;     // in 0x248
constexpr uint32_t kCanError = 0x080;  // the monitor's

struct Bench : BoardBench {
    Bench() {
        release_stage();
        configure_replies();
    }
    void configure_replies() {
        write(asic_reg::kMonitorReplies, asic_reg::kMonitorRepliesConfigured);
    }
    void configure_reset_delay() {
        write(asic_reg::kMonitorResetDelay, asic_reg::kMonitorResetDelayConfigured);
    }
    void can_on() {
        write(asic_reg::kCanEnable, asic_reg::kCanEnableBits);
    }
    uint32_t can() {
        return read(asic_reg::kCanEnable);
    }
    bool transceivers() {
        return asic.can_transceivers().level();
    }
    uint32_t over_voltage_bit() {
        return read(asic_reg::kSupplyStatus) & asic_reg::kOverVoltage;
    }
    // Requests the relay as the unit's runs did: with bit 5, then without.
    void request_relay() {
        control(kPumpEnableOnly | kRearm | kRelayRequest);
        control(kPumpEnableOnly | kRelayRequest);
    }
};

}  // namespace

TEST(status_word) {
    Bench bench;
    CHECK_EQ(bench.status(), kError);
    bench.send(SafetyMonitor::kSeedA);
    CHECK_EQ(bench.status(), kReset);
    bench.send(SafetyMonitor::kSeedB);
    CHECK_EQ(bench.status(), kReset);
    bench.sequence = {};
    bench.feed();
    CHECK_EQ(bench.status(), kRunningHeld);

    bench.control(kRelayRequest);
    bench.feed();
    CHECK_EQ(bench.status(), kRunning);
    bench.control(0);
    bench.feed();
    CHECK_EQ(bench.status(), kRunning);  // released for good
    bench.send(0);
    CHECK_EQ(bench.status(), kReset);
    bench.seed();
    bench.feed(10, false);
    CHECK_EQ(bench.status(), kError);
}

// In the first reply, until register 0x2D0 was written 0x001.
TEST(replies_are_configured_by_0x2d0) {
    BoardBench bench;
    CHECK_EQ(bench.send(SafetyMonitor::kSeedA), 0xD410u);
    CHECK_EQ(bench.send(SafetyMonitor::kSeedB), 0xD400u);
    CHECK_EQ(bench.feed(), 0xD400u);
    CHECK_EQ(bench.feed(), 0x5480u);
    bench.write(asic_reg::kAdcPeriod, asic_reg::kAdcPeriodConfigured);
    bench.write(asic_reg::kMonitorResetDelay, asic_reg::kMonitorResetDelayConfigured);
    CHECK_EQ(bench.feed(), 0x5480u);
    bench.write(asic_reg::kMonitorReplies, asic_reg::kMonitorRepliesConfigured);
    CHECK_EQ(bench.feed(), kFoundRunning);
    bench.asic.power_reset();
    bench.seed();
    CHECK_EQ(bench.feed(), 0x5480u);
}

// 5.25 ms, after a wrong byte and after a timeout, once register 0x2C8 was written 0x010.
TEST(reset_is_delayed_by_0x2c8) {
    for (const bool delayed : {false, true}) {
        Bench bench;
        if (delayed) {
            bench.configure_reset_delay();
        }
        const double delay = delayed ? 5.25 : 0;
        bench.seed();
        bench.feed();
        bench.send(0);
        if (delayed) {
            CHECK_EQ(bench.status(), kRunningHeld);
            bench.wait_ms(5.15);
            CHECK_EQ(bench.status(), kRunningHeld);
            bench.wait_ms(0.2);
        }
        CHECK_EQ(bench.status(), kReset);

        bench.seed();
        bench.wait_ms(10.4 + delay);
        CHECK_EQ(bench.status(), kRunningHeld);
        bench.wait_ms(0.2);
        CHECK_EQ(bench.status(), kReset);

        bench.seed();  // too early: at once
        bench.feed(4);
        CHECK_EQ(bench.status(), kReset);
    }
}

// ---------------------------------------------------------------------- the valve drivers' hold

// By the relay as it closes, or the test supply once it is on; not by a request alone, nor by the pump.
TEST(supply_path_releases_the_drivers) {
    Bench bench;
    bench.control(kRelayRequest);  // the monitor does not run: nothing closes
    bench.control(0);
    bench.seed();
    CHECK_EQ(bench.status(), kRunningHeld);
    CHECK_EQ(bench.feed(), kFoundRunning);
    bench.control(kRelayRequest);
    CHECK_EQ(bench.status(), kRunningHeld);
    bench.wait_ms(1);
    CHECK_EQ(bench.status(), kRunning);
    CHECK_EQ(bench.feed(9), kFoundRunningReleased);
    bench.control(0);
    CHECK_EQ(bench.feed(), kFoundRunningReleased);

    // through a reset of the monitor
    bench.wait_ms(11);
    CHECK_EQ(bench.status(), kReset);
    bench.seed();
    CHECK_EQ(bench.status(), kRunning);
    bench.send(0);
    CHECK_EQ(bench.status(), kReset);
    bench.seed();
    CHECK_EQ(bench.status(), kRunning);

    bench.power_cycle();
    bench.release_stage();
    bench.seed();
    CHECK_EQ(bench.status(), kRunningHeld);

    Bench tested;
    tested.seed();
    tested.control(kPumpDriveOnly);
    tested.wait_ms(1);
    CHECK_EQ(tested.status(), kRunningHeld);
    tested.control(kTestSupply);
    CHECK_EQ(tested.status(), kRunningHeld);
    tested.wait_ms(1);
    CHECK_EQ(tested.status(), kRunning);
    tested.control(0);
    CHECK_EQ(tested.status(), kRunning);
}

// ---------------------------------------------------------------------- the CAN transceivers

TEST(monitors_error_switches_the_transceivers_off) {
    Bench bench;
    CHECK(!bench.transceivers());
    bench.can_on();  // in the error of the power-on already
    CHECK(bench.transceivers());
    CHECK_EQ(bench.can(), kCanError | kCanOn);
    bench.seed();
    CHECK_EQ(bench.can(), kCanOn);

    bench.feed(10, false);
    CHECK(!bench.transceivers());
    CHECK_EQ(bench.can(), kCanError);
    bench.seed();  // does not bring them back
    CHECK_EQ(bench.can(), 0u);
    bench.can_on();
    CHECK_EQ(bench.can(), kCanOn);

    bench.wait_ms(5);
    bench.error_pulse();
    CHECK(!bench.transceivers());
    bench.can_on();
    CHECK_EQ(bench.can(), kCanError | kCanOn);

    // resets leave them on
    bench.seed();
    bench.send(0);
    bench.seed();
    bench.feed(4);
    bench.seed();
    bench.wait_ms(30);
    CHECK_EQ(bench.status(), kReset);
    CHECK(bench.transceivers());
    CHECK_EQ(bench.can(), kCanOn);

    // the error from reset
    bench.error_pulse();
    CHECK_EQ(bench.status(), kError);
    CHECK(!bench.transceivers());
    CHECK_EQ(bench.can(), kCanError);
    std::vector<uint8_t> saved;
    bench.asic.save(saved);
    bench.can_on();
    const uint8_t* in = saved.data();
    bench.asic.load(in);
    CHECK(!bench.transceivers());
}

TEST(reset_of_the_microcontroller_is_an_error) {
    for (const bool timed_out : {false, true}) {
        Bench bench;
        bench.can_on();
        bench.seed();
        if (timed_out) {
            bench.wait_ms(30);
        }
        bench.monitor.on_mcu_reset();
        CHECK(!bench.monitor.enabled(bench.now));
        CHECK_EQ(bench.status(), kError);
        CHECK_EQ(bench.can(), kCanError);
        bench.wait_ms(30);
        CHECK_EQ(bench.status(), kError);
        bench.seed();
    }
}

// ---------------------------------------------------------------------- the over-voltage

TEST(over_voltage_opens_the_relay_and_holds_the_monitor) {
    Bench bench;
    bench.seed();
    bench.request_relay();
    bench.feed();
    CHECK_EQ(bench.status(), kRunning);
    CHECK(bench.valves.relay_closed());
    CHECK_EQ(bench.stage() & 0x0C0, 0x0C0u);
    CHECK_EQ(bench.over_voltage_bit(), 0u);

    bench.wait_ms(3);
    bench.asic.on_battery(18);
    CHECK_EQ(bench.status(), kReset);
    bench.wait_ms(1);
    bench.status();
    CHECK(!bench.valves.relay_closed());
    CHECK_EQ(bench.stage() & 0x0C0, 0x040u);  // the output control was cleared
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);

    // while it lasts nothing helps
    bench.control(kPumpEnableOnly | kRelayRequest);
    for (const uint8_t challenge : std::initializer_list<uint8_t>{0x05, 0x81, 0x13}) {
        CHECK_EQ(bench.send(challenge), kOverVoltageReply);
    }
    CHECK_EQ(bench.status(), kReset);
    CHECK(!bench.valves.relay_closed());
    CHECK_EQ(bench.stage() & 0x0C0, 0x040u);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);

    // after it the first challenge reports it, and the read after that clears it
    bench.asic.on_battery(13.5);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);
    CHECK_EQ(bench.send(SafetyMonitor::kSeedA), kOverVoltageReply);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);
    CHECK_EQ(bench.over_voltage_bit(), 0u);
    CHECK_EQ(bench.send(SafetyMonitor::kSeedA), kFoundReset);

    // the drivers stay held until the next power cycle
    bench.seed();
    bench.request_relay();
    bench.feed();
    CHECK_EQ(bench.status(), kRunningHeld);
    CHECK(bench.valves.relay_closed());
    CHECK_EQ(bench.feed(), kFoundRunning);

    bench.asic.on_battery(18);
    reload(bench.asic, bench.asic);
    reload(bench.monitor, bench.monitor);
    CHECK_EQ(bench.send(SafetyMonitor::kSeedA), kOverVoltageReply);
    CHECK_EQ(bench.status(), kReset);
}

TEST(over_voltage_in_the_error_state) {
    Bench bench;
    bench.asic.on_battery(18);
    bench.wait_ms(1);
    CHECK_EQ(bench.status(), kError);
    bench.asic.on_battery(13.5);
    bench.wait_ms(1);
    CHECK_EQ(bench.status(), kError);
    CHECK_EQ(bench.send(SafetyMonitor::kSeedA), 0xC810u);
    bench.seed();
    CHECK_EQ(bench.status(), kRunningHeld);
    bench.request_relay();
    bench.feed();
    CHECK_EQ(bench.status(), kRunningHeld);
    CHECK(bench.valves.relay_closed());
}

// Only a challenge after the over-voltage reports it.
TEST(challenges_during_the_over_voltage_do_not_clear_it) {
    Bench bench;
    bench.seed();
    bench.asic.on_battery(18);
    bench.send(SafetyMonitor::kSeedA);
    bench.send(SafetyMonitor::kSeedB);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);
    bench.asic.on_battery(13.5);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);
    CHECK_EQ(bench.over_voltage_bit(), 0x080u);
    bench.send(SafetyMonitor::kSeedA);
    bench.over_voltage_bit();
    CHECK_EQ(bench.over_voltage_bit(), 0u);
}
