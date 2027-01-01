// The trailer along the drawbar over whole stops: its overrun brake and the drawbar's stops.
#include <algorithm>
#include <cmath>

#include "caravan.h"
#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/physics_check.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// What a straight stop from `kmh` with the brakes at `brake_bar` (and the drive torque off) records: each step's
// speeds, the forces from outside the car and trailer (the car's tyres along the road, its driving resistance, the
// trailer axle's), the hitch's force along the drawbar and the overrun device's stroke.
struct StopRun {
    double distance_m = 0;
    double time_s = 0;
    // down to 1 m/s: the momentum's change against the impulse of the forces from outside, and that impulse
    double momentum_error_ns = 0;
    double impulse_ns = 0;
    double max_stroke_m = 0;
    double min_stroke_m = 0;
    double max_push_n = 0;  // the hitch's push on the car (minus the drawbar's force), down to 1 m/s
    // the trailer's deceleration, the push and the trailer's brakes' force at the middle of the stop (m/s^2, N)
    double mid_decel = 0;
    double mid_push_n = 0;
    double mid_trailer_brakes_n = 0;
};

double momentum(const Car& car, const VehicleParams& p) {
    return p.mass_kg * car.state.body.vx + p.trailer.mass_kg * trailer_speed(car);
}

// The forces on the car and the trailer from outside them, along the road: the car's tyres (which carry its rolling
// resistance, a moment on its wheels), its drag (as car.cpp states it), the trailer's axle.
double outside_force_n(const Car& car, const VehicleParams& p) {
    double force_n = 0;
    for (Wheel wheel : kWheels) {
        force_n += car.state.tyre[wheel].longitudinal_n;
    }

    const double vx = car.state.body.vx;
    force_n -= 0.5 * p.air_density_kg_m3 * p.drag_area_m2 * vx * std::abs(vx);
    return force_n + car.state.trailer.axle_longitudinal_n;
}

StopRun stop_from(const VehicleParams& params, double kmh, double brake_bar) {
    Car car(params);
    car.init(kmh);
    Drive in;
    in.drive_torque_nm = 0;
    in.brake_bar = brake_bar;
    StopRun stop;
    const double start_momentum = momentum(car, params);
    const double v0 = car.state.body.vx;
    bool mid_taken = false;
    bool balanced = false;

    for (int ms = 0; ms < 120000 && car.state.body.vx > 0; ms++) {
        car.step(0.001, in);
        stop.distance_m += car.state.body.vx * 0.001;
        stop.time_s += 0.001;

        // the balance and the forces down to 1 m/s
        if (car.state.body.vx < 1) {
            if (!balanced) {
                balanced = true;
                stop.momentum_error_ns = momentum(car, params) - start_momentum - stop.impulse_ns;
            }
            continue;
        }

        stop.impulse_ns += outside_force_n(car, params) * 0.001;
        stop.max_stroke_m = std::max(stop.max_stroke_m, car.state.trailer.overrun_stroke_m);
        stop.min_stroke_m = std::min(stop.min_stroke_m, car.state.trailer.overrun_stroke_m);
        stop.max_push_n = std::max(stop.max_push_n, -car.state.trailer.hitch_longitudinal_n);

        if (!mid_taken && car.state.body.vx < v0 / 2) {
            mid_taken = true;
            const double drawbar_n = car.state.trailer.hitch_longitudinal_n;
            const double axle_n = car.state.trailer.axle_longitudinal_n;
            stop.mid_decel = -(drawbar_n + axle_n) / params.trailer.mass_kg;
            stop.mid_push_n = -drawbar_n;
            stop.mid_trailer_brakes_n = -axle_n - params.trailer.rolling_resistance * params.trailer.mass_kg *
                                                      kStandardGravity * params.trailer.hitch_to_cg_m /
                                                      params.trailer.hitch_to_axle_m;
        }
    }

    return stop;
}

}  // namespace

