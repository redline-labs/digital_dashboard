#include "mk60e5/plant/hydraulics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

namespace {

// How far below the atmosphere the pump pulls its suction side when the LPA is empty.
constexpr double kPumpSuctionVacuumBar = 0.8;

// Signed: positive from a to b for a pressure drop p_a - p_b.
double orifice_flow(double k, double pressure_drop, double laminar_bar) {
    return k * pressure_drop / std::sqrt(std::abs(pressure_drop) + laminar_bar);
}

// The root of an increasing function, bracketed.
struct Bracket {
    static constexpr double kWidthBar = 1e-7;

    double low;
    double low_excess;  // the function there: at most 0
    double high;
    std::optional<double> high_excess;  // (at least 0) known once a trial has replaced this end

    bool wide() const {
        return high - low > kWidthBar;
    }

    // Puts a trial in the place of the end on its side, or of both at the root itself. True: on the high side.
    bool narrow(double at, double excess) {
        if (excess == 0) {
            low = at;
            high = at;
        } else if (excess > 0) {
            high = at;
            high_excess = excess;
        } else {
            low = at;
            low_excess = excess;
        }

        return excess > 0;
    }
};

// Narrows the bracket about `guess`, near which the root is expected: steps out from it, each eight times the last,
// until the root is passed.
template <class Function>
void narrow_about(Bracket& bracket, double guess, Function&& excess_at) {
    constexpr double kFirstStepBar = 1e-3;
    if (!(guess > bracket.low && guess < bracket.high)) {
        return;
    }

    const bool above = bracket.narrow(guess, excess_at(guess));
    for (double step = kFirstStepBar; bracket.wide(); step *= 8) {
        const double trial = above ? guess - step : guess + step;
        if (trial <= bracket.low || trial >= bracket.high || bracket.narrow(trial, excess_at(trial)) != above) {
            return;
        }
    }
}

// Closes the bracket in by the Illinois method: false position, halving the value at an end that two steps in a row
// keep, so that both ends converge (Dahlquist and Bjorck, Numerical Methods, 6.2). About 3 to 5 evaluations where
// bisection takes 30.
template <class Function>
void close_in(Bracket& bracket, Function&& excess_at) {
    constexpr int kMaxSteps = 60;
    // a trial is kept this far from either end, so that an end that has converged is still crossed
    constexpr double kMargin = 0.25 * Bracket::kWidthBar;
    enum class End { kNone, kLow, kHigh };

    double high_excess = bracket.high_excess ? *bracket.high_excess : excess_at(bracket.high);
    End kept = End::kNone;  // by the last trial
    for (int i = 0; i < kMaxSteps && bracket.wide(); i++) {
        const double false_position =
            bracket.high - high_excess * (bracket.high - bracket.low) / (high_excess - bracket.low_excess);
        const double trial = std::clamp(false_position, bracket.low + kMargin, bracket.high - kMargin);
        const double excess = excess_at(trial);
        if (bracket.narrow(trial, excess)) {
            high_excess = excess;
            bracket.low_excess *= kept == End::kLow ? 0.5 : 1;
            kept = End::kLow;
        } else {
            high_excess *= kept == End::kHigh ? 0.5 : 1;
            kept = End::kHigh;
        }
    }
}

}  // namespace

Hydraulics::Hydraulics(const HydraulicParams& params) : params_(params) {
    if (const std::string why = params.unusable(); !why.empty()) {
        throw std::invalid_argument("hydraulics: " + why);
    }
}

void Hydraulics::init() {
    calipers = {};
    circuits = {};
    master_bar = 0;
}

void Hydraulics::save(std::vector<uint8_t>& out) const {
    common::put_value(out, calipers);
    common::put_value(out, circuits);
    common::put_value(out, master_bar);
    common::put_value(out, injected_seat_leak_k);
}

void Hydraulics::load(const uint8_t*& p) {
    common::get_value(p, calipers);
    common::get_value(p, circuits);
    common::get_value(p, master_bar);
    common::get_value(p, injected_seat_leak_k);
}

