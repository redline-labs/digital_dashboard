// The brake hydraulics against closed forms and the curves they were fitted to: the calipers' volume, the accumulator's
// spring, the pump's stall, the valves' one-way paths, equilibrium and conservation.
#include "mk60e5/plant/hydraulics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "mctest/test.h"

using namespace sim::mk60e5;

namespace {

constexpr double kStepSeconds = 0.001;

// An inlet valve energised hard enough to hold any pressure difference the circuit reaches (150 mA + 2 mA/bar:
// 825 bar), and a USV likewise (400 mA + 4 mA/bar: 700 bar).
constexpr double kInletClosedAmps = 1.8;
constexpr double kUsvClosedAmps = 3.2;

void run_ms(Hydraulics& hydraulics, const BrakeInputs& inputs, const Actuators& valves, int ms) {
    for (int step = 0; step < ms; step++) {
        hydraulics.step(kStepSeconds, inputs, valves);
    }
}

double circuit_volume(const Hydraulics& hydraulics, Circuit circuit) {
    const std::array<Wheel, 2> pair = wheels_of(circuit);
    return hydraulics.calipers[pair[0]].cm3 + hydraulics.calipers[pair[1]].cm3 + hydraulics.circuits[circuit].line_cm3 +
           hydraulics.circuits[circuit].lpa_cm3;
}

void close_inlets(Actuators& valves) {
    for (Wheel wheel : kWheels) {
        valves.wheel[wheel].inlet_amps = kInletClosedAmps;
    }
}

}  // namespace

// The calipers' volume against the brake controller's own curves: front 1.16 cm^3 at 100 bar and 1.93 at 190, rear 0.69
// and 1.11, within the 0.04 cm^3 the fit claims.
TEST(hydraulics_caliper_curves_follow_the_measured_points) {
    constexpr double kFitCm3 = 0.04;
    const HydraulicParams params;
    const CaliperCurve& front = params.caliper[Circuit::Front];
    const CaliperCurve& rear = params.caliper[Circuit::Rear];

    CHECK(std::abs(front.volume_cm3(100) - 1.16) <= kFitCm3);
    CHECK(std::abs(front.volume_cm3(190) - 1.93) <= kFitCm3);
    CHECK(std::abs(rear.volume_cm3(100) - 0.69) <= kFitCm3);
    CHECK(std::abs(rear.volume_cm3(190) - 1.11) <= kFitCm3);
}

// The pressure a caliper holds is the inverse of its volume curve, found from a guess on either side; an empty
// caliper holds nothing; the compliance is the curve's slope.
TEST(hydraulics_caliper_pressure_inverts_its_volume_curve) {
    const HydraulicParams params;

    for (Circuit circuit : kCircuits) {
        const CaliperCurve& caliper = params.caliper[circuit];

        for (double bar : {0.05, 1.0, 10.0, 60.0, 190.0, 327.0}) {
            const double volume = caliper.volume_cm3(bar);
            CHECK(std::abs(caliper.pressure_bar(volume, 0) - bar) < 1e-6);
            CHECK(std::abs(caliper.pressure_bar(volume, 2 * bar) - bar) < 1e-6);

            constexpr double kDeltaBar = 1e-4;
            const double slope =
                (caliper.volume_cm3(bar + kDeltaBar) - caliper.volume_cm3(bar - kDeltaBar)) / (2 * kDeltaBar);
            CHECK(std::abs(caliper.compliance_cm3_per_bar(bar) - slope) < 1e-6);
        }

        CHECK_EQ(caliper.pressure_bar(0, 50), 0.0);
        CHECK_EQ(caliper.pressure_bar(-0.1, 50), 0.0);
    }
}

// The accumulator's spring (1.3 bar from the first drop): continuous at its capacity, where the
// piston meets its stop and the pressure rises by the stop's stiffness on top of the spring's.
TEST(hydraulics_accumulator_spring_meets_its_stop) {
    const LpaSpring spring;
    constexpr double kDeltaCm3 = 1e-6;
    const double at_capacity = spring.pressure_bar(spring.capacity_cm3);
    const double below = spring.pressure_bar(spring.capacity_cm3 - kDeltaCm3);
    const double above = spring.pressure_bar(spring.capacity_cm3 + kDeltaCm3);

    CHECK_EQ(spring.pressure_bar(0), 1.3);
    CHECK(std::abs(below - at_capacity) < 1e-4);
    CHECK(std::abs((at_capacity - below) / kDeltaCm3 - spring.rate_bar_per_cm3) < 1e-3);
    CHECK(std::abs((above - at_capacity) / kDeltaCm3 - (spring.rate_bar_per_cm3 + spring.stop_bar_per_cm3)) < 1e-2);

    Hydraulics hydraulics;
    hydraulics.circuits[Circuit::Rear].lpa_cm3 = 1.0;
    CHECK_EQ(hydraulics.lpa_pressure_bar(Circuit::Rear), spring.pressure_bar(1.0));
}

// The pump against a closed circuit (inlets and USV held shut, drawing from the master through the suction valve):
// the line is a linear compliance C fed by Q (1 - p / p_stall), so hydraulics(t) = p_stall (1 - exp(-t Q / (C
// p_stall))). It approaches the stall pressure (630 bar) and never passes it.
TEST(hydraulics_pump_charges_a_closed_line_towards_its_stall_pressure) {
    Hydraulics hydraulics;
    const HydraulicParams& params = hydraulics.params();
    Actuators valves{};
    close_inlets(valves);

    for (Circuit circuit : kCircuits) {
        valves.circuit[circuit].usv_amps = kUsvClosedAmps;
        valves.circuit[circuit].hsv_open_fraction = 1;
    }

    valves.pump_speed = 1;
    const double tau = params.line_compliance_cm3_per_bar * params.pump_stall_bar / params.pump_flow_cm3_s;
    int elapsed_ms = 0;

    for (int until_ms : {250, 500, 1000, 2000, 4000}) {
        run_ms(hydraulics, BrakeInputs{}, valves, until_ms - elapsed_ms);
        elapsed_ms = until_ms;
        const double expected = params.pump_stall_bar * (1 - std::exp(-elapsed_ms * kStepSeconds / tau));

        for (Circuit circuit : kCircuits) {
            CHECK(std::abs(hydraulics.circuits[circuit].line_bar - expected) < 0.1);
            CHECK(hydraulics.circuits[circuit].line_bar < params.pump_stall_bar);
        }
    }

    for (Wheel wheel : kWheels) {
        CHECK_EQ(hydraulics.calipers[wheel].bar, 0.0);
    }
}

