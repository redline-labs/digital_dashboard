// The temperatures of the coils, the driver die and the pump stage against the closed form of a first-order node.
#include <array>
#include <cmath>
#include <cstdint>

#include "mctest/test.h"
#include "mk60e5/board/thermal.h"
#include "valve_bench.h"

using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

constexpr double kAmbientC = 25;
using CoilAmps = std::array<double, SolenoidBank::kCount>;

constexpr double tau(const ThermalNode& node) {
    return node.kelvin_per_watt * node.joules_per_kelvin;
}

// The time from `from` to `level` on the way to `final`.
double time_to(double level, double from, double final, const ThermalNode& node) {
    return tau(node) * std::log((final - from) / (final - level));
}

struct Bench {
    SolenoidBank bank;
    Thermal thermal;

    explicit Bench(double ambient = kAmbientC) {
        thermal.start(ambient);
    }
    void heat(const CoilAmps& coils, double pump_amps, double seconds, double step) {
        for (int i = 0, steps = int(std::lround(seconds / step)); i < steps; i++) {
            thermal.step(step, coils, pump_amps, bank);
        }
    }
};

}  // namespace

// Whatever the step.
TEST(node_is_first_order) {
    const double rise = kDieQuiescentWatts * kDieNode.kelvin_per_watt;
    Bench one;
    Bench many;
    one.heat({}, 0, tau(kDieNode), tau(kDieNode));
    many.heat({}, 0, tau(kDieNode), 0.01);
    CHECK(std::abs(one.thermal.die_temp_c - (kAmbientC + rise * (1 - std::exp(-1.0)))) < 1e-9);
    CHECK(std::abs(many.thermal.die_temp_c - one.thermal.die_temp_c) < 1e-9);
    one.heat({}, 0, 20 * tau(kDieNode), tau(kDieNode));
    CHECK(std::abs(one.thermal.die_temp_c - (kAmbientC + rise)) < 1e-6);
}

// T = Ta + i^2 R20 (1 + a (T - 20)) Rth, solved for T.
TEST(coil_settles_where_its_copper_does) {
    for (const double ambient : {25.0, 125.0}) {
        Bench bench(ambient);
        CoilAmps coils{};
        coils[kFrontUsv] = 1.5;
        const double heating = 1.5 * 1.5 * kIsolationCoil.ohms * kCoilNode.kelvin_per_watt;
        const double expected =
            (ambient + heating * (1 - kCopperReferenceC * kCopperPerKelvin)) / (1 - heating * kCopperPerKelvin);
        bench.heat(coils, 0, 20 * tau(kCoilNode), 1);
        const double reached = bench.thermal.coil_temp_c[kFrontUsv];
        CHECK(std::abs(reached - expected) < 0.01);
        CHECK(std::abs(bench.bank.resistance_scale(kFrontUsv) - (1 + 0.0039 * (reached - 20))) < 1e-12);
        CHECK_EQ(bench.thermal.coil_temp_c[1], ambient);
        CHECK_EQ(bench.thermal.coil_peak_c, reached);
        CHECK(!bench.thermal.die_shutdown);
    }
}

TEST(die_shuts_down_with_a_hysteresis) {
    constexpr double kStep = 0.01;
    Bench bench;
    CoilAmps all_on;
    all_on.fill(2);
    const double hot = kAmbientC + (kDieQuiescentWatts + 12 * 2 * 2 * kDriverOnOhms) * kDieNode.kelvin_per_watt;
    const double cool = kAmbientC + kDieQuiescentWatts * kDieNode.kelvin_per_watt;
    bench.heat(all_on, 0, time_to(170, kAmbientC, hot, kDieNode) - kStep, kStep);
    CHECK(!bench.thermal.die_shutdown);
    bench.heat(all_on, 0, 2 * kStep, kStep);
    CHECK(bench.thermal.die_shutdown);

    const double tripped_c = bench.thermal.die_temp_c;
    bench.heat({}, 0, time_to(150, tripped_c, cool, kDieNode) - kStep, kStep);
    CHECK(bench.thermal.die_temp_c < 170);
    CHECK(bench.thermal.die_shutdown);
    bench.heat({}, 0, 2 * kStep, kStep);
    CHECK(!bench.thermal.die_shutdown);
    CHECK_EQ(bench.thermal.die_trips, 1u);
    CHECK_EQ(bench.thermal.die_peak_c, tripped_c);
}