// The hitch's forces are the car's and the trailer's on each other: in a stop the momentum of the two changes by the
// impulse of the forces from outside alone, braked and unbraked. The trailer lengthens the stop, the unbraked one most:
// the car's brakes stop its mass too.
TEST(trailer_stop_keeps_the_momentum_balance) {
    const StopRun alone = stop_from(e92_m3(), 100, 40);
    const StopRun braked = stop_from(with_caravan(), 100, 40);
    const StopRun free_rolling = stop_from(unbraked(with_caravan()), 100, 40);

    for (const StopRun* stop : {&alone, &braked, &free_rolling}) {
        CHECK(std::abs(stop->momentum_error_ns) < 0.005 * std::abs(stop->impulse_ns));
    }

    CHECK(braked.distance_m > alone.distance_m * 1.05);
    CHECK(free_rolling.distance_m > braked.distance_m * 1.05);
    // unbraked, the trailer slows with the car on the hitch's push: m a = push + its rolling resistance
    CHECK(free_rolling.mid_push_n > 0);
    CHECK_EQ(free_rolling.max_stroke_m, 0.0);
    CHECK_EQ(free_rolling.min_stroke_m, 0.0);
}

// The overrun brake's characteristic in a steady stop: the push holds the stroke (its damper idle), and the trailer's
// brakes give the transmission's ratio times the push past the response threshold K_A: B = i (D - K_A), so that
// m a = D + B + R. A stop gentle enough that the push stays below K_A leaves the drawbar drawn out and the brakes off.
TEST(trailer_overrun_brake_follows_the_push) {
    const VehicleParams p = with_caravan();
    const double weight_n = p.trailer.mass_kg * kStandardGravity;
    const double threshold_n = p.trailer.overrun_threshold * weight_n;
    const StopRun firm = stop_from(p, 100, 40);
    CHECK(firm.mid_push_n > threshold_n);
    CHECK(std::abs(firm.mid_trailer_brakes_n - p.trailer.overrun_ratio * (firm.mid_push_n - threshold_n)) <
          0.02 * firm.mid_trailer_brakes_n);
    CHECK(firm.mid_trailer_brakes_n > 0.2 * weight_n);

    const StopRun gentle = stop_from(p, 50, 3);
    CHECK(gentle.max_push_n < threshold_n);
    CHECK(gentle.max_stroke_m <= 0);  // on the drawn-out stop's buffer
    CHECK(std::abs(gentle.mid_trailer_brakes_n) < 1);
}

// The stroke stays within the drawbar's travel: a hard stop (the car's wheels locked) pushes the drawbar to its end
// stop, where the push passes on to the car through the stop's buffer, which it compresses by the push past D* over its
// stiffness and no further; the trailer's brakes then give no more than the ratio's force at the stroke's end, or its
// axle's grip.
TEST(trailer_overrun_stroke_stays_within_its_travel) {
    const VehicleParams p = with_caravan();
    const double weight_n = p.trailer.mass_kg * kStandardGravity;
    const StopRun hard = stop_from(p, 100, 150);
    const double full_push_n = p.trailer.overrun_full_push * weight_n;
    CHECK(hard.min_stroke_m < 0);  // drawn out on its buffer before the stop
    CHECK(hard.min_stroke_m > -p.trailer.overrun_threshold * weight_n / p.trailer.overrun_stop_n_per_m * 1.5);
    CHECK(hard.max_stroke_m > p.trailer.overrun_stroke_m);
    CHECK(hard.max_stroke_m <
          p.trailer.overrun_stroke_m + 1.01 * (hard.max_push_n - full_push_n) / p.trailer.overrun_stop_n_per_m);
    CHECK(hard.max_push_n > full_push_n);
    CHECK(hard.mid_trailer_brakes_n <=
          p.trailer.overrun_ratio * (p.trailer.overrun_full_push - p.trailer.overrun_threshold) * weight_n + 1);
}

