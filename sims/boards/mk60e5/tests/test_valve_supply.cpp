// The valve rail behind its relay, its ADC channel, and the command port of the relay's driver. The readings compared
// with are a unit's (November 2026).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>

#include "mctest/test.h"
#include "mk60e5/board/relay_port.h"
#include "mk60e5/board/valve_supply.h"
#include "valve_bench.h"

using namespace sim;
using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

constexpr uint64_t kHz = 80'000'000;
constexpr uint64_t kMicrosecond = kHz / 1'000'000;
constexpr uint64_t kMillisecond = kHz / 1000;
// A unit's runs at one voltage differ from each other by about this much.
constexpr int kCountsTolerance = 10;

struct Bench {
    ValveSupply supply;
    uint64_t now = 0;

    void run_to(uint64_t to, bool test_supply = false, double load = 0) {
        supply.advance_adc(now, to, kHz, test_supply, load);
        supply.advance(double(to - now) / double(kHz), test_supply, load);
        now = to;
    }
    void run(double ms, bool test_supply = false, double load = 0) {
        run_to(now + uint64_t(std::llround(ms * double(kMillisecond))), test_supply, load);
    }
    void contact(bool closed) {
        supply.drive(closed, now, kHz);
        run(1);
        supply.settle_contact(now);
        CHECK_EQ(supply.closed(), closed);
    }
    int adc() const {
        return int(supply.adc());
    }
};

bool near(int value, int expected, int within) {
    return std::abs(value - expected) <= within;
}

}  // namespace

TEST(rail_follows_the_relay_and_the_test_supply) {
    Bench bench;
    bench.contact(true);
    bench.run(1);
    CHECK_EQ(bench.adc(), 1023);
    CHECK_EQ(bench.supply.rail_volts(), kNominalBatteryVolts);
    CHECK(!bench.supply.low());

    // open and without a load: under 300 counts within 14 ms
    bench.contact(false);
    double ms = 1;
    for (; bench.adc() >= 300 && ms < 100; ms += 0.1) {
        bench.run(0.1);
    }
    CHECK(ms < 14);

    bench.run(200);
    CHECK(bench.supply.low());
    bench.run(9, true);
    CHECK(bench.adc() >= 300);
    CHECK(!bench.supply.low());
    bench.run(2, true, 1 / 4.5);  // one valve
    CHECK(bench.adc() <= 152);
    CHECK(bench.supply.low());
    bench.run(1, true);
    CHECK(bench.supply.low());
    bench.run(8, true);
    CHECK(!bench.supply.low());
    CHECK(bench.adc() >= 300);
}

TEST(contact_follows_the_coil) {
    ValveSupply supply;
    supply.drive(true, 1000, 1'000'000);
    CHECK_EQ(supply.contact_moves_at(), 1500u);
    supply.settle_contact(1499);
    CHECK(!supply.closed());
    supply.drive(false, 1499, 1'000'000);  // before it moved
    CHECK_EQ(supply.contact_moves_at(), kNever);
    supply.drive(true, 2000, 1'000'000);
    supply.settle_contact(2500);
    CHECK(supply.closed());
    supply.drive(false, 3000, 1'000'000);
    CHECK_EQ(supply.contact_moves_at(), 3200u);
    supply.settle_contact(3200);
    CHECK(!supply.closed());

    supply.fault = RelayFault::StuckClosed;
    CHECK(supply.closed());
    supply.fault = RelayFault::StuckOpen;
    supply.drive(true, 4000, 1'000'000);
    supply.settle_contact(5000);
    CHECK(!supply.closed());
}