// With every valve at rest the circuits are open to the master: once the flows have died away, every line and caliper
// holds the master's pressure (no flow, no pressure difference). The master's pressure is the input's, or the pedal's
// share of the booster's maximum, clamped to a full pedal.
TEST(hydraulics_open_circuits_settle_at_the_master_pressure) {
    Hydraulics hydraulics;
    BrakeInputs inputs;
    inputs.master_bar = 120;
    run_ms(hydraulics, inputs, Actuators{}, 1000);

    CHECK_EQ(hydraulics.master_bar, 120.0);

    for (Circuit circuit : kCircuits) {
        CHECK(std::abs(hydraulics.circuits[circuit].line_bar - 120) < 0.01);
    }

    for (Wheel wheel : kWheels) {
        CHECK(std::abs(hydraulics.calipers[wheel].bar - 120) < 0.01);
    }

    BrakeInputs over_pressed;
    over_pressed.pedal = 1.5;
    hydraulics.step(kStepSeconds, over_pressed, Actuators{});
    CHECK_EQ(hydraulics.master_bar, hydraulics.params().master_max_bar);
}

// An inlet valve held shut is a check valve: the line cannot feed its caliper, but a caliper above the line returns
// through it.
TEST(hydraulics_closed_inlet_is_a_one_way_valve) {
    Hydraulics hydraulics;
    Actuators valves{};
    valves.wheel[Wheel::FL].inlet_amps = kInletClosedAmps;
    BrakeInputs inputs;
    inputs.master_bar = 100;
    run_ms(hydraulics, inputs, valves, 500);

    CHECK(hydraulics.calipers[Wheel::FL].bar < 0.01);
    CHECK(std::abs(hydraulics.calipers[Wheel::FR].bar - 100) < 0.1);

    valves.wheel[Wheel::FL].inlet_amps = 0;
    run_ms(hydraulics, inputs, valves, 500);
    CHECK(std::abs(hydraulics.calipers[Wheel::FL].bar - 100) < 0.1);

    valves.wheel[Wheel::FL].inlet_amps = kInletClosedAmps;
    inputs.master_bar = 0;
    run_ms(hydraulics, inputs, valves, 500);
    CHECK(hydraulics.calipers[Wheel::FL].bar < 1);
    CHECK(hydraulics.calipers[Wheel::FL].bar >= hydraulics.circuits[Circuit::Front].line_bar);
}

// Dumped into an accumulator too small for it, a circuit's two calipers stop emptying where their pressure meets the
// accumulator's (past its stop): no flow without a pressure difference.
TEST(hydraulics_dump_ends_where_caliper_and_accumulator_pressures_meet) {
    Hydraulics hydraulics;
    BrakeInputs inputs;
    inputs.master_bar = 250;  // 2.45 cm^3 in each front caliper: twice the accumulator's capacity
    run_ms(hydraulics, inputs, Actuators{}, 500);

    Actuators valves{};
    close_inlets(valves);

    for (Wheel wheel : wheels_of(Circuit::Front)) {
        valves.wheel[wheel].outlet_open_fraction = 1;
    }

    run_ms(hydraulics, inputs, valves, 2000);
    const double lpa_bar = hydraulics.lpa_pressure_bar(Circuit::Front);

    CHECK(hydraulics.circuits[Circuit::Front].lpa_cm3 > hydraulics.params().lpa.capacity_cm3);

    for (Wheel wheel : wheels_of(Circuit::Front)) {
        CHECK(std::abs(hydraulics.calipers[wheel].bar - lpa_bar) < 0.5);
    }
}

// Fluid is neither made nor lost: through a build with the pump, dumps, a rebuild and the pedal, each circuit's
// calipers, line and accumulator hold exactly what its master gave.
TEST(hydraulics_each_circuit_conserves_its_fluid) {
    Hydraulics hydraulics;
    Actuators valves{};
    BrakeInputs inputs;

    for (Circuit circuit : kCircuits) {
        valves.circuit[circuit].usv_amps = 1.16;
        valves.circuit[circuit].hsv_open_fraction = 1;
    }

    valves.pump_speed = 1;
    run_ms(hydraulics, inputs, valves, 1500);

    valves.pump_speed = 0;
    valves.wheel[Wheel::FR].inlet_amps = kInletClosedAmps;
    valves.wheel[Wheel::FR].outlet_open_fraction = 1;
    valves.wheel[Wheel::RL].inlet_amps = kInletClosedAmps;
    valves.wheel[Wheel::RL].outlet_open_fraction = 0.5;
    run_ms(hydraulics, inputs, valves, 300);

    valves = Actuators{};
    valves.pump_speed = 1;
    inputs.pedal = 0.4;
    run_ms(hydraulics, inputs, valves, 700);

    for (Circuit circuit : kCircuits) {
        CHECK(hydraulics.circuits[circuit].master_cm3 > 0.5);
        CHECK(std::abs(circuit_volume(hydraulics, circuit) - hydraulics.circuits[circuit].master_cm3) < 1e-6);
    }
}

// Hydraulics restored from a snapshot go on exactly as the ones it was taken from.
TEST(hydraulics_snapshot_restores_every_state) {
    Hydraulics original;
    BrakeInputs inputs;
    inputs.pedal = 0.3;
    Actuators valves{};
    valves.wheel[Wheel::FL].outlet_open_fraction = 0.5;
    valves.pump_speed = 1;
    original.injected_seat_leak_k[Circuit::Rear] = 0.05;
    run_ms(original, inputs, valves, 400);

    std::vector<uint8_t> snapshot;
    original.save(snapshot);
    Hydraulics restored;
    const uint8_t* cursor = snapshot.data();
    restored.load(cursor);

    CHECK(cursor == snapshot.data() + snapshot.size());

    run_ms(original, inputs, valves, 400);
    run_ms(restored, inputs, valves, 400);
    std::vector<uint8_t> after_original;
    std::vector<uint8_t> after_restored;
    original.save(after_original);
    restored.save(after_restored);
    CHECK(after_original == after_restored);
}

