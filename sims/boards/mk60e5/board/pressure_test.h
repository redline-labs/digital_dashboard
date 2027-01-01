// The test sequence that the pressure sensors play on their second, inverted outputs: a high level, a low one, a
// reference, and the inverted pressure for the rest of its period, over and over from power-on.
//
// The defaults are a generic set of sensors: one period, no edges. unit_sensors() are those of the unit measured
// (November 2026, samples every 115.5 us): every sensor has its own period, its phases are each about 14.2 % of that,
// and the edges are exponential. All five start together at power-on and drift apart from there.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sim::mk60e5 {

struct PressureTest {
    static constexpr size_t kSensors = 5;  // the master cylinder's, then the wheels': the registers' order

    std::array<uint32_t, kSensors> period_us = {260000, 260000, 260000, 260000, 260000};
    double start_fraction = 0;  // where in its period each starts at power-on
    std::array<double, kSensors> high_ms = {40, 40, 40, 40, 40};
    std::array<double, kSensors> low_ms = {30, 30, 30, 30, 30};
    std::array<double, kSensors> ref_ms = {40, 40, 40, 40, 40};
    double edge_tau_ms = 0;  // the edges' time constant; 0: steps
    uint16_t high = 1006;
    uint16_t low = 21;
    std::array<uint16_t, kSensors> ref = {617, 617, 617, 617, 617};
    int ref_alt = -1;  // the reference of every second sequence; negative: the same

    static PressureTest unit_sensors();
    // All sensors with this period, starting at power-on.
    void set_period_ms(uint32_t period_ms);
    // What `sensor` shows in place of `normal`, `ticks` of a clock of `hz` after power-on.
    uint32_t level(size_t sensor, uint32_t normal, uint64_t ticks, uint64_t hz) const;
};

}  // namespace sim::mk60e5
