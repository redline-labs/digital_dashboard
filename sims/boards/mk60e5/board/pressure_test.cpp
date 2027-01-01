#include "mk60e5/board/pressure_test.h"

#include <algorithm>
#include <cmath>

namespace sim::mk60e5 {

namespace {

constexpr uint64_t kMicrosPerSecond = 1'000'000;
constexpr double kMicrosPerMilli = 1000;

uint64_t micros(double ms) {
    return uint64_t(std::llround(ms * kMicrosPerMilli));
}

}  // namespace

PressureTest PressureTest::unit_sensors() {
    PressureTest test;
    test.period_us = {263560, 262030, 264750, 269430, 265530};
    test.start_fraction = 0.352;
    test.high_ms = {37.48, 37.25, 37.67, 38.39, 37.83};
    test.low_ms = {37.54, 37.29, 37.67, 38.32, 37.73};
    test.ref_ms = {37.75, 37.49, 37.84, 38.54, 38.02};
    test.edge_tau_ms = 2.4;
    return test;
}

void PressureTest::set_period_ms(uint32_t period_ms) {
    period_us.fill(period_ms * 1000);
    start_fraction = 0;
}

uint32_t PressureTest::level(size_t sensor, uint32_t normal, uint64_t ticks, uint64_t hz) const {
    const uint64_t period = std::max<uint64_t>(period_us[sensor], 1);
    // (whole microseconds, exact at any rate)
    const uint64_t since_power_on = hz == 0 ? 0 : ticks / hz * kMicrosPerSecond + ticks % hz * kMicrosPerSecond / hz;
    const uint64_t played = since_power_on + uint64_t(std::llround(start_fraction * double(period)));
    const uint64_t us = played % period;
    const bool second_sequence = played / period % 2 != 0;

    const uint64_t high_end = micros(high_ms[sensor]);
    const uint64_t low_end = high_end + micros(low_ms[sensor]);
    const uint64_t ref_end = low_end + micros(ref_ms[sensor]);
    const uint32_t reference = ref_alt >= 0 && second_sequence ? uint32_t(ref_alt) : ref[sensor];

    // An edge starts from the level before it, which has settled by then.
    const auto edge = [&](uint32_t from, uint32_t to, uint64_t since_us) {
        if (edge_tau_ms <= 0) {
            return to;
        }
        const double left = std::exp(-double(since_us) / (edge_tau_ms * kMicrosPerMilli));
        return uint32_t(std::lround(double(to) + (double(from) - double(to)) * left));
    };
    if (us < high_end) {
        return edge(normal, high, us);
    }
    if (us < low_end) {
        return edge(high, low, us - high_end);
    }
    if (us < ref_end) {
        return edge(low, reference, us - low_end);
    }
    return edge(reference, normal, us - ref_end);
}

}  // namespace sim::mk60e5