// The keys by name each set their value; a valve characteristic of one point holds that point's
// pressure once its current passes the point's (a valve that seats at one force), nothing below.
TEST(hydraulics_named_keys_and_a_one_point_characteristic) {
    HydraulicParams params;
    CHECK(params.set("master_max", 180));
    CHECK(params.set("line_c", 0.005));
    CHECK(params.set("k_check", 3));
    CHECK(params.set("k_usv", 7));
    CHECK(params.set("k_hsv", 9));
    CHECK(params.set("pump_q", 3));
    CHECK(params.set("pump_p_stall", 600));
    CHECK(!params.set_each("k_inlet", {1, 2, 3}));
    CHECK(!params.set_each("no_such_key", {1}));
    CHECK(!params.set_each("brake_torque_nm_per_bar", {1, 2}));

    CHECK_EQ(params.master_max_bar, 180.0);
    CHECK_EQ(params.line_compliance_cm3_per_bar, 0.005);
    CHECK_EQ(params.inlet_check_orifice_k, 3.0);
    CHECK_EQ(params.usv_orifice_k, 7.0);
    CHECK_EQ(params.hsv_orifice_k, 9.0);
    CHECK_EQ(params.pump_flow_cm3_s, 3.0);
    CHECK_EQ(params.pump_stall_bar, 600.0);

    ValveCharacteristic seat{};
    CHECK(seat.set_curve({{500, 80}}));
    CHECK_EQ(seat.hold_bar(0.4), 0.0);
    CHECK_EQ(seat.hold_bar(0.6), 80.0);
    CHECK(!seat.set_curve(std::vector<std::array<double, 2>>(ValveCharacteristic::kMaxCurvePoints + 1, {0, 0})));
}

namespace {

// A caliper, its circuit's line and the master all at one pressure, nothing flowing: the start of a test that opens
// one path and measures its flow.
void pressurise(Hydraulics& hydraulics, BrakeInputs& inputs, double bar) {
    inputs.master_bar = bar;

    for (Circuit circuit : kCircuits) {
        hydraulics.circuits[circuit].line_bar = bar;
        hydraulics.circuits[circuit].line_cm3 = hydraulics.params().line_compliance_cm3_per_bar * bar;
    }

    for (Wheel wheel : kWheels) {
        hydraulics.calipers[wheel].bar = bar;
        hydraulics.calipers[wheel].cm3 = hydraulics.params().caliper[circuit_of(wheel)].volume_cm3(bar);
    }
}

// The flow (cm^3/s) out of a caliper over a step so short that its pressure does not change: 1 us.
constexpr double kInstantSeconds = 1e-6;

double outflow_cm3_s(Hydraulics& hydraulics, Wheel wheel, const BrakeInputs& inputs, const Actuators& valves) {
    const double before = hydraulics.calipers[wheel].cm3;
    hydraulics.step(kInstantSeconds, inputs, valves);
    return (before - hydraulics.calipers[wheel].cm3) / kInstantSeconds;
}

}  // namespace

// An orifice passes q = k sqrt(dp) (turbulent flow through a sharp-edged orifice, Bernoulli with a discharge
// coefficient; Merritt, Hydraulic Control Systems, 3.2): the open outlet valve empties its caliper into the empty
// accumulator (its spring's 1.3 bar) at k sqrt(p - 1.3), four times the pressure difference giving twice the flow,
// half the opening half the flow (the valve open half the step), none at all against a higher accumulator. The
// model's laminar term (q = k dp / sqrt(dp + 0.2 bar), smooth through zero) moves the flow by under 0.5 % from 20 bar
// up, which is the tolerance. What leaves the caliper arrives in the accumulator.
TEST(hydraulics_outlet_orifice_follows_the_square_root_law) {
    constexpr double kLaw = 0.005;
    constexpr Wheel kWheel = Wheel::FL;
    const HydraulicParams params;
    const double k = params.outlet_orifice_k[Circuit::Front];
    const double lpa_bar = params.lpa.pressure_bar(0);

    auto flow_at = [&](double drop_bar, double open_fraction) {
        Hydraulics hydraulics;
        BrakeInputs inputs;
        pressurise(hydraulics, inputs, lpa_bar + drop_bar);
        Actuators valves{};
        close_inlets(valves);
        valves.circuit[Circuit::Front].usv_amps = kUsvClosedAmps;
        valves.wheel[kWheel].outlet_open_fraction = open_fraction;
        const double flow = outflow_cm3_s(hydraulics, kWheel, inputs, valves);
        CHECK(std::abs(hydraulics.circuits[Circuit::Front].lpa_cm3 - flow * kInstantSeconds) < 1e-12);
        return flow;
    };

    for (double drop_bar : {20.0, 45.0, 80.0}) {
        const double flow = flow_at(drop_bar, 1);
        CHECK(std::abs(flow / (k * std::sqrt(drop_bar)) - 1) < kLaw);
        CHECK(std::abs(flow_at(4 * drop_bar, 1) / flow - 2) < 2 * kLaw);
        CHECK(std::abs(flow_at(drop_bar, 0.5) / flow - 0.5) < 1e-5);  // (the caliper's pressure falls in the 1 us)
    }

    // a caliper below the accumulator's pressure: the outlet valve passes nothing back
    Hydraulics hydraulics;
    BrakeInputs inputs;
    pressurise(hydraulics, inputs, 0.5 * lpa_bar);
    hydraulics.circuits[Circuit::Front].lpa_cm3 = 1.0;
    Actuators valves{};
    close_inlets(valves);
    valves.wheel[kWheel].outlet_open_fraction = 1;
    CHECK_EQ(outflow_cm3_s(hydraulics, kWheel, inputs, valves), 0.0);
}

// The line pressure the solver finds is the one of two orifices in series: master -> USV (k_u) -> line -> the two
// open inlets (k_i each) -> the empty calipers. Mass conservation through the line, k_u sqrt(p_m - p_l) =
// 2 k_i sqrt(p_l), gives p_l = k_u^2 p_m / (k_u^2 + 4 k_i^2) and each caliper's flow k_i sqrt(p_l) (front: 82.1 bar of
// the master's 100, 16.9 cm^3/s each). The line starts at that pressure (its compliance charged), so what is measured
// is the solve, not the line's charging. Tolerance 0.5 %: the laminar term at the calipers' 82 bar and the USV's 18.
TEST(hydraulics_line_pressure_is_the_series_orifices_balance) {
    constexpr double kMasterBar = 100;
    const HydraulicParams params;

    for (Circuit circuit : kCircuits) {
        const double k_usv = params.usv_orifice_k;
        const double k_inlet = params.inlet_orifice_k[circuit];
        const double line_bar = k_usv * k_usv * kMasterBar / (k_usv * k_usv + 4 * k_inlet * k_inlet);
        const double caliper_flow = k_inlet * std::sqrt(line_bar);

        Hydraulics hydraulics;
        BrakeInputs inputs;
        inputs.master_bar = kMasterBar;
        hydraulics.circuits[circuit].line_bar = line_bar;
        hydraulics.circuits[circuit].line_cm3 = params.line_compliance_cm3_per_bar * line_bar;
        hydraulics.step(kInstantSeconds, inputs, Actuators{});

        CHECK(std::abs(hydraulics.circuits[circuit].line_bar / line_bar - 1) < 0.005);

        for (Wheel wheel : wheels_of(circuit)) {
            CHECK(std::abs(hydraulics.calipers[wheel].cm3 / kInstantSeconds / caliper_flow - 1) < 0.005);
        }
    }
}

