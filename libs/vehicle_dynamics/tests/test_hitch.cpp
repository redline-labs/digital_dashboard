// The hitch and the trailer's axle: cruising, standing on a slope, and single sub-steps against the overrun device's
// law, the friction circle and Newton's laws.
#include <algorithm>
#include <cmath>

#include "caravan.h"
#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

// Cruising at a steady speed the drawbar pulls the trailer with its rolling resistance alone: drawn out to its stop,
// its brakes off. The axle carries the static share of the weight less the tongue weight's change the pull at the
// hitch's height makes, z_h P / b: P = f m g (a / b) / (1 + f z_h / b). The stop's buffer takes the pull and the return
// spring's preload K_A: compressed by (K_A + P) / k_e.
TEST(trailer_cruising_pulls_only_its_rolling_resistance) {
    const VehicleParams p = with_caravan();
    Car car(p);
    car.init(80);
    Drive in;

    for (int ms = 0; ms < 20000; ms++) {
        in.drive_torque_nm = std::clamp(150 + 4000 * (80 / 3.6 - car.state.body.vx), 0.0, 2400.0);
        car.step(0.001, in);
    }

    const double f = p.trailer.rolling_resistance;
    const double b = p.trailer.hitch_to_axle_m;
    const double expected_n =
        f * p.trailer.mass_kg * kStandardGravity * (p.trailer.hitch_to_cg_m / b) / (1 + f * p.hitch_height_m / b);
    CHECK(std::abs(car.state.body.vx - 80 / 3.6) < 0.01);
    CHECK(std::abs(car.state.trailer.hitch_longitudinal_n - expected_n) < 0.01 * expected_n);
    CHECK(std::abs(car.state.trailer.axle_longitudinal_n + expected_n) < 0.01 * expected_n);
    const double compressed_m = (p.trailer.overrun_threshold * p.trailer.mass_kg * kStandardGravity + expected_n) /
                                p.trailer.overrun_stop_n_per_m;
    CHECK(std::abs(car.state.trailer.overrun_stroke_m + compressed_m) < 0.01 * compressed_m);
}

// A car held at rest by its brakes on a 10 % downhill holds its trailer: unbraked, the hitch pushes it with the
// trailer's pull down the slope less at most its rolling resistance's hold; braked, the push applies the trailer's
// brakes and they take a share. Nothing moves.
TEST(trailer_held_at_rest_on_a_slope) {
    for (const VehicleParams& p : {with_caravan(), unbraked(with_caravan())}) {
        Car car(p);
        car.init(0);
        Drive in;
        in.brake_bar = 60;
        in.slope = -0.1;
        in.drive_torque_nm = 0;

        for (int ms = 0; ms < 5000; ms++) {
            car.step(0.001, in);
        }

        const double sin_slope = std::sin(std::atan(0.1));
        const double cos_slope = std::cos(std::atan(0.1));
        const double pull_n = p.trailer.mass_kg * kStandardGravity * sin_slope;
        const double rolling_n = p.trailer.rolling_resistance * p.trailer.mass_kg * kStandardGravity * cos_slope *
                                 p.trailer.hitch_to_cg_m / p.trailer.hitch_to_axle_m;
        CHECK(std::abs(car.state.body.vx) < 1e-9);  // at rest on its tyres' carcasses
        CHECK(std::abs(trailer_speed(car)) < 1e-9);
        // the hitch and the trailer's wheels hold the pull between them
        CHECK(std::abs(-car.state.trailer.hitch_longitudinal_n - car.state.trailer.axle_longitudinal_n - pull_n) < 1);

        if (p.trailer.braked == 0) {
            // (how the two share it is the history's: the hold is statically indeterminate, the car settling on its
            // tyres' carcasses as the trailer's wheels stop; they hold no more than their rolling resistance)
            CHECK(std::abs(car.state.trailer.axle_longitudinal_n) <= rolling_n * 1.001);
            CHECK(-car.state.trailer.hitch_longitudinal_n >= pull_n - rolling_n - 1);
        } else {
            CHECK(-car.state.trailer.hitch_longitudinal_n < pull_n - rolling_n);
        }
    }
}