Hydraulics::PumpFlow Hydraulics::pump_flow(Circuit circuit, double dt, const Actuators& actuators) const {
    const HydraulicParams& P = params_;
    const double hsv_open = actuators.circuit[circuit].hsv_open_fraction;
    const double line_bar = circuits[circuit].line_bar;
    const double capacity =
        P.pump_flow_cm3_s * std::clamp(actuators.pump_speed, 0.0, 1.0) * std::max(0.0, 1 - line_bar / P.pump_stall_bar);

    PumpFlow flow;
    flow.from_lpa = std::min(capacity, circuits[circuit].lpa_cm3 / dt);
    if (hsv_open > 0) {
        flow.from_master = std::min(capacity - flow.from_lpa,
                                    hsv_open * P.hsv_orifice_k * std::sqrt(master_bar + kPumpSuctionVacuumBar));
    }
    flow.total = flow.from_lpa + flow.from_master;
    return flow;
}

// Master -> line. The seat's leakage acts both ways, whatever the current.
double Hydraulics::usv_flow(Circuit circuit, double hold_bar, double line_bar) const {
    const HydraulicParams& P = params_;
    const double master_above_line = master_bar - line_bar;
    const double leak_k = P.seat_leak_k[circuit] + injected_seat_leak_k[circuit];
    const double leak_flow = leak_k > 0 ? orifice_flow(leak_k, master_above_line, P.orifice_laminar_bar) : 0.0;
    if (master_above_line > 0) {
        return leak_flow + orifice_flow(P.usv_orifice_k, master_above_line, P.orifice_laminar_bar);
    }

    if (-master_above_line > hold_bar) {
        return leak_flow - orifice_flow(P.usv_orifice_k, -master_above_line - hold_bar, P.orifice_laminar_bar);
    }

    return leak_flow;
}

// Line -> caliper.
double Hydraulics::inlet_flow(Wheel wheel, double hold_bar, double line_bar) const {
    const HydraulicParams& P = params_;
    const double line_above_caliper = line_bar - calipers[wheel].bar;
    if (line_above_caliper > hold_bar) {
        return orifice_flow(P.inlet_orifice_k[circuit_of(wheel)], line_above_caliper - hold_bar, P.orifice_laminar_bar);
    }

    if (line_above_caliper < 0) {
        return orifice_flow(P.inlet_check_orifice_k, line_above_caliper, P.orifice_laminar_bar);
    }

    return 0;
}

// Into the line at a trial pressure, the calipers' pressures held.
double Hydraulics::line_net_inflow(const LineBalance& balance, double line_bar) const {
    return usv_flow(balance.circuit, balance.usv_hold_bar, line_bar) + balance.pump_cm3_s -
           caliper_flows(balance, 0, line_bar).inlet_cm3_s - caliper_flows(balance, 1, line_bar).inlet_cm3_s;
}

// A caliper gives no more than it holds: over a sub-step long enough to empty it, what leaves it (to the LPA, and back
// to the line through the check valve) shares what it held. The line's balance takes the same flows, so that the line
// gives the master only what it gets.
Hydraulics::CaliperFlows Hydraulics::caliper_flows(const LineBalance& balance, std::size_t i, double line_bar) const {
    const Wheel wheel = wheels_of(balance.circuit)[i];
    CaliperFlows flows{.inlet_cm3_s = inlet_flow(wheel, balance.inlet_hold_bar[i], line_bar),
                       .outlet_cm3_s = balance.outlet_cm3_s[i]};
    const double held_cm3 = calipers[wheel].cm3;
    if (held_cm3 + balance.dt * (flows.inlet_cm3_s - flows.outlet_cm3_s) < 0) {
        const double gives_cm3 = held_cm3 + balance.dt * std::max(0.0, flows.inlet_cm3_s);
        const double leaving_cm3 = balance.dt * (flows.outlet_cm3_s + std::max(0.0, -flows.inlet_cm3_s));
        const double share = gives_cm3 / leaving_cm3;
        flows.outlet_cm3_s *= share;
        flows.inlet_cm3_s = flows.inlet_cm3_s < 0 ? flows.inlet_cm3_s * share : flows.inlet_cm3_s;
    }
    return flows;
}

