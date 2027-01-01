// The trailer on the tow hitch: no trailer changes nothing, its tongue weight loads the car's rear axle, a straight run
// stays straight, and the sway after a steering pulse dies out below the critical speed and grows above it, at the
// frequency a caravan sways at.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "caravan.h"
#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// The run after a steering pulse at `kmh` (the wheel to 20 deg for 0.3 s, then held straight, the speed held by the
// drive torque): the articulation's peak per half-wave (deg, absolute) and the half-waves' lengths (s).
struct Sway {
    std::vector<double> peaks_deg;
    std::vector<double> half_periods_s;
};

constexpr int kPulseMs = 300;

void step_with_pulse(Car& car, Drive& in, int ms, double kmh) {
    in.steer_deg = ms < kPulseMs ? 20 : 0;
    in.drive_torque_nm = std::clamp(150 + 4000 * (kmh / 3.6 - car.state.body.vx), 0.0, 2400.0);
    car.step(0.001, in);
}

Sway sway_after_a_pulse(const VehicleParams& params, double kmh, double seconds) {
    Car car(params);
    car.init(kmh);
    Drive in;
    Sway sway;
    double last_sign = 0;
    double peak = 0;
    double last_cross_s = -1;

    for (int ms = 0; ms < static_cast<int>(seconds * 1000); ms++) {
        step_with_pulse(car, in, ms, kmh);
        const double theta_deg = car.state.trailer.articulation_rad * 180 / std::numbers::pi;
        const double sign = theta_deg > 0 ? 1 : -1;

        if (ms > kPulseMs && last_sign != 0 && sign != last_sign) {
            const double t = ms / 1000.0;
            if (last_cross_s >= 0) {
                sway.peaks_deg.push_back(peak);
                sway.half_periods_s.push_back(t - last_cross_s);
            }
            last_cross_s = t;
            peak = 0;
        }

        last_sign = sign;
        peak = std::max(peak, std::abs(theta_deg));
    }

    return sway;
}

// The mean growth of the articulation per half-wave over half-waves 2..6 (after the pulse's own response)
double growth_per_half_wave(const Sway& sway) {
    CHECK(sway.peaks_deg.size() >= 7);
    return std::pow(sway.peaks_deg[6] / sway.peaks_deg[2], 1.0 / 4);
}

}  // namespace

// A trailer of no mass is no trailer: the car's run is the same to the bit with the other trailer values set.
TEST(trailer_none_changes_nothing) {
    VehicleParams massless = with_caravan();
    massless.trailer.mass_kg = 0;
    Car without(e92_m3());
    Car with(massless);
    without.init(100);
    with.init(100);
    Drive in;

    for (int ms = 0; ms < 3000; ms++) {
        in.steer_deg = ms < 500 ? 30 : 0;
        without.step(0.001, in);
        with.step(0.001, in);
    }

    CHECK_EQ(with.state.body.yaw_rate, without.state.body.yaw_rate);
    CHECK_EQ(with.state.body.vy, without.state.body.vy);
    CHECK_EQ(with.state.body.vx, without.state.body.vx);
    CHECK_EQ(with.state.trailer.articulation_rad, 0.0);
}

// The tongue weight m g (b - a) / b rests on the hitch, 1.07 m behind the rear axle: the rear axle carries it with its
// lever about the front axle, (L + e) / L, and the front axle loses e / L of it.
TEST(trailer_tongue_weight_loads_the_rear_axle) {
    const VehicleParams p = with_caravan(0.06);
    Car alone(e92_m3());
    Car towing(p);
    alone.init(0);
    towing.init(0);
    alone.step(0.001, Drive{});
    towing.step(0.001, Drive{});

    const double tongue_n = p.trailer.mass_kg * kStandardGravity * 0.06;
    const double behind_rear_axle_m = p.hitch_behind_cg_m - (p.wheelbase_m - p.cg_to_front_axle_m);
    const double front_change_n = 2 * (towing.state.tyre[Wheel::FL].load_n - alone.state.tyre[Wheel::FL].load_n);
    const double rear_change_n = 2 * (towing.state.tyre[Wheel::RL].load_n - alone.state.tyre[Wheel::RL].load_n);
    CHECK(std::abs(front_change_n + tongue_n * behind_rear_axle_m / p.wheelbase_m) < 1);
    CHECK(std::abs(rear_change_n - tongue_n * (p.wheelbase_m + behind_rear_axle_m) / p.wheelbase_m) < 1);
    CHECK(std::abs(front_change_n + rear_change_n - tongue_n) < 1);
}

// Straight on with the wheel straight the trailer trails straight: nothing pushes it sideways.
TEST(trailer_straight_run_stays_straight) {
    Car car(with_caravan());
    car.init(120);
    Drive in;

    for (int ms = 0; ms < 5000; ms++) {
        in.drive_torque_nm = 250;
        car.step(0.001, in);
    }

    CHECK_EQ(car.state.trailer.articulation_rad, 0.0);
    CHECK_EQ(car.state.trailer.hitch_lateral_n, 0.0);
    CHECK_EQ(car.state.body.yaw_rate, 0.0);
}

// The sway's damping falls with the speed: below the critical speed (about 108 km/h for this caravan) a sway dies out,
// above it it grows by itself, at the frequency of a caravan's sway (0.5 to 1 Hz: half-waves of 0.5 to 1 s), with the
// steering wheel held straight.
TEST(trailer_sway_decays_below_and_grows_above_the_critical_speed) {
    const Sway slow = sway_after_a_pulse(with_caravan(), 95, 12);
    const Sway fast = sway_after_a_pulse(with_caravan(), 115, 8);
    CHECK(growth_per_half_wave(slow) < 0.95);
    CHECK(growth_per_half_wave(fast) > 1.1);

    for (const Sway* sway : {&slow, &fast}) {
        for (size_t i = 1; i < 6; i++) {
            CHECK(sway->half_periods_s[i] > 0.5 && sway->half_periods_s[i] < 1.0);
        }
    }
}

// More weight on the hitch (its centre of gravity further ahead of the axle) is the remedy: at the same 115 km/h the
// caravan with 6 % on the hitch sways less and its sway dies out.
TEST(trailer_tongue_weight_stabilises_the_sway) {
    const double light = growth_per_half_wave(sway_after_a_pulse(with_caravan(0.01), 115, 8));
    const double loaded = growth_per_half_wave(sway_after_a_pulse(with_caravan(0.06), 115, 12));
    CHECK(loaded < light);
    CHECK(loaded < 1);
}

// The trailer's state is in the vehicle's: a run carried into another car in the middle of a sway goes on the same.
TEST(trailer_state_carries_over) {
    Car first(with_caravan());
    first.init(115);
    Drive in;

    for (int ms = 0; ms < 2000; ms++) {
        step_with_pulse(first, in, ms, 115);
    }

    Car second(with_caravan());
    second.state = first.state;
    CHECK(std::abs(second.state.trailer.articulation_rad) > 0.01);
    Drive in_second = in;

    for (int ms = 2000; ms < 3000; ms++) {
        step_with_pulse(first, in, ms, 115);
        step_with_pulse(second, in_second, ms, 115);
    }

    CHECK_EQ(second.state.trailer.articulation_rad, first.state.trailer.articulation_rad);
    CHECK_EQ(second.state.body.yaw_rate, first.state.body.yaw_rate);
}