// At 9 V, where no conversion reaches the full scale: the test supply's rise and fall, conversion by conversion.
TEST(adc_converts_the_test_supply_like_a_unit) {
    Bench bench;
    bench.supply.battery_volts = 8.997;
    const uint64_t period = uint64_t(std::llround(kRailAdcConversionSeconds * double(kHz)));
    bench.run(10);
    CHECK_EQ(bench.adc(), 3);

    // switched on 47 us before a conversion, as the unit's was
    const uint64_t on_at = (bench.now / period + 10) * period - 47 * kMicrosecond;
    bench.run_to(on_at);
    constexpr int kRise[] = {5, 180, 324, 435, 527, 594, 648, 692, 725, 753, 775, 792, 806, 818};
    for (size_t k = 0; k < std::size(kRise); k++) {
        const uint64_t conversion = on_at + 47 * kMicrosecond + k * period;
        bench.run_to(conversion, true);
        const int converted = bench.adc();
        CHECK(near(converted, kRise[k], kCountsTolerance));
        bench.run_to(conversion + period - 1, true);
        CHECK_EQ(bench.adc(), converted);
    }
    bench.run_to(on_at + 25 * kMillisecond, true);
    CHECK(near(bench.adc(), 868, 2));

    const uint64_t first = (bench.now / period + 1) * period;
    bench.run_to(first - 45 * kMicrosecond, true);
    constexpr int kFall[] = {868, 833, 744, 633, 511, 411, 330, 264, 215, 173, 140, 114, 91, 73};
    for (size_t k = 0; k < std::size(kFall); k++) {
        bench.run_to(first + k * period);
        // the fit is worst where the fall begins
        CHECK(near(bench.adc(), kFall[k], k >= 1 && k <= 3 ? 2 * kCountsTolerance : kCountsTolerance));
    }
    bench.run(6);
    CHECK(near(bench.adc(), 3, 1));
}

TEST(adc_on_the_closed_relay_and_its_period) {
    Bench bench;
    bench.contact(true);
    bench.supply.battery_volts = 9.996;
    bench.run(1);
    CHECK(near(bench.adc(), 1000, 2));
    bench.supply.battery_volts = 11;
    bench.run(1);
    CHECK_EQ(bench.adc(), 1023);

    for (const double seconds : {kRailAdcConversionSeconds, kRailAdcConfiguredConversionSeconds}) {
        Bench rising;
        rising.supply.adc_conversion_seconds = seconds;
        const auto next_change = [&rising] {
            const int before = rising.adc();
            while (rising.adc() == before) {
                rising.run_to(rising.now + 1, true);
            }
            return rising.now;
        };
        next_change();
        const uint64_t conversion = next_change();
        CHECK_EQ(next_change() - conversion, uint64_t(std::llround(seconds * double(kHz))));
    }
}

