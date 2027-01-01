// What a proportional valve (an inlet valve or a USV) holds against its coil current.
#pragma once

#include <array>
#include <vector>

#include "mk60e5/plant/circuits.h"

namespace sim::mk60e5 {

// The pressure difference a valve holds at a coil current.
struct CurvePoint {
    double milliamps;
    double bar;
};

// Linear above a start current, or a table: piecewise linear through its points by increasing current, nothing held
// below the first, the last segment extended above the last. A table can have the shapes of real valves: a magnetic
// circuit that saturates at high current, a worn spring, a seat or an armature that makes a kink. A table of one point
// holds that point's pressure above its current.
struct ValveCharacteristic {
    static constexpr int kMaxCurvePoints = 8;

    double start_amps = 0;    // nothing is held below
    double amps_per_bar = 0;  // coil current per bar of held pressure difference
    std::array<CurvePoint, kMaxCurvePoints> curve{};
    int curve_points = 0;  // 0: linear

    double hold_bar(double amps) const;
    // The coil current that holds `bar` (the least such current for 0 bar).
    double amps_for_bar(double bar) const;
    // [[mA, bar], ...]. False if empty, too many points, or not by increasing current.
    bool set_curve(const std::vector<std::array<double, 2>>& points);
};

// One unit's own valves, as its controller measured them in its car: about 2 mA/bar for the front inlets and 1.6 for
// the rear ones; the USVs about 4 mA/bar up to 20 bar and 2.4 from there. Without the tables, the linear law
// (inlets 0.15 A and 2 mA/bar, USVs 0.4 A and 4 mA/bar).
PerWheel<ValveCharacteristic> unit_inlet_valves();
PerCircuit<ValveCharacteristic> unit_usvs();

}  // namespace sim::mk60e5