// The proportional valves hold what their coil current says (ValveCharacteristic): an inlet at its current for
// 40 bar holds its caliper 40 bar under the line, and opens again when the line rises past that; a USV at its current
// for 50 bar lets the pump hold the line 50 bar over the master, relieving the pump's 3.4 cm^3/s back to the master
// past the hold (the orifice's (q / k)^2, 0.18 bar, more).
TEST(hydraulics_proportional_valves_hold_their_coil_currents_pressure) {
    constexpr double kInletHoldBar = 40;
    constexpr double kUsvHoldBar = 50;
    const HydraulicParams params;

    Hydraulics inlet_held;
    BrakeInputs inputs;
    inputs.master_bar = 100;
    Actuators valves{};
    valves.wheel[Wheel::RR].inlet_amps = params.inlet_valve[Wheel::RR].amps_for_bar(kInletHoldBar);
    run_ms(inlet_held, inputs, valves, 1000);
    CHECK(std::abs(inlet_held.calipers[Wheel::RR].bar - (100 - kInletHoldBar)) < 0.5);
    CHECK(std::abs(inlet_held.calipers[Wheel::RL].bar - 100) < 0.01);

    Hydraulics usv_held;
    BrakeInputs light;
    light.master_bar = 20;
    Actuators pumping{};
    close_inlets(pumping);
    pumping.circuit[Circuit::Front].usv_amps = params.usv[Circuit::Front].amps_for_bar(kUsvHoldBar);
    pumping.circuit[Circuit::Front].hsv_open_fraction = 1;
    pumping.pump_speed = 1;
    run_ms(usv_held, light, pumping, 1000);
    const double relief_bar = std::pow(params.pump_flow_cm3_s / params.usv_orifice_k, 2);
    CHECK(std::abs(usv_held.circuits[Circuit::Front].line_bar - (20 + kUsvHoldBar + relief_bar)) < 0.1);
}

// The pump empties the accumulator at its flow (3.4 cm^3/s, the line held near the master's 0 bar by the open USV, so
// the droop is nil): 2 cm^3 last 0.59 s, then there is nothing to deliver and the accumulator stays empty (never below
// zero). With the suction valve shut the pump draws nothing from the master, and what it pumped went back there.
TEST(hydraulics_pump_empties_the_accumulator_at_its_flow) {
    constexpr double kStartCm3 = 2.0;
    Hydraulics hydraulics;
    const HydraulicParams& params = hydraulics.params();
    hydraulics.circuits[Circuit::Rear].lpa_cm3 = kStartCm3;
    Actuators valves{};
    close_inlets(valves);
    valves.pump_speed = 1;

    run_ms(hydraulics, BrakeInputs{}, valves, 300);
    CHECK(std::abs(hydraulics.circuits[Circuit::Rear].lpa_cm3 - (kStartCm3 - params.pump_flow_cm3_s * 0.3)) < 0.005);

    run_ms(hydraulics, BrakeInputs{}, valves, 700);
    CHECK_EQ(hydraulics.circuits[Circuit::Rear].lpa_cm3, 0.0);
    CHECK(std::abs(hydraulics.circuits[Circuit::Rear].master_cm3 + kStartCm3) < 1e-6);
    // (the accumulator's 2 cm^3 were there before the master gave anything)
    CHECK(std::abs(circuit_volume(hydraulics, Circuit::Rear) - hydraulics.circuits[Circuit::Rear].master_cm3 -
                   kStartCm3) < 1e-9);
}

// A whole ABS-like stop: the pedal down, each wheel's valves cycling build / hold / dump out of phase,
// the pump returning what was dumped; per circuit, at every millisecond, the calipers, line and accumulator hold what
// the master gave, to round-off. Then the brake released: everything returns to the master.
TEST(hydraulics_fluid_is_conserved_over_an_abs_stop) {
    Hydraulics hydraulics;
    BrakeInputs inputs;
    inputs.pedal = 1;
    double worst_cm3 = 0;

    for (int ms = 0; ms < 5000; ms++) {
        Actuators valves{};
        valves.pump_speed = 1;

        for (Wheel wheel : kWheels) {
            const int phase =
                (ms + 17 * static_cast<int>(index_of(wheel))) % 60;  // 0..19 build, 20..39 hold, 40..59 dump

            if (phase >= 20) {
                valves.wheel[wheel].inlet_amps = kInletClosedAmps;
            }

            if (phase >= 40) {
                valves.wheel[wheel].outlet_open_fraction = phase < 45 ? 0.6 : 1.0;
            }
        }

        if (ms >= 4500) {
            inputs.pedal = 0;
        }

        hydraulics.step(kStepSeconds, inputs, valves);

        for (Circuit circuit : kCircuits) {
            worst_cm3 = std::max(
                worst_cm3, std::abs(circuit_volume(hydraulics, circuit) - hydraulics.circuits[circuit].master_cm3));
        }
    }

    CHECK(hydraulics.calipers[Wheel::FL].bar < 1);
    CHECK(worst_cm3 < 1e-9);
}

