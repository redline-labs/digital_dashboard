// The unit's brake hydraulics with the car's master cylinder and calipers: a finite-volume model of two circuits, one
// per axle. Deterministic, and it neither makes nor loses fluid. Per circuit:
//
//   master    the pressure the driver's foot and the booster make; gives or takes any volume
//   USV       isolation valve, normally open, proportional: an orifice master <-> line. Energised it holds the line
//             above the master by what its current says and relieves beyond; the master can always feed the line.
//   line      the pipes between the USV, the inlet valves and the pump's outlet: a small linear compliance
//   inlet     normally open, proportional, one per wheel: line -> caliper past the pressure difference its current
//             holds; a caliper above the line returns through the check valve
//   outlet    normally closed, switched, one per wheel: caliper -> LPA
//   LPA       the low-pressure accumulator, a spring piston with a hard stop
//   pump      a piston pump, drawing from the LPA first and then from the master through the open HSV; with nothing to
//             draw it delivers nothing
//   HSV       suction valve, normally closed, switched: an orifice from the master to the pump's suction side
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "mk60e5/plant/circuits.h"
#include "mk60e5/plant/hydraulic_params.h"

namespace sim::mk60e5 {

// What the actuators did over a step, as the coils and the pump motor left them.
struct WheelValves {
    double inlet_amps = 0;            // the mean coil current
    double outlet_open_fraction = 0;  // the part of the step the valve was open
};

struct CircuitValves {
    double usv_amps = 0;           // the mean coil current
    double hsv_open_fraction = 0;  // the part of the step the valve was open
};

struct Actuators {
    PerWheel<WheelValves> wheel{};
    PerCircuit<CircuitValves> circuit{};
    double pump_speed = 0;  // the motor's, 0..1 of full
};

struct BrakeInputs {
    double pedal = 0;        // 0..1 of HydraulicParams::master_max_bar, or
    double master_bar = -1;  // (at least 0) the master's pressure itself
};

struct CaliperState {
    double bar = 0;
    double cm3 = 0;
};

struct CircuitState {
    double line_bar = 0;
    double line_cm3 = 0;
    double lpa_cm3 = 0;
    double master_cm3 = 0;  // what the master has given (pedal travel while braking)
};

class Hydraulics {
   public:
    // Without pressure. Throws std::invalid_argument for parameters that are not usable (HydraulicParams::unusable).
    explicit Hydraulics(const HydraulicParams& params = {});

    // Without pressure anywhere; the injected leaks stay.
    void init();

    // One step of dt seconds in `substeps` sub-steps: as many as make each at most 100 us.
    static constexpr int kSubstepsPerMillisecond = 10;
    void step(double dt, const BrakeInputs& in, const Actuators& actuators, int substeps = kSubstepsPerMillisecond);

    // The friction torque (N m) the wheel's brake can give at its caliper's pressure.
    double brake_torque(Wheel wheel) const {
        return params_.brake_torque_nm_per_bar[wheel] * calipers[wheel].bar;
    }

    double lpa_pressure_bar(Circuit circuit) const {
        return params_.lpa.pressure_bar(circuits[circuit].lpa_cm3);
    }

    // The pressure difference a proportional valve holds at a coil current.
    double inlet_hold_bar(Wheel wheel, double amps) const {
        return params_.inlet_valve[wheel].hold_bar(amps);
    }
    double usv_hold_bar(Circuit circuit, double amps) const {
        return params_.usv[circuit].hold_bar(amps);
    }

    const HydraulicParams& params() const {
        return params_;
    }

    // The state below, not the parameters.
    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& p);

    PerWheel<CaliperState> calipers{};
    PerCircuit<CircuitState> circuits{};
    double master_bar = 0;
    // a USV seat's leak that comes and goes: added to HydraulicParams::seat_leak_k
    PerCircuit<double> injected_seat_leak_k{};

   private:
    // What the pump delivers into a line (cm^3/s).
    struct PumpFlow {
        double from_lpa = 0;
        double from_master = 0;
        double total = 0;
    };
    // What is attached to a line during a sub-step: the valves' holds and the pump.
    struct LineBalance {
        Circuit circuit;
        double usv_hold_bar;
        std::array<double, 2> inlet_hold_bar;  // for wheels_of(circuit)
        double pump_cm3_s;
        std::array<double, 2> outlet_cm3_s;  // each caliper's outflow to the LPA, were it never empty
        double dt;
    };
    struct CaliperFlows {
        double inlet_cm3_s = 0;   // from the line (negative: back to it)
        double outlet_cm3_s = 0;  // to the LPA
    };
    // The proportional valves' holds over a step: the currents are the step's means, so its sub-steps share them.
    struct ValveHolds {
        PerCircuit<double> usv_bar;
        PerWheel<double> inlet_bar;
    };

    PumpFlow pump_flow(Circuit circuit, double dt, const Actuators& actuators) const;
    double usv_flow(Circuit circuit, double hold_bar, double line_bar) const;
    double inlet_flow(Wheel wheel, double hold_bar, double line_bar) const;
    double line_net_inflow(const LineBalance& balance, double line_bar) const;
    CaliperFlows caliper_flows(const LineBalance& balance, std::size_t i, double line_bar) const;
    double solve_line_pressure(const LineBalance& balance, double dt) const;
    void step_circuit(Circuit circuit, double dt, const Actuators& actuators, const ValveHolds& holds);

    HydraulicParams params_;
};

}  // namespace sim::mk60e5
