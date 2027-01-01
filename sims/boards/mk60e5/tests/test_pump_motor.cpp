// The pump motor and its stage: current, speed, terminal, heat, and its faults.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include "mctest/test.h"
#include "mk60e5/board/pump_motor.h"
#include "valve_bench.h"

using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

constexpr double kAmbientC = 25;
constexpr double kVolts = kNominalBatteryVolts;
constexpr double kLockedAmps = kVolts / (kPumpMotorOhms + kPumpSupplyOhms);     // 37 A
constexpr double kShortedAmps = kVolts / (kPumpShortedOhms + kPumpSupplyOhms);  // 173 A

// The loads alone; the clock has whole microseconds.
struct Bench : HandClock {
    Valves valves;

    Bench() {
        hz = 1'000'000;
        valves.connect_clock(clock());
    }
    void drive(bool on) {
        valves.set_output_control({.relay_request = false, .pump_drive = on, .test_supply = false, .pump_enable = on});
    }
    // With a look at the motor every `every` ticks.
    void run(uint64_t duration, uint64_t every) {
        for (uint64_t t = 0; t < duration; t += every) {
            now += every;
            valves.advance_pump();
        }
    }
};

bool near(double value, double expected, double within = 1e-9) {
    return std::abs(value - expected) < within;
}

}  // namespace

