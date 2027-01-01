// The brake hydraulics' numbers: volumes in cm^3, pressures in bar, flows in cm^3/s.
//
// No hydraulic data of the unit's maker is at hand. Most defaults are fitted to the brake controller's own model of the
// car's calipers, orifices, accumulator and pump; what is assumed says so.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "mk60e5/plant/circuits.h"
#include "mk60e5/plant/valve_characteristic.h"

namespace sim::mk60e5 {

// A caliper with its hose: the volume it takes at a pressure, V(p) = takeup (1 - exp(-p / takeup_bar)) + stiffness p.
// First the pad clearance and the seals take up volume, then the caliper, hose and pads stretch.
struct CaliperCurve {
    double takeup_cm3;
    double takeup_bar;
    double stiffness_cm3_per_bar;

    double volume_cm3(double pressure_bar) const;
    // dV/dp
    double compliance_cm3_per_bar(double pressure_bar) const;
    // The pressure at which the caliper holds `volume_cm3`, by Newton's method from `guess_bar`.
    double pressure_bar(double volume_cm3, double guess_bar) const;
};

// The low-pressure accumulator (LPA): a spring piston, p = preload + rate V up to its capacity, then a hard stop.
struct LpaSpring {
    double preload_bar = 1.3;
    double rate_bar_per_cm3 = 2.6;  // 5 bar at 1.5 cm^3
    double capacity_cm3 = 2.5;      // assumed: a few cm^3 for a unit of this class
    double stop_bar_per_cm3 = 500;

    double pressure_bar(double volume_cm3) const;
};

struct HydraulicParams {
    double master_max_bar = 160;  // the master's pressure at pedal 1
    // Front 1.16 cm^3 at 100 bar and 1.93 at 190, rear 0.69 and 1.11: within 0.04 cm^3 of the controller's curves from
    // 4 to 327 bar.
    PerCircuit<CaliperCurve> caliper = {{{{.takeup_cm3 = 0.30, .takeup_bar = 10, .stiffness_cm3_per_bar = 0.0086},
                                          {.takeup_cm3 = 0.22, .takeup_bar = 10, .stiffness_cm3_per_bar = 0.0047}}}};
    // the pipes between the USV, the inlet valves and the pump's outlet, with the pump's damper
    double line_compliance_cm3_per_bar = 0.004;

    // Orifices: q = k dp / sqrt(|dp| + orifice_laminar_bar), the square-root law made laminar near zero, k in cm^3/s
    // per sqrt(bar). The inlets' and outlets' give build and dump rates of 1700 to 2200 bar/s at 100 bar.
    PerCircuit<double> inlet_orifice_k = {{1.87, 0.82}};
    double inlet_check_orifice_k = 3.5;
    PerCircuit<double> outlet_orifice_k = {{1.47, 0.91}};
    double usv_orifice_k = 8;
    double hsv_orifice_k = 10;
    double orifice_laminar_bar = 0.2;

    LpaSpring lpa{};

    // Per circuit at full motor speed and no load; the delivery falls linearly to zero at the stall pressure. The front
    // circuit goes from 0 to 185 bar in about 1.5 s.
    double pump_flow_cm3_s = 3.4;
    double pump_stall_bar = 630;

    // Each proportional valve's own characteristic.
    PerWheel<ValveCharacteristic> inlet_valve = unit_inlet_valves();
    PerCircuit<ValveCharacteristic> usv = unit_usvs();

    // The USVs' seat leakage: an orifice line <-> master beside the valve, whatever its current (0: tight). A worn or
    // dirty seat lets the pressure the closed valve holds bleed back into the master.
    PerCircuit<double> seat_leak_k = {{0, 0}};

    // A brake's friction torque on its turning wheel per bar in its caliper: 1 g at about 90 bar.
    PerWheel<double> brake_torque_nm_per_bar = {{18, 18, 10, 10}};

    // One value by its name: master_max, line_c, k_check, k_usv, k_hsv, pump_q, pump_p_stall, or any key of set_each,
    // whose valves, axles or wheels then all take it. False: no such key.
    bool set(const std::string& key, double value);
    // Per inlet valve (inlet_i0, inlet_gain) or wheel (brake_torque_nm_per_bar): 4 values. Per USV (usv_i0, usv_gain)
    // or axle (k_inlet, k_outlet): 2. An i0 (A) or a gain (A/bar) puts the linear law in the place of its valves'
    // tables. False: no such key, or not that many values.
    bool set_each(const std::string& key, const std::vector<double>& values);
    // The table of valve `index` of a kind, "inlet_curve" (by wheel) or "usv_curve" (by circuit), or of all of them
    // (-1). False: no such key or valve, or not a table ValveCharacteristic::set_curve takes.
    bool set_curve(const std::string& key, int index, const std::vector<std::array<double, 2>>& points);

    // The first value the hydraulics cannot run with (a zero it divides by, a caliper whose curve never reaches a
    // volume), named and with its value; empty when every value is usable.
    std::string unusable() const;
};

}  // namespace sim::mk60e5