// The line is stiff, so its step is a backward Euler one: compliance p = volume + dt f(p), f the net inflow. f does not
// increase with p, so g(p) = compliance p - volume - dt f(p) increases and has one root from 0 up. A sub-step moves
// the pressure little: the last one is the guess.
double Hydraulics::solve_line_pressure(const LineBalance& balance, double dt) const {
    const double compliance = params_.line_compliance_cm3_per_bar;
    const double volume = circuits[balance.circuit].line_cm3;
    const double unloaded_bar = volume / compliance;
    if (line_net_inflow(balance, unloaded_bar) == 0) {
        return unloaded_bar;
    }

    const double excess_at_0 = -volume - dt * line_net_inflow(balance, 0);
    Bracket bracket{
        .low = 0, .low_excess = excess_at_0, .high = std::max(0.0, -excess_at_0) / compliance, .high_excess = {}};
    if (bracket.wide()) {
        auto excess_at = [&](double line_bar) {
            return compliance * line_bar - volume - dt * line_net_inflow(balance, line_bar);
        };
        narrow_about(bracket, circuits[balance.circuit].line_bar, excess_at);
        close_in(bracket, excess_at);
    }

    return 0.5 * (bracket.low + bracket.high);
}

void Hydraulics::step_circuit(Circuit circuit, double dt, const Actuators& actuators, const ValveHolds& holds) {
    CircuitState& state = circuits[circuit];
    const std::array<Wheel, 2> wheels = wheels_of(circuit);

    const PumpFlow pump = pump_flow(circuit, dt, actuators);
    // Each caliper's outflow into the LPA, were it never empty.
    const double lpa_bar = lpa_pressure_bar(circuit);
    std::array<double, 2> outlet_cm3_s{};
    for (std::size_t i = 0; i < wheels.size(); i++) {
        const double outlet_open = actuators.wheel[wheels[i]].outlet_open_fraction;
        const double caliper_bar = calipers[wheels[i]].bar;
        if (outlet_open > 0 && caliper_bar > lpa_bar) {
            outlet_cm3_s[i] = outlet_open * orifice_flow(params_.outlet_orifice_k[circuit], caliper_bar - lpa_bar,
                                                         params_.orifice_laminar_bar);
        }
    }

    const LineBalance balance{.circuit = circuit,
                              .usv_hold_bar = holds.usv_bar[circuit],
                              .inlet_hold_bar = {holds.inlet_bar[wheels[0]], holds.inlet_bar[wheels[1]]},
                              .pump_cm3_s = pump.total,
                              .outlet_cm3_s = outlet_cm3_s,
                              .dt = dt};
    const double line_bar = solve_line_pressure(balance, dt);
    const double usv_cm3_s = usv_flow(circuit, balance.usv_hold_bar, line_bar);
    const std::array<CaliperFlows, 2> flows = {caliper_flows(balance, 0, line_bar),
                                               caliper_flows(balance, 1, line_bar)};
    double to_lpa_cm3_s = 0;
    for (std::size_t i = 0; i < wheels.size(); i++) {
        CaliperState& caliper = calipers[wheels[i]];
        caliper.cm3 = std::max(0.0, caliper.cm3 + dt * (flows[i].inlet_cm3_s - flows[i].outlet_cm3_s));
        caliper.bar = params_.caliper[circuit].pressure_bar(caliper.cm3, caliper.bar);
        to_lpa_cm3_s += flows[i].outlet_cm3_s;
    }

    state.line_bar = line_bar;
    state.line_cm3 = std::max(
        0.0, state.line_cm3 + dt * (usv_cm3_s + pump.total - flows[0].inlet_cm3_s - flows[1].inlet_cm3_s));
    state.master_cm3 += dt * (usv_cm3_s + pump.from_master);
    state.lpa_cm3 = std::max(0.0, state.lpa_cm3 + dt * (to_lpa_cm3_s - pump.from_lpa));
}

void Hydraulics::step(double dt, const BrakeInputs& in, const Actuators& actuators, int substeps) {
    master_bar = in.master_bar >= 0 ? in.master_bar : std::clamp(in.pedal, 0.0, 1.0) * params_.master_max_bar;

    ValveHolds holds;
    for (const Circuit circuit : kCircuits) {
        holds.usv_bar[circuit] = usv_hold_bar(circuit, actuators.circuit[circuit].usv_amps);
    }
    for (const Wheel wheel : kWheels) {
        holds.inlet_bar[wheel] = inlet_hold_bar(wheel, actuators.wheel[wheel].inlet_amps);
    }

    const int count = std::max(1, substeps);
    for (int i = 0; i < count; i++) {
        for (const Circuit circuit : kCircuits) {
            step_circuit(circuit, dt / count, actuators, holds);
        }
    }
}

}  // namespace sim::mk60e5