TEST(draws_its_locked_rotor_current_and_spins_up) {
    Bench bench;
    bench.drive(true);
    double amps = bench.valves.pump_amps();
    CHECK(near(amps, kLockedAmps));
    CHECK(near(kLockedAmps, 37, 0.5));
    for (int ms = 10; ms <= 150; ms += 10) {
        bench.run(10'000, 1000);
        const double speed = 1 - std::exp(-ms * 1e-3 / kPumpSpinUpSeconds);
        CHECK(near(bench.valves.pump_speed(), speed));
        CHECK(near(bench.valves.pump_amps(), kLockedAmps * (1 - speed), 1e-6));
        CHECK(bench.valves.pump_amps() < amps);
        amps = bench.valves.pump_amps();
    }
    const double running = bench.valves.pump_speed();
    bench.drive(false);
    bench.run(300'000, 1000);
    CHECK(near(bench.valves.pump_speed(), running * std::exp(-1.0)));
    CHECK_EQ(bench.valves.pump_amps(), 0.0);
}

TEST(speed_does_not_depend_on_who_looks) {
    const double up = 1 - std::exp(-3.0);
    for (const uint64_t every : {150'000u, 10'000u, 1'000u, 100u}) {
        Bench bench;
        bench.drive(true);
        bench.run(150'000, every);
        CHECK(near(bench.valves.pump_speed(), up));
        bench.drive(false);
        bench.run(300'000, every);
        CHECK(near(bench.valves.pump_speed(), up * std::exp(-1.0)));
    }
}

TEST(faults) {
    Bench stalled;
    stalled.drive(true);
    stalled.run(50'000, 1000);
    CHECK(stalled.valves.pump_speed() > 0.5);
    stalled.valves.set_pump_fault(PumpFault::Stall);
    CHECK_EQ(stalled.valves.pump_speed(), 0.0);
    stalled.run(200'000, 1000);
    CHECK_EQ(stalled.valves.pump_speed(), 0.0);
    CHECK(near(stalled.valves.pump_amps(), kLockedAmps));
    CHECK(!stalled.valves.pump_open_load());

    Bench shorted;
    shorted.valves.set_pump_fault(PumpFault::Short);
    shorted.drive(true);
    shorted.run(10'000, 1000);
    CHECK(near(shorted.valves.pump_amps(), kShortedAmps));
    CHECK(!shorted.valves.pump_open_load());

    Bench welded;
    welded.valves.set_pump_fault(PumpFault::RunOn);
    welded.run(150'000, 1000);
    CHECK(welded.valves.pump_driven());
    CHECK(welded.valves.pump_speed() > 0.9);

    Bench open;
    open.valves.set_pump_fault(PumpFault::Open);
    open.drive(true);
    open.run(150'000, 1000);
    CHECK_EQ(open.valves.pump_speed(), 0.0);
    CHECK_EQ(open.valves.pump_amps(), 0.0);
    CHECK(open.valves.pump_open_load());
}

// One step over the spin-up takes the energy of all of it, not of the current at its end.
TEST(stage_heats_by_the_mean_square) {
    Bench bench;
    bench.valves.start_thermal(kAmbientC);
    bench.drive(true);
    bench.now += 10'000;
    bench.valves.thermal_step(0.01);
    const double mean_square =
        kLockedAmps * kLockedAmps * kPumpSpinUpSeconds / 0.02 * (1 - std::exp(-0.02 / kPumpSpinUpSeconds));
    const double final_c = kAmbientC + mean_square * kPumpStageOnOhms * kPumpStageNode.kelvin_per_watt;
    CHECK(near(bench.valves.pump_stage_temp_c(), final_c + (kAmbientC - final_c) * std::exp(-0.01 / 15)));
}

// A shorted motor trips the stage after about a second, if the temperatures are modelled at all. A locked rotor, with a
// rise of 101 K, never does.
TEST(only_a_shorted_motor_trips_the_stage) {
    const auto tripped_after = [](PumpFault fault, bool thermal, int ms) {
        Bench bench;
        if (thermal) {
            bench.valves.start_thermal(kAmbientC);
        }
        bench.valves.set_pump_fault(fault);
        bench.drive(true);
        for (int i = 0; i < ms; i++) {
            bench.run(1000, 1000);
            bench.valves.thermal_step(1e-3);
        }
        CHECK_EQ(bench.valves.pump_driven(), !bench.valves.pump_stage_shutdown());
        return bench.valves.pump_stage_shutdown();
    };
    const double rise = kShortedAmps * kShortedAmps * kPumpStageOnOhms * kPumpStageNode.kelvin_per_watt;
    const int trip_ms = int(1000 * 15 * std::log(rise / (rise - 150)));
    CHECK(near(trip_ms, 1000, 100));
    CHECK(!tripped_after(PumpFault::Short, true, trip_ms - 10));
    CHECK(tripped_after(PumpFault::Short, true, trip_ms + 10));
    CHECK(!tripped_after(PumpFault::Short, false, 20'000));
    CHECK(!tripped_after(PumpFault::Stall, true, 60'000));
}

// Looked at once, long after the monitor's timeout: up until then, and down after it.
TEST(monitors_timeout_ends_the_drive) {
    BoardBench bench;
    bench.seed();
    bench.valves.advance_pump();
    const uint64_t from = bench.now;
    bench.valves.set_output_control(
        {.relay_request = false, .pump_drive = true, .test_supply = false, .pump_enable = true});
    const uint64_t ends = bench.monitor.enable_ends() + 1;
    bench.wait_ms(50);
    CHECK(bench.now > ends);
    const double hz = double(bench.hz);
    const double up = 1 - std::exp(-double(ends - from) / hz / kPumpSpinUpSeconds);
    const double expected = up * std::exp(-double(bench.now - ends) / hz / kPumpSpinDownSeconds);
    CHECK(near(bench.valves.advance_pump(), expected, 1e-12));
}

TEST(drive_needs_both_its_bits_and_the_terminal_follows) {
    BoardBench bench;
    bench.seed();
    const auto terminal = [&] { return bench.read(asic_reg::kPumpMotorAdc); };
    CHECK(terminal() <= 8);
    bench.control(kPumpDriveOnly);
    bench.feed_to(2);
    CHECK(!bench.valves.pump_driven());
    CHECK_EQ(bench.stage(), 0x044u);
    CHECK(terminal() <= 8);
    bench.control(kPumpEnableOnly);
    bench.feed_to(4);
    CHECK(!bench.valves.pump_driven());
    CHECK_EQ(bench.stage(), 0x0C0u);
    CHECK(terminal() <= 8);

    bench.control(kPumpOn);
    bench.feed_to(6);
    CHECK(bench.valves.pump_driven());
    CHECK_EQ(bench.stage(), 0x080u);
    CHECK(terminal() < 891);  // spinning up, with a drop on the unit's path
    bench.feed_to(406);
    const uint32_t driven = terminal();
    CHECK(driven >= 891 && driven <= 898);

    bench.control(0);
    bench.feed_to(412);
    CHECK(terminal() < driven);
    CHECK(near(terminal(), 736 * bench.valves.pump_speed(), 3.0));  // the back-EMF

    bench.valves.set_pump_fault(PumpFault::Stall);
    bench.control(kPumpOn);
    bench.feed_to(600);
    CHECK(terminal() >= 512 && terminal() <= 785);
}

// A locked rotor's terminal, 0.87 of the battery, through the filter, however often it is read.
TEST(terminal_is_filtered) {
    constexpr double kLocked = 13.5 * 0.32 / 0.368 * 66.5;
    for (const bool polled : {false, true}) {
        BoardBench bench;
        bench.seed();
        const auto terminal = [&] { return double(bench.read(asic_reg::kPumpMotorAdc)); };
        const auto to = [&](double from_ms, double to_ms) {
            for (double ms = from_ms; polled && ms < to_ms; ms += 0.02) {
                bench.feed_to(ms);
                terminal();
            }
            bench.feed_to(to_ms);
        };
        bench.valves.set_pump_fault(PumpFault::Stall);
        bench.feed_to(20);
        bench.control(kPumpOn);
        to(20.02, 20.74);
        CHECK(near(terminal(), kLocked * (1 - std::exp(-1.0)), 15));
        to(20.76, 26);
        CHECK(near(terminal(), kLocked, 2));
        bench.control(kPumpEnableOnly);
        to(26.02, 26.74);
        CHECK(near(terminal(), kLocked * std::exp(-1.0), 15));
    }
}

// Against small Euler steps: the terminal, and the filter behind it.
TEST(filter_matches_a_quadrature) {
    PumpMotor motor;
    double filtered = 0;
    for (const auto& [driven, seconds] : {std::pair{true, 0.03}, std::pair{false, 0.05}, std::pair{true, 0.002}}) {
        PumpMotor fine;
        fine.restore(motor.state());
        constexpr double kStep = 1e-7;
        for (int i = 0, steps = int(std::lround(seconds / kStep)); i < steps; i++) {
            fine.advance(driven, kVolts, kStep);
            filtered += (fine.terminal_volts(driven, kVolts) - filtered) * kStep / kPumpFilterSeconds;
        }
        motor.advance(driven, kVolts, seconds);
        CHECK(near(motor.filtered_volts(), filtered, 2e-3));
        CHECK(near(motor.speed(), fine.speed(), 1e-9));
    }
    CHECK(near(motor.terminal_volts(false, kVolts), kPumpFullSpeedVolts * motor.speed()));
    CHECK(near(motor.terminal_volts(true, kVolts), kVolts - motor.amps(true, kVolts) * kPumpSupplyOhms));
    CHECK_EQ(motor.terminal_volts(true, -1), 0.0);

    motor.take_rms_amps(0);
    CHECK_EQ(motor.take_rms_amps(12), 12.0);  // no time has passed
}