// The sub-steps are fine enough: a modulated stop (the pump on, each inlet and outlet in turn, the suction valves for
// a while, the release) comes out the same with finer ones, and the integration is of first order, so that what
// is left of the difference halves with the sub-step.
TEST(hydraulics_finer_sub_steps_follow_the_same_course) {
    constexpr int kSteps = 1500;
    constexpr int kReference = 16 * Hydraulics::kSubstepsPerMillisecond;
    const auto run = [&](int substeps) {
        Hydraulics hydraulics;
        std::vector<double> bars;
        for (int ms = 0; ms < kSteps; ms++) {
            Actuators valves{};
            const double master = ms < 1200 ? std::min(80.0, 0.8 * ms) : std::max(0.0, 80.0 - 0.8 * (ms - 1200));
            for (Wheel wheel : kWheels) {
                const int phase = (ms + 37 * int(wheel)) % 150;
                const bool modulates = ms >= 200 && ms < 1100;
                valves.wheel[wheel].inlet_amps = modulates && phase < 90 ? 2.0 : 0.0;
                valves.wheel[wheel].outlet_open_fraction = modulates && phase >= 10 && phase < 25 ? 1.0 : 0.0;
            }
            for (Circuit circuit : kCircuits) {
                const bool builds = ms >= 600 && ms < 800;
                valves.circuit[circuit].usv_amps = builds ? 1.0 : 0.0;
                valves.circuit[circuit].hsv_open_fraction = builds ? 1.0 : 0.0;
            }
            valves.pump_speed = ms >= 200 && ms < 1150 ? 0.7 : 0.0;
            hydraulics.step(kStepSeconds, BrakeInputs{.master_bar = master}, valves, substeps);
            for (Wheel wheel : kWheels) {
                bars.push_back(hydraulics.calipers[wheel].bar);
            }
        }
        return bars;
    };
    const std::vector<double> reference = run(kReference);
    const auto difference = [&](int substeps) {
        const std::vector<double> bars = run(substeps);
        double sum = 0;
        double largest = 0;
        for (size_t k = 0; k < bars.size(); k++) {
            sum += std::abs(bars[k] - reference[k]);
            largest = std::max(largest, std::abs(bars[k] - reference[k]));
        }
        return std::pair{sum / double(bars.size()), largest};
    };
    const auto [mean, largest] = difference(Hydraulics::kSubstepsPerMillisecond);
    const auto [finer_mean, finer_largest] = difference(2 * Hydraulics::kSubstepsPerMillisecond);

    CHECK(largest < 0.1);
    CHECK(finer_mean < 0.6 * mean);
    CHECK(finer_largest < 0.6 * largest);
}

// A caliper gives no more than it holds, also over a step so long that the outlet's flow at the start would
// empty it several times over (the caliper's volume is clamped at zero; what reaches the accumulator must be what left
// the caliper). Stepped coarsely, the hydraulics must still conserve their fluid.
TEST(hydraulics_coarse_steps_conserve_fluid_when_a_caliper_empties) {
    for (double step_s : {0.05, 0.5, 2.0}) {
        Hydraulics hydraulics;
        BrakeInputs inputs;
        pressurise(hydraulics, inputs, 100);
        const PerCircuit<double> before = {
            {circuit_volume(hydraulics, Circuit::Front), circuit_volume(hydraulics, Circuit::Rear)}};
        Actuators valves{};
        close_inlets(valves);

        for (Wheel wheel : kWheels) {
            valves.wheel[wheel].outlet_open_fraction = 1;
        }

        for (Circuit circuit : kCircuits) {
            valves.circuit[circuit].usv_amps = kUsvClosedAmps;
        }

        hydraulics.step(step_s, inputs, valves);

        for (Circuit circuit : kCircuits) {
            const double gained_from_master = hydraulics.circuits[circuit].master_cm3;
            CHECK(std::abs(circuit_volume(hydraulics, circuit) - before[circuit] - gained_from_master) < 1e-9);
        }

        for (Wheel wheel : kWheels) {
            CHECK(hydraulics.calipers[wheel].cm3 >= 0);
        }
    }
}

// Values the hydraulics cannot run with are refused, not turned into NaN. Without its
// linear stiffness a caliper's curve tops out at its take-up volume, and the pressure of any larger volume is not
// finite (Newton's method divides by a compliance that falls to nothing); a line without compliance divides by zero.
TEST(hydraulics_unusable_parameters_are_refused) {
    const HydraulicParams defaults;
    CHECK(defaults.unusable().empty());

    const CaliperCurve rigid{.takeup_cm3 = 0.30, .takeup_bar = 10, .stiffness_cm3_per_bar = 0};
    CHECK(!std::isfinite(rigid.pressure_bar(0.5, 100)));

    HydraulicParams no_stiffness;
    no_stiffness.caliper[Circuit::Rear] = rigid;
    CHECK(no_stiffness.unusable().find("caliper rear stiffness_cm3_per_bar") != std::string::npos);

    HydraulicParams stiff_line;
    CHECK(stiff_line.set("line_c", 0));
    CHECK(stiff_line.unusable().find("line_c 0") != std::string::npos);

    HydraulicParams gainless;
    CHECK(gainless.set_each("usv_gain", {0.004, 0}));
    CHECK(gainless.unusable().find("usv_gain") != std::string::npos);
}

namespace {

// Drive both circuits' isolation valves (USV) at the same coil current / open both suction valves (HSV) by the same
// fraction.
void set_usv_amps(Actuators& valves, double amps) {
    for (Circuit circuit : kCircuits) {
        valves.circuit[circuit].usv_amps = amps;
    }
}

void set_hsv(Actuators& valves, double open_fraction) {
    for (Circuit circuit : kCircuits) {
        valves.circuit[circuit].hsv_open_fraction = open_fraction;
    }
}

}  // namespace