// A hitch that pulled the car up by more than its whole weight leaves it no load at all, never a negative one: the
// tyres' loads stay between 0 and the car's weight.
TEST(trailer_wheel_loads_never_fall_below_zero) {
    const VehicleParams p = with_caravan();
    Car car(p);
    car.init(80);
    const double car_weight_n = p.mass_kg * kStandardGravity;

    for (double tongue_change_n : {-1.2 * car_weight_n, -3 * car_weight_n, -0.5 * car_weight_n}) {
        car.state.trailer.tongue_change_n = tongue_change_n;
        car.state.body.ay = 4;  // with a load transfer across
        const PerWheel<double> loads = car.wheel_loads();
        double total_n = 0;

        for (Wheel wheel : kWheels) {
            CHECK(loads[wheel] >= 0);
            total_n += loads[wheel];
        }

        const double static_total_n = car_weight_n + p.trailer.mass_kg * kStandardGravity *
                                                         (p.trailer.hitch_to_axle_m - p.trailer.hitch_to_cg_m) /
                                                         p.trailer.hitch_to_axle_m;
        CHECK(std::abs(total_n - std::max(0.0, static_total_n + tongue_change_n)) < 1e-6);
    }
}

// The drawbar meets its drawn-out stop at closing speeds of up to 0.07 m/s and the stop's buffer takes it: the speed
// between car and trailer goes over the buffer's contact, not in one sub-step. The buffer's force stays within what the
// undamped spring and the dampers can give at that speed with the car and the trailer on it, v (sqrt(k_e m_r) + c),
// m_r = M m / (M + m), on top of the preload and the pull; the car's acceleration within what the road and the hitch's
// force over the step give (PhysicsCheck::friction_use at most 1); the tyres stay loaded; and the momentum of the two
// changes only by the outside forces. So for a buffer of 2, 5 (the default) and 20 kN/mm: the result does not hang on
// the chosen stiffness.
TEST(trailer_drawbar_end_stop_is_a_damped_buffer) {
    for (double stiffness : {2e6, 5e6, 2e7}) {
        VehicleParams p = with_caravan();
        p.trailer.overrun_stop_n_per_m = stiffness;
        const double weight_n = p.trailer.mass_kg * kStandardGravity;
        const double reduced_kg = p.mass_kg * p.trailer.mass_kg / (p.mass_kg + p.trailer.mass_kg);
        const double test_speed = p.trailer.overrun_stroke_m / 1.0;
        const double damper = (p.trailer.overrun_pull_out + p.trailer.overrun_threshold) * weight_n / test_speed;
        const double buffer_damping = p.trailer.overrun_stop_loss_factor * std::sqrt(stiffness * reduced_kg);

        for (double closing : {0.014, 0.07}) {
            Car car(p);
            PhysicsCheck check(p);
            car.init(80);
            Drive in;
            // the drawbar 0.1 mm in from its stop and drawing out
            car.state.trailer.overrun_stroke_m = 0.0001;
            car.state.trailer.overrun_stroke_rate = -closing;
            double largest_pull_n = 0;
            double lowest_stroke_m = 1;
            double lowest_load_n = 1e9;
            double worst_use = 0;
            double impulse_ns = 0;
            const double start_momentum = momentum(car, p);

            for (int ms = 0; ms < 300; ms++) {
                in.drive_torque_nm = 150;
                const VehicleState before = car.state;
                car.step(0.001, in);
                impulse_ns += outside_force_n(car, p) * 0.001;
                largest_pull_n = std::max(largest_pull_n, car.state.trailer.hitch_longitudinal_n);
                lowest_stroke_m = std::min(lowest_stroke_m, car.state.trailer.overrun_stroke_m);
                worst_use = std::max(worst_use, check.friction_use(before, car.state, 0.001, in).car);
                for (Wheel wheel : kWheels) {
                    lowest_load_n = std::min(lowest_load_n, car.state.tyre[wheel].load_n);
                }
            }

            const double pull_bound_n = closing * (std::sqrt(stiffness * reduced_kg) + damper + buffer_damping) +
                                        p.trailer.overrun_threshold * weight_n + 0.02 * weight_n;
            CHECK(lowest_stroke_m < -p.trailer.overrun_threshold * weight_n / stiffness);  // into the buffer
            CHECK(largest_pull_n < pull_bound_n);
            CHECK(worst_use < 1);
            CHECK(lowest_load_n > 1000);
            CHECK(car.state.trailer.overrun_stroke_m < 0);  // settled on the buffer
            CHECK(std::abs(momentum(car, p) - start_momentum - impulse_ns) < 0.01 * std::abs(impulse_ns) + 1);
        }
    }
}
