// The test sequence on the second outputs of the pressure sensors, read through the ASIC.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "mctest/test.h"
#include "valve_bench.h"

using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

// The registers of the master cylinder's sensor and the wheels'.
constexpr std::array<uint32_t, PressureTest::kSensors> kOutputs = {0x0E0, 0x080, 0x070, 0x0D0, 0x0B8};

struct Bench : AsicBench {
    explicit Bench(uint16_t pressure = 0x155) {
        for (const uint32_t address : kOutputs) {
            asic.set_fixed_register(address >> 3, pressure);
        }
    }
    uint32_t read_at(double ms, size_t sensor = 0) {
        at_ms(ms);
        return read(kOutputs[sensor]);
    }
};

}  // namespace

TEST(phases) {
    Bench bench;
    constexpr std::pair<double, uint32_t> kReads[] = {{10, 1006}, {39, 1006},   {41, 21},     {69, 21},   {71, 617},
                                                      {109, 617}, {111, 0x155}, {150, 0x155}, {270, 1006}};
    for (const auto& [ms, level] : kReads) {
        CHECK_EQ(bench.read_at(ms), level);
    }

    PressureTest test = bench.asic.test_pulse();
    test.low_ms.fill(80);
    test.ref.fill(0x180);
    test.ref_alt = 0x220;
    bench.asic.set_test_pulse(test);
    CHECK_EQ(bench.read_at(90), 21u);
    CHECK_EQ(bench.read_at(120), 0x180u);
    CHECK_EQ(bench.read_at(260 + 120), 0x220u);
    CHECK_EQ(bench.read_at(2 * 260 + 120), 0x180u);
}

TEST(one_period_for_all) {
    PressureTest test = PressureTest::unit_sensors();
    test.set_period_ms(300);
    CHECK_EQ(test.start_fraction, 0.0);
    for (const uint32_t period_us : test.period_us) {
        CHECK_EQ(period_us, 300'000u);
    }
}

TEST(first_outputs_do_not_play_it) {
    Bench bench;
    bench.at_ms(10);
    CHECK_EQ(bench.read(0x078), 0x066u);
    CHECK_EQ(uint32_t(bench.asic.fixed_register(kOutputs[0] >> 3)), 0x155u);
}

TEST(it_starts_at_the_power_on) {
    Bench bench;
    CHECK_EQ(bench.read_at(1010), 0x155u);
    bench.at_ms(1000);
    bench.asic.power_on(bench.now);
    CHECK_EQ(bench.read_at(1010), 1006u);
    CHECK_EQ(bench.read_at(1041), 21u);
    CHECK_EQ(bench.read_at(1071), 617u);
    CHECK_EQ(bench.read_at(1111), 0x155u);
    CHECK_EQ(bench.read_at(1270), 1006u);
}

TEST(edges_are_exponential) {
    Bench bench(921);
    PressureTest test;
    test.set_period_ms(260);
    test.high_ms.fill(37.5);
    test.low_ms.fill(37.5);
    test.ref_ms.fill(37.7);
    test.edge_tau_ms = 2.4;
    bench.asic.set_test_pulse(test);
    const auto after_tau = [](double from, double to) {
        return uint32_t(std::lround(from + (to - from) * (1 - std::exp(-1.0))));
    };
    CHECK_EQ(bench.read_at(0), 921u);
    CHECK_EQ(bench.read_at(2.4), after_tau(921, 1006));
    CHECK_EQ(bench.read_at(37.4), 1006u);
    CHECK_EQ(bench.read_at(37.5 + 2.4), after_tau(1006, 21));
    CHECK_EQ(bench.read_at(74.9), 21u);
    CHECK_EQ(bench.read_at(75 + 2.4), after_tau(21, 617));
    CHECK_EQ(bench.read_at(112.6), 617u);
    CHECK_EQ(bench.read_at(112.7 + 2.4), after_tau(617, 921));
    CHECK_EQ(bench.read_at(150), 921u);
}

TEST(phases_are_exact_at_any_clock) {
    for (const uint64_t hz : {2'500'000u, 500'000u}) {
        Bench bench;
        bench.hz = hz;
        bench.now = 40 * hz / 1000 - 1;
        CHECK_EQ(bench.read(kOutputs[0]), 1006u);
        bench.now++;
        CHECK_EQ(bench.read(kOutputs[0]), 21u);
    }
}

// Each sensor has its own period: together at power-on, they drift apart.
TEST(unit_sensors) {
    Bench bench(920);
    bench.asic.set_test_pulse(PressureTest::unit_sensors());
    constexpr uint32_t kLow = 200;
    constexpr double kRunMs = 10500;
    constexpr std::array<std::pair<double, double>, 5> kPeriodMs = {
        {{263.54, 263.61}, {261.97, 262.06}, {264.75, 264.76}, {269.40, 269.47}, {265.51, 265.56}}};
    std::array<double, 5> first_low_ms{};
    for (size_t sensor = 0; sensor < kOutputs.size(); sensor++) {
        std::vector<double> lows;
        bool was_low = false;
        for (double ms = 0; ms < kRunMs; ms += 1) {
            const bool low = bench.read_at(ms, sensor) < kLow;
            if (low && !was_low) {
                lows.push_back(ms);
            }
            was_low = low;
        }
        CHECK(lows.size() >= 38);
        first_low_ms[sensor] = lows.front();
        // measured: the edge 207 to 213 ms after power-on; 4.1 ms later it is under 200
        CHECK(lows.front() >= 211 && lows.front() <= 218);
        const double period = (lows.back() - lows.front()) / double(lows.size() - 1);
        CHECK(period >= kPeriodMs[sensor].first - 0.05 && period <= kPeriodMs[sensor].second + 0.05);
    }
    const auto [earliest, latest] = std::minmax_element(first_low_ms.begin(), first_low_ms.end());
    CHECK(*latest - *earliest <= 6);

    const auto next_low = [&bench](size_t sensor, double from_ms) {
        bool was_low = bench.read_at(from_ms, sensor) < kLow;
        for (double ms = from_ms + 1; ms < from_ms + 600; ms += 1) {
            const bool low = bench.read_at(ms, sensor) < kLow;
            if (low && !was_low) {
                return ms;
            }
            was_low = low;
        }
        return -1.0;
    };
    const double wheel = next_low(1, 14000);
    const double behind = next_low(0, wheel - 1) - wheel;
    CHECK(behind >= 80 && behind <= 95);

    // measured: every phase about 14.2 % of the period
    const PressureTest sensors = PressureTest::unit_sensors();
    for (size_t sensor = 0; sensor < kOutputs.size(); sensor++) {
        for (const double ms : {sensors.high_ms[sensor], sensors.low_ms[sensor], sensors.ref_ms[sensor]}) {
            CHECK(std::abs(ms * 1000 / sensors.period_us[sensor] - 0.1425) < 0.002);
        }
    }

    // the low phases, each its own: under 320 from 1.2 time constants after its start to 0.7 after its end
    for (size_t sensor = 0; sensor < kOutputs.size(); sensor++) {
        double low_ms = 0;
        for (double ms = first_low_ms[sensor] - 10; ms < first_low_ms[sensor] + 50; ms += 0.05) {
            low_ms += bench.read_at(ms, sensor) < 320 ? 0.05 : 0;
        }
        CHECK(std::abs(low_ms - (sensors.low_ms[sensor] - 2.87 + 1.70)) <= 0.15);
    }
}