// The circuits in order: built by the pump, held, a caliper dumped and its fluid returned, its inlet opened, the line
// relieved by the USV, and the pedal.
TEST(hydraulics_circuit_volumes) {
    Hydraulics hydraulics;
    BrakeInputs inputs;
    Actuators valves{};
    // pump with the suction valves open and the USVs at their currents for 190 bar: both circuits build
    const HydraulicParams valve_params;
    for (Circuit circuit : kCircuits) {
        valves.circuit[circuit].usv_amps = valve_params.usv[circuit].amps_for_bar(190);
    }

    set_hsv(valves, 1);
    valves.pump_speed = 1;
    int steps = 0;
    for (; steps < 4000 && hydraulics.circuits[Circuit::Front].line_bar < 185; steps++) {
        hydraulics.step(0.001, inputs, valves);
    }

    CHECK(steps > 1000 && steps < 2500);  // 0 -> 185 bar in the front circuit: about 1.5 s
    CHECK(hydraulics.calipers[Wheel::FL].bar > 180);
    CHECK(hydraulics.circuits[Circuit::Rear].line_bar >
          hydraulics.circuits[Circuit::Front].line_bar);  // the rear calipers take less volume
    run_ms(hydraulics, inputs, valves, 1000);
    CHECK(std::abs(hydraulics.circuits[Circuit::Rear].line_bar - 190) < 1);  // the USV relieves at its holding pressure
    // the pump stops: the trapped volume holds
    valves.pump_speed = 0;
    set_hsv(valves, 0);
    run_ms(hydraulics, inputs, valves, 200);
    const double held = hydraulics.circuits[Circuit::Front].line_bar;
    run_ms(hydraulics, inputs, valves, 1000);
    CHECK(std::abs(hydraulics.circuits[Circuit::Front].line_bar - held) < 0.01);
    // FL's inlet closed and FL dumped through its outlet: the LPA (2.5 cm^3) takes the caliper's 1.9 cm^3 and the
    // caliper falls to the LPA's spring pressure; with the pump it goes back into the circuit
    valves.wheel[Wheel::FL].inlet_amps = 1.8;
    valves.wheel[Wheel::FL].outlet_open_fraction = 1;
    run_ms(hydraulics, inputs, valves, 300);
    CHECK(hydraulics.calipers[Wheel::FL].bar > 5 && hydraulics.calipers[Wheel::FL].bar < 8);
    CHECK(hydraulics.circuits[Circuit::Front].lpa_cm3 > 1.5 && hydraulics.circuits[Circuit::Front].lpa_cm3 < 2.5);
    valves.pump_speed = 1;
    run_ms(hydraulics, inputs, valves, 1500);
    CHECK(hydraulics.calipers[Wheel::FL].bar < 6);
    CHECK(hydraulics.circuits[Circuit::Front].line_bar > 185);
    CHECK(hydraulics.calipers[Wheel::FR].bar > 185);
    // then the inlet opened: the circuit's pressure falls as the volume spreads (no ideal
    // source)
    valves.pump_speed = 0;
    valves.wheel[Wheel::FL].outlet_open_fraction = 0;
    valves.wheel[Wheel::FL].inlet_amps = 0;
    run_ms(hydraulics, inputs, valves, 300);
    CHECK(hydraulics.circuits[Circuit::Front].line_bar < 150);
    CHECK(std::abs(hydraulics.calipers[Wheel::FL].bar - hydraulics.calipers[Wheel::FR].bar) < 1);
    // volume: the calipers, the line and the LPA hold what the pump drew from the master
    const double volume = circuit_volume(hydraulics, Circuit::Front);
    CHECK(std::abs(volume - hydraulics.circuits[Circuit::Front].master_cm3) < 1e-6);
    // the USV relieves to its holding pressure above the master
    valves.circuit[Circuit::Front].usv_amps = valve_params.usv[Circuit::Front].amps_for_bar(60);
    run_ms(hydraulics, inputs, valves, 500);
    CHECK(std::abs(hydraulics.circuits[Circuit::Front].line_bar - 60) < 1);
    // the pedal: the master feeds the circuit through the open USV
    valves.circuit[Circuit::Front].usv_amps = 0;
    inputs.pedal = 0.5;
    run_ms(hydraulics, inputs, valves, 500);
    CHECK(std::abs(hydraulics.calipers[Wheel::FL].bar - 80) < 0.5);
}

// Overrides by name and the USV seat leak: the holding
// pressure follows the characteristic given, a leaking seat bleeds the held line into the
// master, a tight one holds it
TEST(hydraulics_overrides_and_seat_leak) {
    HydraulicParams params;
    CHECK(params.set("usv_i0", 0.6));
    CHECK(params.set("usv_gain", 0.002));
    CHECK(params.set("k_inlet", 1.0));
    CHECK(!params.set("no_such_key", 1));
    CHECK(params.usv[Circuit::Front].start_amps == 0.6);
    CHECK(params.usv[Circuit::Rear].start_amps == 0.6);
    CHECK(params.usv[Circuit::Rear].amps_per_bar == 0.002);
    CHECK(params.inlet_orifice_k[Circuit::Front] == 1.0);
    CHECK(params.inlet_orifice_k[Circuit::Rear] == 1.0);
    Hydraulics hydraulics(params);
    CHECK(std::abs(hydraulics.usv_hold_bar(Circuit::Front, 0.8) - 100) < 1e-9);  // (0.8 - 0.6) / 0.002
    // build 150 bar with the pump against the USV set to hold it, then stop the pump
    BrakeInputs inputs;
    Actuators valves{};
    set_usv_amps(valves, 0.6 + 0.002 * 150);
    set_hsv(valves, 1);
    valves.pump_speed = 1;
    run_ms(hydraulics, inputs, valves, 5000);
    CHECK(std::abs(hydraulics.circuits[Circuit::Front].line_bar - 150) < 1);
    valves.pump_speed = 0;
    set_hsv(valves, 0);
    run_ms(hydraulics, inputs, valves, 100);
    const double held = hydraulics.circuits[Circuit::Front].line_bar;
    run_ms(hydraulics, inputs, valves, 200);
    CHECK(std::abs(hydraulics.circuits[Circuit::Front].line_bar - held) < 0.01);  // tight: holds
    // a particle in the front seat: the front circuit falls toward the
    // master (0 bar), the rear one holds
    const double rear = hydraulics.circuits[Circuit::Rear].line_bar;
    hydraulics.injected_seat_leak_k[Circuit::Front] = 0.1;
    run_ms(hydraulics, inputs, valves, 500);
    CHECK(hydraulics.circuits[Circuit::Front].line_bar < held - 10);
    CHECK(hydraulics.circuits[Circuit::Front].line_bar > 0);
    CHECK(std::abs(hydraulics.circuits[Circuit::Rear].line_bar - rear) < 0.01);
    CHECK(std::abs(hydraulics.calipers[Wheel::FL].bar - hydraulics.circuits[Circuit::Front].line_bar) <
          1);  // the wheels (inlets open) with it
    // the volume that left went back into the master
    const double volume = circuit_volume(hydraulics, Circuit::Front);
    CHECK(std::abs(volume - hydraulics.circuits[Circuit::Front].master_cm3) < 1e-6);
    // a static leak (HydraulicParams::seat_leak_k) acts the same
    HydraulicParams leak_params;
    leak_params.seat_leak_k[Circuit::Rear] = 0.1;
    Hydraulics leaky(leak_params);
    set_usv_amps(valves, 1.0);
    set_hsv(valves, 1);
    valves.pump_speed = 1;
    run_ms(leaky, inputs, valves, 3000);
    valves.pump_speed = 0;
    set_hsv(valves, 0);
    run_ms(leaky, inputs, valves, 100);
    const double front_held = leaky.circuits[Circuit::Front].line_bar;
    const double rear_held = leaky.circuits[Circuit::Rear].line_bar;
    run_ms(leaky, inputs, valves, 500);
    CHECK(std::abs(leaky.circuits[Circuit::Front].line_bar - front_held) < 0.01);
    CHECK(leaky.circuits[Circuit::Rear].line_bar < rear_held - 10);
}

