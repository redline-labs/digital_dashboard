#include "mk60e5/plant/valve_characteristic.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace sim::mk60e5 {

namespace {

// The segment of a table that `value` lies in, or the first or last one: the index of its upper point.
template <class Field>
std::size_t upper_point(const ValveCharacteristic& valve, double value, Field field) {
    std::size_t upper = 1;
    while (upper < static_cast<std::size_t>(valve.curve_points) - 1 && value > valve.curve[upper].*field) {
        upper++;
    }

    return upper;
}

}  // namespace

double ValveCharacteristic::hold_bar(double amps) const {
    if (curve_points == 0) {
        return std::max(0.0, amps - start_amps) / amps_per_bar;
    }

    const double milliamps = amps * 1000;
    if (milliamps <= curve[0].milliamps) {
        return 0;
    }

    if (curve_points == 1) {
        return curve[0].bar;
    }

    const std::size_t upper = upper_point(*this, milliamps, &CurvePoint::milliamps);
    const CurvePoint& a = curve[upper - 1];
    const CurvePoint& b = curve[upper];
    return std::max(0.0, a.bar + (b.bar - a.bar) * (milliamps - a.milliamps) / (b.milliamps - a.milliamps));
}

double ValveCharacteristic::amps_for_bar(double bar) const {
    if (curve_points == 0) {
        return start_amps + amps_per_bar * std::max(0.0, bar);
    }

    if (curve_points == 1 || bar <= curve[0].bar) {
        return curve[0].milliamps / 1000;
    }

    const std::size_t upper = upper_point(*this, bar, &CurvePoint::bar);
    const CurvePoint& a = curve[upper - 1];
    const CurvePoint& b = curve[upper];
    return (a.milliamps + (b.milliamps - a.milliamps) * (bar - a.bar) / (b.bar - a.bar)) / 1000;
}

bool ValveCharacteristic::set_curve(const std::vector<std::array<double, 2>>& points) {
    auto not_rising = [](const auto& a, const auto& b) { return !(b[0] > a[0]); };
    if (points.empty() || points.size() > curve.size() ||
        std::ranges::adjacent_find(points, not_rising) != points.end()) {
        return false;
    }

    std::ranges::transform(points, curve.begin(),
                           [](const auto& point) { return CurvePoint{.milliamps = point[0], .bar = point[1]}; });
    curve_points = static_cast<int>(points.size());
    return true;
}

namespace {

constexpr std::array<double, 5> kInletBar = {0, 20, 50, 90, 140};
constexpr PerWheel<std::array<double, 5>> kInletMilliamps = {{{
    {218, 258, 319, 401, 494},
    {190, 244, 325, 406, 492},
    {182, 224, 287, 345, 409},
    {188, 228, 288, 348, 417},
}}};

// The unit keeps a USV's currents as bytes of 2000 mA / 255.
constexpr double kUsvMilliampsPerCount = 2000.0 / 255;
constexpr std::array<double, 8> kUsvBar = {0, 10, 20, 40, 60, 80, 120, 170};
constexpr PerCircuit<std::array<uint8_t, 8>> kUsvCurrentCounts = {{{
    {50, 55, 60, 66, 72, 78, 89, 104},
    {52, 56, 60, 67, 73, 79, 90, 103},
}}};

static_assert(kUsvBar.size() <= ValveCharacteristic::kMaxCurvePoints);
static_assert(kInletBar.size() <= ValveCharacteristic::kMaxCurvePoints);

}  // namespace

PerWheel<ValveCharacteristic> unit_inlet_valves() {
    auto valves = PerWheel<ValveCharacteristic>::all({.start_amps = 0.15, .amps_per_bar = 0.002});
    for (const Wheel wheel : kWheels) {
        ValveCharacteristic& valve = valves[wheel];
        valve.curve_points = static_cast<int>(kInletBar.size());
        for (std::size_t i = 0; i < kInletBar.size(); i++) {
            valve.curve[i] = {.milliamps = kInletMilliamps[wheel][i], .bar = kInletBar[i]};
        }
    }

    return valves;
}

PerCircuit<ValveCharacteristic> unit_usvs() {
    auto valves = PerCircuit<ValveCharacteristic>::all({.start_amps = 0.4, .amps_per_bar = 0.004});
    for (const Circuit circuit : kCircuits) {
        ValveCharacteristic& valve = valves[circuit];
        valve.curve_points = static_cast<int>(kUsvBar.size());
        for (std::size_t i = 0; i < kUsvBar.size(); i++) {
            valve.curve[i] = {.milliamps = kUsvCurrentCounts[circuit][i] * kUsvMilliampsPerCount, .bar = kUsvBar[i]};
        }
    }

    return valves;
}

}  // namespace sim::mk60e5
