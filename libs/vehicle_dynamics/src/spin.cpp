#include "spin.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "vehicle_dynamics/rear_axle.h"

namespace vehicle_dynamics::internal {

bool clutch_in(const VehicleParams& P, const PerWheel<double>& omega_rad_s, double gear_ratio) {
    const double engine_rpm =
        std::abs(omega_rad_s[Wheel::RL] + omega_rad_s[Wheel::RR]) / 2 * gear_ratio * 60 / (2 * std::numbers::pi);
    return gear_ratio > 0 && engine_rpm > P.engine.idle_rpm;
}

namespace {

// A wheel's speed after a friction took from it over h, which stops it at most.
double slowed(double moving, double friction_nm, double inertia_kgm2, double h) {
    const double left = std::abs(moving) - friction_nm / inertia_kgm2 * h;
    return moving > 0 ? std::max(0.0, left) : moving < 0 ? -std::max(0.0, left) : 0.0;
}

// A wheel its friction held at rest with a torque: any brake that gives at least that torque less the rolling
// resistance's holds it the same. One it turned: only the same brake torque gives the same speed.
void record(BrakesInStep& brakes, Wheel wheel, double end_speed, double held_nm, double rolling_nm) {
    if (end_speed != 0) {
        brakes.exactly = true;
    } else {
        brakes.least_nm[wheel] = std::max(brakes.least_nm[wheel], std::abs(held_nm) - rolling_nm);
    }
}

// The rear axle without its friction. With the clutch in the differential's carrier also turns the engine: its inertia,
// times the ratio squared, slows every change of the wheels' mean speed, while their difference sees the wheels' own
// inertia only. So braking one turning rear wheel drives the other.
RearAxleProblem rear_axle_problem(const VehicleParams& P, const PerWheel<double>& omega_rad_s, double h,
                                  const WheelTorques& torques, double gear_ratio, bool engine_joined) {
    const double wheel_inertia = P.wheel_inertia_kgm2;
    const double mean_inertia =
        wheel_inertia + (engine_joined ? gear_ratio * gear_ratio * P.engine.inertia_kgm2 / 2 : 0);
    const double own = 1 / (2 * mean_inertia) + 1 / (2 * wheel_inertia);
    const double cross = 1 / (2 * mean_inertia) - 1 / (2 * wheel_inertia);
    const double left_nm = torques.axle_drive / 2 + torques.road[Wheel::RL];
    const double right_nm = torques.axle_drive / 2 + torques.road[Wheel::RR];
    return {
        .free_left = omega_rad_s[Wheel::RL] + (own * left_nm + cross * right_nm) * h,
        .free_right = omega_rad_s[Wheel::RR] + (cross * left_nm + own * right_nm) * h,
        .own = own,
        .cross = cross,
        .wheel_inertia = wheel_inertia,
        .h = h,
        .lock_nm_per_rad_s = P.lsd_locking_nm_per_rad_s,
        .lock_max_nm = P.lsd_max_nm,
        .brake_left_nm = torques.brake[Wheel::RL] + torques.rolling[Wheel::RL],
        .brake_right_nm = torques.brake[Wheel::RR] + torques.rolling[Wheel::RR],
    };
}

// For a problem that rounding left without a consistent mode (not seen in any test): the lock from the free speeds,
// then each wheel's friction stops it at most.
RearAxleSolution lock_then_brakes(const RearAxleProblem& problem) {
    RearAxleProblem unbraked = problem;
    unbraked.brake_left_nm = 0;
    unbraked.brake_right_nm = 0;
    RearAxleSolution rear = solve_rear_axle(unbraked);
    rear.left = slowed(rear.left, problem.brake_left_nm, problem.wheel_inertia, problem.h);
    rear.right = slowed(rear.right, problem.brake_right_nm, problem.wheel_inertia, problem.h);
    return rear;
}

}  // namespace

DrivelineState spin_wheels(const VehicleParams& P, PerWheel<double>& omega_rad_s, double h, const WheelTorques& torques,
                           double gear_ratio, BrakesInStep& brakes) {
    const double wheel_inertia = P.wheel_inertia_kgm2;
    for (Wheel wheel : {Wheel::FL, Wheel::FR}) {
        const double moving = omega_rad_s[wheel] + torques.road[wheel] / wheel_inertia * h;
        const double end = slowed(moving, torques.brake[wheel] + torques.rolling[wheel], wheel_inertia, h);
        omega_rad_s[wheel] = end;
        if (moving != 0) {
            record(brakes, wheel, end, moving * wheel_inertia / h, torques.rolling[wheel]);
        }
    }

    const bool engine_joined = clutch_in(P, omega_rad_s, gear_ratio);
    const RearAxleProblem problem = rear_axle_problem(P, omega_rad_s, h, torques, gear_ratio, engine_joined);
    RearAxleSolution rear = solve_rear_axle(problem);
    if (!rear.solved) {
        rear = lock_then_brakes(problem);
        brakes.exactly = true;
    }

    omega_rad_s[Wheel::RL] = rear.left;
    omega_rad_s[Wheel::RR] = rear.right;
    if (problem.free_left != 0 || problem.free_right != 0) {
        record(brakes, Wheel::RL, rear.left, rear.brake_left_nm, torques.rolling[Wheel::RL]);
        record(brakes, Wheel::RR, rear.right, rear.brake_right_nm, torques.rolling[Wheel::RR]);
    }

    return {.lock_torque_nm = rear.lock_nm, .clutch_in = engine_joined ? 1.0 : 0.0};
}

}  // namespace vehicle_dynamics::internal