// Characteristics per valve (HydraulicParams::set_each): each USV holds what its
// own characteristic gives, each inlet valve its own
TEST(hydraulics_per_valve_characteristics) {
    HydraulicParams params;
    CHECK(params.set_each("usv_gain", {0.004, 0.002}));
    CHECK(params.set_each("inlet_i0", {0.15, 0.15, 0.3, 0.15}));
    CHECK(!params.set_each("usv_gain", {0.004}));  // wrong number of values
    CHECK(!params.set_each("inlet_gain", {1, 2}));
    CHECK(!params.set_each("k_usv", {1, 2}));
    Hydraulics hydraulics(params);
    CHECK(std::abs(hydraulics.usv_hold_bar(Circuit::Front, 0.8) - 100) < 1e-9);
    CHECK(std::abs(hydraulics.usv_hold_bar(Circuit::Rear, 0.8) - 200) < 1e-9);
    CHECK(std::abs(hydraulics.inlet_hold_bar(Wheel::FR, 0.35) - 100) < 1e-9);
    CHECK(std::abs(hydraulics.inlet_hold_bar(Wheel::RL, 0.35) - 25) < 1e-9);
    // build with the pump against both USVs at 0.8 A: the front holds 100 bar, the rear 200
    BrakeInputs inputs;
    Actuators valves{};
    set_usv_amps(valves, 0.8);
    set_hsv(valves, 1);
    valves.pump_speed = 1;
    run_ms(hydraulics, inputs, valves, 6000);
    CHECK(std::abs(hydraulics.circuits[Circuit::Front].line_bar - 100) < 2);
    CHECK(std::abs(hydraulics.circuits[Circuit::Rear].line_bar - 200) < 3);
    // a characteristic table: nothing below the first point, linear between, the last segment
    // extended; one valve's own table leaves the others linear
    HydraulicParams curve_params;
    CHECK(curve_params.set_curve("usv_curve", 1, {{400, 0}, {880, 120}, {1480, 170}}));
    CHECK(!curve_params.set_curve("usv_curve", 2, {{400, 0}}));             // no such circuit
    CHECK(!curve_params.set_curve("usv_curve", 0, {{500, 0}, {400, 10}}));  // not increasing
    CHECK(!curve_params.set_curve("k_usv", 0, {{400, 0}}));                 // not a curve parameter
    Hydraulics usv_curved(curve_params);
    CHECK(usv_curved.usv_hold_bar(Circuit::Rear, 0.3) == 0);
    CHECK(std::abs(usv_curved.usv_hold_bar(Circuit::Rear, 0.64) - 60) < 1e-9);
    CHECK(std::abs(usv_curved.usv_hold_bar(Circuit::Rear, 1.18) - 145) < 1e-9);
    CHECK(std::abs(usv_curved.usv_hold_bar(Circuit::Rear, 1.78) - 195) < 1e-9);
    CHECK_EQ(usv_curved.usv_hold_bar(Circuit::Front, 0.8),
             HydraulicParams{}.usv[Circuit::Front].hold_bar(0.8));  // the front USV keeps its own
    CHECK(curve_params.set_curve("inlet_curve", -1, {{150, 0}, {650, 250}}));
    Hydraulics inlet_curved(curve_params);
    CHECK(std::abs(inlet_curved.inlet_hold_bar(Wheel::RR, 0.4) - 125) < 1e-9);
}

// A brake's torque is its own factor times its caliper's pressure; the factors are set for all wheels or for each.
TEST(hydraulics_brake_torque_follows_the_caliper) {
    HydraulicParams params;
    CHECK(params.set_each("brake_torque_nm_per_bar", {19, 18, 11, 10}));
    Hydraulics hydraulics(params);
    hydraulics.calipers[Wheel::FL].bar = 50;
    hydraulics.calipers[Wheel::RL].bar = 20;
    CHECK_EQ(hydraulics.brake_torque(Wheel::FL), 950.0);
    CHECK_EQ(hydraulics.brake_torque(Wheel::FR), 0.0);
    CHECK_EQ(hydraulics.brake_torque(Wheel::RL), 220.0);

    CHECK(params.set("brake_torque_nm_per_bar", 12));
    for (const Wheel wheel : kWheels) {
        CHECK_EQ(params.brake_torque_nm_per_bar[wheel], 12.0);
    }
}

// Unusable parameters do not make a Hydraulics.
TEST(hydraulics_refuse_unusable_parameters) {
    HydraulicParams params;
    params.line_compliance_cm3_per_bar = 0;
    bool refused = false;
    try {
        const Hydraulics hydraulics(params);
    } catch (const std::invalid_argument& error) {
        refused = std::string(error.what()).find("line_c") != std::string::npos;
    }

    CHECK(refused);
}

// Each key sets its own field, for every wheel or axle in its place, and a linear law's key puts the table away.
TEST(hydraulics_each_key_sets_its_own_field) {
    HydraulicParams params;
    CHECK(params.set_each("k_inlet", {1, 2}));
    CHECK(params.set_each("k_outlet", {3, 4}));
    CHECK(params.set_each("inlet_i0", {0.1, 0.2, 0.3, 0.4}));
    CHECK(params.set_each("inlet_gain", {0.001, 0.002, 0.003, 0.004}));
    CHECK(params.set_each("usv_i0", {0.5, 0.6}));
    CHECK(params.set_each("usv_gain", {0.005, 0.006}));
    CHECK(params.set_each("brake_torque_nm_per_bar", {11, 12, 13, 14}));

    for (const Circuit circuit : kCircuits) {
        const double i = static_cast<double>(index_of(circuit));
        CHECK_EQ(params.inlet_orifice_k[circuit], 1 + i);
        CHECK_EQ(params.outlet_orifice_k[circuit], 3 + i);
        CHECK(std::abs(params.usv[circuit].hold_bar(0.5 + 0.1 * i + 10 * (0.005 + 0.001 * i)) - 10) < 1e-9);
    }
    for (const Wheel wheel : kWheels) {
        const double i = static_cast<double>(index_of(wheel));
        CHECK_EQ(params.brake_torque_nm_per_bar[wheel], 11 + i);
        CHECK(std::abs(params.inlet_valve[wheel].hold_bar(0.1 * (i + 1) + 10 * 0.001 * (i + 1)) - 10) < 1e-9);
    }
}