namespace {

// One sub-step of the trailer from a state the test lays down, the tyres' forces on the car whatever they are.
struct HitchStep {
    VehicleParams params;
    VehicleState before;
    VehicleState after;
};

HitchStep step_once(const VehicleParams& params, const VehicleState& from, const VehicleInputs& in, double h) {
    Vehicle vehicle(params);
    vehicle.set_state(from);
    vehicle.step(h, in, 1);
    return {.params = params, .before = from, .after = vehicle.state()};
}

VehicleState rolling_at(const VehicleParams& params, double speed_m_s) {
    Vehicle vehicle(params);
    vehicle.init(std::abs(speed_m_s) * 3.6);
    VehicleState state = vehicle.state();
    state.body.vx = speed_m_s;
    for (double& omega : state.omega_rad_s.items) {
        omega = std::copysign(omega, speed_m_s);
    }
    return state;
}

// The push that holds the stroke: the threshold up to the shoes' clearance, then rising to the full push.
double holding_push_n(const TrailerParams& t, double stroke_m) {
    const double share = (stroke_m - t.overrun_free_stroke_m) / (t.overrun_stroke_m - t.overrun_free_stroke_m);
    return (t.overrun_threshold + (t.overrun_full_push - t.overrun_threshold) * share) * t.mass_kg * kStandardGravity;
}

}  // namespace

// Over a sub-step the drawbar's push is what holds the stroke at its end plus the damper's force at its end rate: the
// damper's two rates are the push in and the pull out at a whole stroke per second, less and plus the return spring.
TEST(trailer_overrun_damper_has_a_rate_each_way) {
    constexpr double kStep = 1e-4;
    const VehicleParams p = with_caravan();
    const TrailerParams& t = p.trailer;
    const double weight_n = t.mass_kg * kStandardGravity;
    const double test_speed = t.overrun_stroke_m / 1.0;

    for (const double rate : {0.02, -0.02}) {
        VehicleState from = rolling_at(p, 25);
        from.trailer.overrun_stroke_m = 0.06;
        from.trailer.overrun_stroke_rate = rate;
        const TrailerState after = step_once(p, from, {}, kStep).after.trailer;
        const double damper =
            (rate > 0 ? t.overrun_push_in - t.overrun_threshold : t.overrun_pull_out + t.overrun_threshold) * weight_n /
            test_speed;
        const double push_n = holding_push_n(t, after.overrun_stroke_m) + damper * after.overrun_stroke_rate;
        CHECK(after.overrun_stroke_rate * rate > 0);  // still moving the same way
        CHECK(std::abs(-after.hitch_longitudinal_n - push_n) < 1e-6 * weight_n);
    }
}

// The axle's force along the road: forwards its rolling resistance and the overrun brake's, the ratio times the push
// past the threshold, but no more than the road holds (the mean of the rear wheels' friction); backwards the brakes are
// released and the rolling resistance pulls forwards.
TEST(trailer_axle_brakes_forwards_up_to_the_grip_and_not_backwards) {
    const VehicleParams p = with_caravan();
    const TrailerParams& t = p.trailer;
    const double axle_load_n = t.mass_kg * kStandardGravity * t.hitch_to_cg_m / t.hitch_to_axle_m;
    const double rolling_n = t.rolling_resistance * axle_load_n;
    const double brake_n =
        t.overrun_ratio * (holding_push_n(t, 0.06) - t.overrun_threshold * t.mass_kg * kStandardGravity);
    VehicleInputs dry;
    VehicleInputs slippery;
    slippery.mu[Wheel::RL] = 0.05;
    slippery.mu[Wheel::RR] = 0.15;

    auto axle_force_n = [&](double speed_m_s, const VehicleInputs& in) {
        VehicleState from = rolling_at(p, speed_m_s);
        from.trailer.overrun_stroke_m = 0.06;
        return step_once(p, from, in, 1e-4).after.trailer.axle_longitudinal_n;
    };
    CHECK(brake_n > 0.15 * axle_load_n);
    CHECK(std::abs(axle_force_n(20, dry) + rolling_n + brake_n) < 1e-6 * axle_load_n);
    CHECK(std::abs(axle_force_n(20, slippery) + rolling_n + 0.1 * axle_load_n) < 1e-6 * axle_load_n);
    CHECK(std::abs(axle_force_n(-5, dry) - rolling_n) < 1e-6 * axle_load_n);
}

