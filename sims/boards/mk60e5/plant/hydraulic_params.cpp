#include "mk60e5/plant/hydraulic_params.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <span>
#include <string_view>
#include <utility>

namespace sim::mk60e5 {

double CaliperCurve::volume_cm3(double pressure_bar) const {
    return takeup_cm3 * (1 - std::exp(-pressure_bar / takeup_bar)) + stiffness_cm3_per_bar * pressure_bar;
}

double CaliperCurve::compliance_cm3_per_bar(double pressure_bar) const {
    return takeup_cm3 / takeup_bar * std::exp(-pressure_bar / takeup_bar) + stiffness_cm3_per_bar;
}

// V(p) is increasing and concave: a few steps do.
double CaliperCurve::pressure_bar(double volume_cm3, double guess_bar) const {
    constexpr int kMaxIterations = 20;
    constexpr double kConvergedBar = 1e-9;
    if (volume_cm3 <= 0) {
        return 0;
    }

    double pressure = std::max(0.0, guess_bar);
    for (int i = 0; i < kMaxIterations; i++) {
        // volume_cm3() and compliance_cm3_per_bar(), sharing their exponential
        const double takeup_left = std::exp(-pressure / takeup_bar);
        const double volume_error = takeup_cm3 * (1 - takeup_left) + stiffness_cm3_per_bar * pressure - volume_cm3;
        const double compliance = takeup_cm3 / takeup_bar * takeup_left + stiffness_cm3_per_bar;
        const double next = std::max(0.0, pressure - volume_error / compliance);
        if (std::abs(next - pressure) < kConvergedBar) {
            return next;
        }

        pressure = next;
    }

    return pressure;
}

double LpaSpring::pressure_bar(double volume_cm3) const {
    const double beyond_capacity = volume_cm3 > capacity_cm3 ? stop_bar_per_cm3 * (volume_cm3 - capacity_cm3) : 0;
    return preload_bar + rate_bar_per_cm3 * volume_cm3 + beyond_capacity;
}

namespace {

bool copy_each(const std::vector<double>& values, std::span<double> to) {
    if (values.size() != to.size()) {
        return false;
    }

    std::ranges::copy(values, to.begin());
    return true;
}

bool set_linear(const std::vector<double>& values, std::span<ValveCharacteristic> valves,
                double ValveCharacteristic::* field) {
    if (values.size() != valves.size()) {
        return false;
    }

    for (std::size_t i = 0; i < values.size(); i++) {
        valves[i].*field = values[i];
        valves[i].curve_points = 0;
    }

    return true;
}

}  // namespace

bool HydraulicParams::set(const std::string& key, double value) {
    static constexpr std::pair<std::string_view, double HydraulicParams::*> kKeys[] = {
        {"master_max", &HydraulicParams::master_max_bar},     {"line_c", &HydraulicParams::line_compliance_cm3_per_bar},
        {"k_check", &HydraulicParams::inlet_check_orifice_k}, {"k_usv", &HydraulicParams::usv_orifice_k},
        {"k_hsv", &HydraulicParams::hsv_orifice_k},           {"pump_q", &HydraulicParams::pump_flow_cm3_s},
        {"pump_p_stall", &HydraulicParams::pump_stall_bar},
    };
    for (const auto& [name, field] : kKeys) {
        if (key == name) {
            this->*field = value;
            return true;
        }
    }

    return set_each(key, std::vector<double>(kWheels.size(), value)) ||
           set_each(key, std::vector<double>(kCircuits.size(), value));
}

bool HydraulicParams::set_each(const std::string& key, const std::vector<double>& values) {
    if (key == "inlet_i0") {
        return set_linear(values, inlet_valve.items, &ValveCharacteristic::start_amps);
    }
    if (key == "inlet_gain") {
        return set_linear(values, inlet_valve.items, &ValveCharacteristic::amps_per_bar);
    }
    if (key == "usv_i0") {
        return set_linear(values, usv.items, &ValveCharacteristic::start_amps);
    }
    if (key == "usv_gain") {
        return set_linear(values, usv.items, &ValveCharacteristic::amps_per_bar);
    }
    if (key == "k_inlet") {
        return copy_each(values, inlet_orifice_k.items);
    }
    if (key == "k_outlet") {
        return copy_each(values, outlet_orifice_k.items);
    }

    return key == "brake_torque_nm_per_bar" && copy_each(values, brake_torque_nm_per_bar.items);
}

bool HydraulicParams::set_curve(const std::string& key, int index, const std::vector<std::array<double, 2>>& points) {
    std::span<ValveCharacteristic> valves;
    if (key == "usv_curve") {
        valves = usv.items;
    } else if (key == "inlet_curve") {
        valves = inlet_valve.items;
    }

    if (index >= static_cast<int>(valves.size()) || valves.empty()) {
        return false;
    }

    if (index >= 0) {
        valves = valves.subspan(static_cast<std::size_t>(index), 1);
    }

    return std::ranges::all_of(valves, [&](ValveCharacteristic& valve) { return valve.set_curve(points); });
}

namespace {

std::string message(std::string_view name, double value, std::string_view why) {
    return std::format("{} {}: {}", name, value, why);
}

// A caliper's curve must reach every volume: without its linear stiffness the take-up's volume is its ceiling, and
// Newton's method for the pressure of a larger volume divides by a compliance that falls to nothing.
std::string unusable_caliper(std::string_view axle, const CaliperCurve& curve) {
    if (!(curve.stiffness_cm3_per_bar > 0)) {
        return message(std::format("caliper {} stiffness_cm3_per_bar", axle), curve.stiffness_cm3_per_bar,
                       "must be above 0");
    }

    if (!(curve.takeup_bar > 0) || !(curve.takeup_cm3 >= 0)) {
        return message(std::format("caliper {} takeup_bar", axle), curve.takeup_bar,
                       "must be above 0 (and takeup_cm3 not below)");
    }

    return {};
}

// A linear characteristic divides by its gain; a table does not.
std::string unusable_gain(std::string_view name, std::span<const ValveCharacteristic> valves) {
    for (const ValveCharacteristic& valve : valves) {
        if (valve.curve_points == 0 && !(valve.amps_per_bar > 0)) {
            return message(name, valve.amps_per_bar, "must be above 0");
        }
    }

    return {};
}

}  // namespace

std::string HydraulicParams::unusable() const {
    const std::pair<std::string_view, double> positive[] = {
        {"line_c", line_compliance_cm3_per_bar},
        {"orifice_laminar_bar", orifice_laminar_bar},
        {"pump_p_stall", pump_stall_bar},
    };
    for (const auto& [name, value] : positive) {
        if (!(value > 0)) {
            return message(name, value, "must be above 0");
        }
    }

    // (below 0 the master would pull fluid out of the calipers)
    if (!(master_max_bar >= 0)) {
        return message("master_max", master_max_bar, "must not be below 0");
    }

    for (const std::string& why :
         {unusable_caliper("front", caliper[Circuit::Front]), unusable_caliper("rear", caliper[Circuit::Rear]),
          unusable_gain("inlet_gain", inlet_valve.items), unusable_gain("usv_gain", usv.items)}) {
        if (!why.empty()) {
            return why;
        }
    }

    return {};
}

}  // namespace sim::mk60e5