// A closed inlet valve lets a caliper above the line back through its check valve, at the check valve's own orifice.
TEST(hydraulics_check_valve_has_its_own_orifice) {
    constexpr double kShortStep = 1e-5;
    Hydraulics hydraulics;
    BrakeInputs inputs;
    pressurise(hydraulics, inputs, 100);
    inputs.master_bar = 0;
    for (const Circuit circuit : kCircuits) {
        hydraulics.circuits[circuit].line_bar = 0;
        hydraulics.circuits[circuit].line_cm3 = 0;
    }
    const PerWheel<CaliperState> before = hydraulics.calipers;
    Actuators valves{};
    close_inlets(valves);

    hydraulics.step(kShortStep, inputs, valves, 1);

    const HydraulicParams& params = hydraulics.params();
    for (const Wheel wheel : kWheels) {
        const double drop = before[wheel].bar - hydraulics.circuits[circuit_of(wheel)].line_bar;
        const double expected = params.inlet_check_orifice_k * drop / std::sqrt(drop + params.orifice_laminar_bar);
        const double flow = (before[wheel].cm3 - hydraulics.calipers[wheel].cm3) / kShortStep;
        CHECK(drop > 50);
        CHECK(std::abs(flow - expected) < 1e-4 * expected);
    }
}

// The pump takes what the accumulator still has and only the rest of its capacity from the master; a motor speed past
// full gives no more than full.
TEST(hydraulics_pump_shares_its_capacity_between_accumulator_and_master) {
    for (const double speed : {1.0, 1.5}) {
        Hydraulics hydraulics;
        BrakeInputs inputs;
        pressurise(hydraulics, inputs, 50);
        Actuators valves{};
        close_inlets(valves);
        valves.pump_speed = speed;
        for (const Circuit circuit : kCircuits) {
            valves.circuit[circuit] = {.usv_amps = kUsvClosedAmps, .hsv_open_fraction = 1};
            hydraulics.circuits[circuit].lpa_cm3 = 0.001;
        }

        hydraulics.step(kStepSeconds, inputs, valves, 1);

        const HydraulicParams& params = hydraulics.params();
        const double capacity_cm3 = params.pump_flow_cm3_s * (1 - 50 / params.pump_stall_bar) * kStepSeconds;
        for (const Circuit circuit : kCircuits) {
            CHECK_EQ(hydraulics.circuits[circuit].lpa_cm3, 0.0);
            CHECK(std::abs(hydraulics.circuits[circuit].master_cm3 - (capacity_cm3 - 0.001)) < 1e-9);
        }
    }
}

// A caliper that empties within one step both ways, into the accumulator and back to the line, gives no more than it
// held.
TEST(hydraulics_a_caliper_emptied_both_ways_makes_no_fluid) {
    Hydraulics hydraulics;
    BrakeInputs inputs;
    pressurise(hydraulics, inputs, 100);
    inputs.master_bar = 0;
    PerCircuit<double> before{};
    Actuators valves{};
    for (const Circuit circuit : kCircuits) {
        hydraulics.circuits[circuit].line_bar = 0;
        hydraulics.circuits[circuit].line_cm3 = 0;
        before[circuit] = circuit_volume(hydraulics, circuit);
        valves.circuit[circuit].usv_amps = kUsvClosedAmps;
    }
    for (const Wheel wheel : kWheels) {
        valves.wheel[wheel].outlet_open_fraction = 1;
    }

    hydraulics.step(0.5, inputs, valves, 1);

    for (const Circuit circuit : kCircuits) {
        const double gained_from_master = hydraulics.circuits[circuit].master_cm3;
        CHECK(std::abs(circuit_volume(hydraulics, circuit) - before[circuit] - gained_from_master) < 1e-9);
    }
}

// ... and with the USV open and the pedal let go, the line gives the master no more than it gets. (To 1e-6 cm3: the
// line's pressure is solved to a width.)
TEST(hydraulics_coarse_steps_with_the_usv_open_make_no_fluid) {
    for (const double step_s : {0.001, 0.02, 0.1, 0.5}) {
        Hydraulics hydraulics;
        BrakeInputs inputs;
        pressurise(hydraulics, inputs, 100);
        inputs.master_bar = 0;
        PerCircuit<double> before{};
        Actuators valves{};
        for (const Circuit circuit : kCircuits) {
            before[circuit] = circuit_volume(hydraulics, circuit) - hydraulics.circuits[circuit].master_cm3;
        }
        for (const Wheel wheel : kWheels) {
            valves.wheel[wheel].outlet_open_fraction = 1;
        }

        for (double t = 0; t < 0.5; t += step_s) {
            hydraulics.step(step_s, inputs, valves, 1);
            for (const Circuit circuit : kCircuits) {
                const double made =
                    circuit_volume(hydraulics, circuit) - hydraulics.circuits[circuit].master_cm3 - before[circuit];
                CHECK(std::abs(made) < 1e-6);
            }
        }
    }
}

TEST(hydraulics_init_lets_all_pressure_go) {
    Hydraulics hydraulics;
    BrakeInputs inputs;
    pressurise(hydraulics, inputs, 100);
    hydraulics.circuits[Circuit::Front].lpa_cm3 = 1;
    hydraulics.step(kStepSeconds, inputs, {});
    hydraulics.injected_seat_leak_k[Circuit::Rear] = 0.25;

    hydraulics.init();

    for (const Circuit circuit : kCircuits) {
        const CircuitState& state = hydraulics.circuits[circuit];
        CHECK_EQ(state.line_bar + state.line_cm3 + state.lpa_cm3 + std::abs(state.master_cm3), 0.0);
    }
    for (const Wheel wheel : kWheels) {
        CHECK_EQ(hydraulics.calipers[wheel].bar + hydraulics.calipers[wheel].cm3, 0.0);
    }
    CHECK_EQ(hydraulics.master_bar, 0.0);
    CHECK_EQ(hydraulics.injected_seat_leak_k[Circuit::Rear], 0.25);
}