TEST(adc_does_not_depend_on_who_looks) {
    Bench coarse;
    Bench fine;
    for (uint64_t t = 0; t < 40'000'000; t += 1'000'000) {
        const bool test_supply = (t / 1'000'000) % 2 == 1;
        coarse.run_to(t + 1'000'000, test_supply);
        while (fine.now < t + 1'000'000) {
            fine.run_to(std::min(fine.now + 7'919, t + 1'000'000), test_supply);
        }
        CHECK_EQ(coarse.adc(), fine.adc());
    }
}

// The coils see the mean of the rail over a piece.
TEST(mean_of_the_rail) {
    for (const double load : {0.0, 0.01}) {
        ValveSupply whole;
        ValveSupply pieces;
        whole.advance(0.05, true, 0);
        pieces.advance(0.05, true, 0);
        for (const bool test_supply : {false, true}) {
            const double mean = whole.advance(0.002, test_supply, load);
            double sum = 0;
            for (int i = 0; i < 20000; i++) {
                const double before = pieces.rail_volts();
                pieces.advance(1e-7, test_supply, load);
                sum += (before + pieces.rail_volts()) / 2;
            }
            CHECK(std::abs(mean - sum / 20000) < 1e-5);
            CHECK(std::abs(whole.rail_volts() - pieces.rail_volts()) < 1e-9);
        }
    }
    // at rest: the test supply against the bleed and the load
    ValveSupply supply;
    supply.advance(1, true, 0.001);
    CHECK(std::abs(supply.rail_volts() - 13.5 / 1200 / (1.0 / 1200 + 1.0 / 4700 + 0.001)) < 1e-9);
}

// A coil divides the test supply's level, and without it discharges the node faster. Where the node and its drive decay
// alike the closed form is another one.
TEST(adc_under_a_load) {
    Bench loaded;
    loaded.run(20, true, 1.0 / 1200);
    CHECK(near(loaded.adc(), 3 + int(std::lround((13.5 * 96.7 - 3) / 2)), 1));

    const double load_alike = (kRailAdcTauBleedSeconds / kRailAdcTestFallSeconds - 1) / kRailBleedOhms;
    const auto falling = [](double load) {
        Bench bench;
        bench.supply.battery_volts = 9;
        bench.run(20, true);
        bench.run(0.35, false, load);
        return bench.adc();
    };
    CHECK(near(falling(load_alike), falling(load_alike * 1.0001), 1));
    CHECK(falling(load_alike) < falling(0));
    CHECK(falling(load_alike) > falling(load_alike * 10));
    CHECK(falling(load_alike) > 50);
}

TEST(conversions_keep_their_phase_when_the_clock_jumps) {
    const uint64_t period = uint64_t(std::llround(kRailAdcConversionSeconds * double(kHz)));
    Bench bench;
    bench.now = 1000 * period + period / 2;
    bench.supply.start_conversions(0);
    bench.contact(true);
    bench.run(1);
    bench.supply.battery_volts = 5;
    bench.run_to((bench.now / period + 1) * period - 1);
    CHECK_EQ(bench.adc(), 1023);
    bench.run_to(bench.now + 1);
    CHECK_EQ(bench.adc(), 500);
}

TEST(supply_snapshot) {
    Bench original;
    original.supply.drive(true, 0, kHz);
    original.run(0.3, true);
    Bench restored;
    reload(original.supply, restored.supply);
    restored.now = original.now;
    for (Bench* bench : {&original, &restored}) {
        bench->run(0.4, true);
        bench->supply.settle_contact(bench->now);
    }
    CHECK(restored.supply.closed());
    CHECK_EQ(restored.supply.rail_volts(), original.supply.rail_volts());
    CHECK_EQ(restored.adc(), original.adc());
}

// ---------------------------------------------------------------------- the relay driver's port

TEST(port_takes_four_bits_lowest_first) {
    RelayDriverPort port;
    for (unsigned command = 0; command < 16; command++) {
        for (unsigned bit = 0; bit < 3; bit++) {
            CHECK(!port.shift_in((command >> bit & 1) != 0).has_value());
        }
        CHECK(port.shift_in((command >> 3 & 1) != 0) == uint8_t(command));
    }
}

TEST(only_a_release_opens_the_driver) {
    for (unsigned command = 0; command < 16; command++) {
        RelayDriverPort port;
        port.take(uint8_t(command));
        port.clock = true;
        CHECK_EQ(port.open(), command == RelayDriverPort::kReleaseCommand);  // it follows the clock
        port.clock = false;
        CHECK(!port.open());
        CHECK(port.shut);
    }
    // whatever completes it
    for (unsigned command = 0; command < 16; command++) {
        RelayDriverPort port;
        port.take(RelayDriverPort::kReleaseCommand);
        port.take(uint8_t(command));
        CHECK_EQ(port.open(), command != RelayDriverPort::kShutCommand && command != RelayDriverPort::kReleaseCommand);
    }
}

TEST(what_shuts_an_open_driver) {
    for (unsigned command = 0; command < 16; command++) {
        RelayDriverPort port;
        port.take(RelayDriverPort::kReleaseCommand);
        port.take(0);
        CHECK(port.open());
        port.take(uint8_t(command));
        CHECK_EQ(port.open(), command != 0x0 && command != 0x9 && command != 0xD);
    }
}