// Newton's laws for a trailer swung out at 0.5 rad, turning, its brakes already pulling: the change of its centre of
// gravity's velocity (with the drawbar rigid) is what the hitch's and the axle's forces give; the axle slides, so that
// its side force and its braking together are the road's grip; and the tongue weight's change balances the moments
// about the axle.
TEST(trailer_swung_out_obeys_newton_and_the_friction_circle) {
    constexpr double kStep = 1e-6;
    VehicleParams p = unbraked(with_caravan(0.3));
    p.trailer.cornering_stiffness_n_per_rad = 400000;
    const TrailerParams& t = p.trailer;
    VehicleState from = rolling_at(p, 20);
    from.body.yaw_rate = 0.2;
    from.trailer.articulation_rad = 0.5;
    from.trailer.articulation_rate = 0.3;
    from.trailer.axle_longitudinal_n = -6000;
    const HitchStep step = step_once(p, from, {}, kStep);

    // the centre of gravity's velocity in the trailer's axes, which turn at its yaw rate
    struct Velocity {
        double along;
        double across;
        double yaw_rate;
    };
    auto velocity = [&](const VehicleState& state) {
        const double s = std::sin(state.trailer.articulation_rad);
        const double c = std::cos(state.trailer.articulation_rad);
        const double hitch_vy = state.body.vy - p.hitch_behind_cg_m * state.body.yaw_rate;
        const double yaw_rate = state.body.yaw_rate + state.trailer.articulation_rate;
        return Velocity{.along = state.body.vx * c + hitch_vy * s,
                        .across = -state.body.vx * s + hitch_vy * c - t.hitch_to_cg_m * yaw_rate,
                        .yaw_rate = yaw_rate};
    };
    const Velocity v0 = velocity(step.before);
    const Velocity v1 = velocity(step.after);
    const double along_accel = (v1.along - v0.along) / kStep - v0.yaw_rate * v0.across;
    const double across_accel = (v1.across - v0.across) / kStep + v0.yaw_rate * v0.along;
    const double yaw_accel = (v1.yaw_rate - v0.yaw_rate) / kStep;

    const TrailerState& after = step.after.trailer;
    const double weight_n = t.mass_kg * kStandardGravity;
    CHECK(std::abs(t.mass_kg * along_accel - after.hitch_longitudinal_n - after.axle_longitudinal_n) < 1e-3 * weight_n);
    const double axle_side_n = t.mass_kg * across_accel - after.hitch_lateral_n;
    const double behind_cg_m = t.hitch_to_axle_m - t.hitch_to_cg_m;
    CHECK(std::abs(t.yaw_inertia_kgm2 * yaw_accel - t.hitch_to_cg_m * after.hitch_lateral_n +
                   behind_cg_m * axle_side_n) < 1e-3 * weight_n);

    const double axle_load_n = weight_n * t.hitch_to_cg_m / t.hitch_to_axle_m;
    const double braking_n = 6000 - t.rolling_resistance * axle_load_n;
    const double grip_left_n = std::sqrt(axle_load_n * axle_load_n - braking_n * braking_n);
    CHECK(std::abs(std::abs(axle_side_n) - grip_left_n) < 0.01 * grip_left_n);

    const double tongue_change_n =
        (p.hitch_height_m * after.hitch_longitudinal_n - t.cg_height_m * t.mass_kg * along_accel) / t.hitch_to_axle_m;
    CHECK(std::abs(after.tongue_change_n - tongue_change_n) < 1e-3 * weight_n);
}

// A braked trailer starts on its drawn-out stop, pressed by the return spring; a rigid drawbar has no stroke.
TEST(trailer_starts_drawn_out) {
    const VehicleParams p = with_caravan();
    const double pressed_m =
        p.trailer.overrun_threshold * p.trailer.mass_kg * kStandardGravity / p.trailer.overrun_stop_n_per_m;
    CHECK(std::abs(Vehicle(p).state().trailer.overrun_stroke_m + pressed_m) < 1e-12);
    CHECK_EQ(Vehicle(unbraked(p)).state().trailer.overrun_stroke_m, 0.0);
}

// The hitch's mean force over a step is the mean of its sub-steps' magnitudes, however many.
TEST(trailer_hitch_mean_is_over_the_sub_steps) {
    const VehicleParams p = with_caravan();
    VehicleState from = rolling_at(p, 20);
    from.trailer.overrun_stroke_m = 0.06;
    from.trailer.articulation_rad = 0.2;
    Vehicle fine(p);
    fine.set_state(from);
    double sum_n = 0;
    for (int i = 0; i < 10; i++) {
        fine.step(1e-4, {}, 1);
        const TrailerState& t = fine.state().trailer;
        sum_n += std::hypot(t.hitch_lateral_n, t.hitch_longitudinal_n);
    }
    Vehicle coarse(p);
    coarse.set_state(from);
    coarse.step(1e-3, {}, 10);
    CHECK(sum_n > 1000);
    CHECK(std::abs(coarse.state().trailer.hitch_step_mean_n - sum_n / 10) < 1e-6 * sum_n);
}