TEST(pump_stage_shuts_down_with_a_hysteresis) {
    constexpr double kStep = 0.01;
    Bench bench;
    const double hot = kAmbientC + 100 * 100 * kPumpStageOnOhms * kPumpStageNode.kelvin_per_watt;
    bench.heat({}, 100, time_to(175, kAmbientC, hot, kPumpStageNode) - kStep, kStep);
    CHECK(!bench.thermal.stage_shutdown);
    bench.heat({}, 100, 2 * kStep, kStep);
    CHECK(bench.thermal.stage_shutdown);
    CHECK_EQ(bench.thermal.stage_trips, 1u);
    bench.heat({}, 0, time_to(155, bench.thermal.stage_temp_c, kAmbientC, kPumpStageNode) - kStep, kStep);
    CHECK(bench.thermal.stage_shutdown);
    bench.heat({}, 0, 2 * kStep, kStep);
    CHECK(!bench.thermal.stage_shutdown);
    CHECK(bench.thermal.stage_peak_c > 175);
}

TEST(everything_starts_at_the_ambient) {
    const Bench bench(-30);
    CHECK_EQ(bench.thermal.coil_temp_c[11], -30.0);
    CHECK_EQ(bench.thermal.die_temp_c, -30.0);
    CHECK_EQ(bench.thermal.stage_temp_c, -30.0);
}

TEST(not_started_it_stands_still) {
    Bench bench;
    bench.thermal = {};
    CoilAmps coils;
    coils.fill(2);
    bench.heat(coils, 100, 10, 0.1);
    CHECK_EQ(bench.thermal.die_temp_c, kAmbientC);
    CHECK_EQ(bench.thermal.coil_peak_c, 0.0);
    CHECK_EQ(bench.bank.resistance_scale(0), 1.0);
}

// A suction valve on for 0.7 ms of every millisecond: its current is back at 0 when the step is taken, and the heat is
// that of its square over the step.
TEST(pulsed_coil_heats_by_its_rms_current) {
    constexpr int kSteps = 4000;
    AsicBench bench;
    bench.close_relay();
    bench.valves.start_thermal(kAmbientC);

    SolenoidBank reference;
    Bench expected;
    SolenoidBank::Drives on{};
    on[kFrontHsv].enable = true;
    for (int step = 0; step < kSteps; step++) {
        bench.latch_valves({kFrontHsv});
        bench.wait_ms(0.7);
        bench.latch_valves({});
        bench.wait_ms(0.3);
        bench.valves.thermal_step(0.001);
        CHECK_EQ(bench.valves.coil_amps(kFrontHsv), 0.0);

        double squares = 0;
        for (int us = 0; us < 1000; us++) {
            reference.advance(1e-6, us < 700 ? on : SolenoidBank::Drives{}, bench.valves.rail_volts());
            squares += reference.amps(kFrontHsv) * reference.amps(kFrontHsv) * 1e-6;
        }
        CoilAmps rms{};
        rms[kFrontHsv] = std::sqrt(squares / 0.001);
        expected.thermal.step(0.001, rms, 0, expected.bank);
    }

    const double rise = expected.thermal.coil_temp_c[kFrontHsv] - kAmbientC;
    CHECK(rise > 0.02);
    CHECK(std::abs(bench.valves.coil_temp_c(kFrontHsv) - kAmbientC - rise) < 0.02 * rise);
    CHECK(std::abs(bench.valves.die_temp_c() - expected.thermal.die_temp_c) <
          0.02 * (expected.thermal.die_temp_c - kAmbientC));
}

// The die switches every valve driver off while it is too hot, and nothing else.
TEST(hot_die_takes_the_valves_off) {
    AsicBench bench;
    bench.close_relay();
    bench.valves.start_thermal(165);
    bench.latch.xfer(0xFFF, 16);
    for (int ms = 0; ms < 20000 && !bench.valves.die_shutdown(); ms++) {
        bench.wait_ms(1);
        bench.valves.thermal_step(0.001);
    }
    CHECK(bench.valves.die_shutdown());
    CHECK(bench.valves.coil_amps(kOutletFl) > 1);
    bench.wait_ms(5);
    bench.valves.integrate_to_now();
    CHECK_EQ(bench.valves.coil_amps(kOutletFl), 0.0);
    CHECK(bench.valves.relay_closed());
}
