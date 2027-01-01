// The car's body and wheels against Newton's laws: coasting and braking with the wheels' inertia, the speed a slope and
// the drag balance at, the left-right symmetry of the car, split friction, standing on a slope, the differential, and
// the rear axle's friction step.
#include <cmath>
#include <numbers>
#include <random>

#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/physics_check.h"
#include "vehicle_dynamics/rear_axle.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// The mass the road forces accelerate: the car's and its four wheels' inertia seen at the tyre's radius.
double effective_mass_kg(const VehicleParams& params) {
    return params.mass_kg + 4 * params.wheel_inertia_kgm2 / (params.tyre_radius_m * params.tyre_radius_m);
}

// The driving resistance at a speed: air drag and rolling resistance.
double resistance_n(const VehicleParams& params, double speed) {
    return 0.5 * params.air_density_kg_m3 * params.drag_area_m2 * speed * speed +
           params.rolling_resistance * params.mass_kg * kStandardGravity;
}

// The mean deceleration over `ms` (m/s^2, positive slowing down), after the inputs have been applied for `settle_ms`.
struct Deceleration {
    double value;
    double mean_speed;
};

Deceleration measure(Car& car, const Drive& inputs, int settle_ms, int ms) {
    car.run_ms(inputs, settle_ms);
    const double before = car.state.body.vx;
    car.run_ms(inputs, ms);
    const double after = car.state.body.vx;
    return {(before - after) / (ms * kStepSeconds), (before + after) / 2};
}

}  // namespace

// Coasting with no drive and no brake, the drag and the rolling resistance slow the car and its wheels together:
// a = F / (m + 4 J / R^2). The wheels' inertia adds 2.5 % to the car's mass, which a model that forgot it would miss.
TEST(vehicle_coasting_decelerates_the_car_and_its_wheels) {
    for (double speed : {15.0, 30.0}) {
        Car car;
        car.init(speed * 3.6);
        const VehicleParams& params = car.params();
        const Deceleration coasting = measure(car, Drive{}, 200, 500);
        const double expected = resistance_n(params, coasting.mean_speed) / effective_mass_kg(params);

        CHECK(std::abs(coasting.value - expected) < 0.005 * expected);
    }
}

// Braked below the tyres' limit, each brake's torque slows the car and its wheels: a = (sum T / R + F) / (m + 4 J /
// R^2).
TEST(vehicle_brake_torque_decelerates_the_car_and_its_wheels) {
    constexpr double kSpeed = 25;
    constexpr double kPedal = 0.25;
    Car car;
    car.init(kSpeed * 3.6);
    const VehicleParams& params = car.params();
    Drive inputs;
    inputs.pedal = kPedal;
    const Deceleration braking = measure(car, inputs, 300, 500);
    double torque_nm = 0;

    for (Wheel wheel : kWheels) {
        CHECK(std::abs(car.caliper_bar[wheel] - kPedal * kFullPedalBar) < 0.01);
        torque_nm += kBrakeNmPerBar[wheel] * kPedal * kFullPedalBar;
    }

    const double expected =
        (torque_nm / params.tyre_radius_m + resistance_n(params, braking.mean_speed)) / effective_mass_kg(params);
    CHECK(std::abs(braking.value - expected) < 0.01 * expected);
}

// The car is weighed with standard gravity, g0 = 9.80665 m/s^2 (3rd CGPM, 1901): standing on a level road, the four
// tyres carry m g0 between them.
TEST(vehicle_tyres_carry_the_weight_at_standard_gravity) {
    Car car;
    car.init(0);
    car.run_ms(Drive{}, 1);
    double load_n = 0;

    for (Wheel wheel : kWheels) {
        load_n += car.state.tyre[wheel].load_n;
    }

    CHECK(std::abs(load_n - car.params().mass_kg * 9.80665) < 1e-9 * load_n);
}

// Rolling down a slope with no drive, the car settles where gravity's pull along the road equals the drag and the
// rolling resistance: 0.5 rho cd A v^2 + c_r m g cos(theta) = m g sin(theta). At that speed it holds; faster it slows,
// slower it gains. (The drag area is ten times the car's, so that the balance falls at a road speed.)
TEST(vehicle_rolls_down_a_slope_at_the_speed_the_drag_balances) {
    constexpr double kSlope = -0.3;
    VehicleParams params = e92_m3();
    params.drag_area_m2 *= 10;
    const double pull_n = params.mass_kg * kStandardGravity * std::sin(std::atan(-kSlope));
    const double rolling_n =
        params.rolling_resistance * params.mass_kg * kStandardGravity * std::cos(std::atan(kSlope));
    const double balance_speed =
        std::sqrt((pull_n - rolling_n) / (0.5 * params.air_density_kg_m3 * params.drag_area_m2));
    Drive inputs;
    inputs.slope = kSlope;

    Car balanced(params);
    balanced.init(balance_speed * 3.6);
    balanced.run_ms(inputs, 2000);
    CHECK(std::abs(balanced.state.body.vx - balance_speed) < 0.01 * balance_speed);

    Car fast(params);
    fast.init(1.1 * balance_speed * 3.6);
    fast.run_ms(inputs, 500);
    CHECK(fast.state.body.vx < 1.1 * balance_speed);

    Car slow(params);
    slow.init(0.9 * balance_speed * 3.6);
    slow.run_ms(inputs, 500);
    CHECK(slow.state.body.vx > 0.9 * balance_speed);
}

// On a road inclined at theta (tan theta = rise / run) gravity splits into m g sin(theta) along the road and
// m g cos(theta) normal to it (Gillespie, Fundamentals of Vehicle Dynamics, ch. 2 and 4): the tyres carry the normal
// part only, and the rolling resistance is c_r times that load. On a 30 % grade cos(theta) is 0.958; with the full
// weight the loads and the rolling resistance would be 4.4 % too large. Coasting uphill without drag (and with a
// rolling resistance large enough to show) the car slows at (m g sin + c_r m g cos) / (m + 4 J / R^2).
TEST(vehicle_slope_loads_the_tyres_with_the_normal_component_of_the_weight) {
    constexpr double kSlope = 0.3;
    const double theta = std::atan(kSlope);
    VehicleParams params = e92_m3();
    params.drag_area_m2 = 0;
    params.rolling_resistance = 0.3;
    Drive uphill;
    uphill.slope = kSlope;

    Car standing(params);
    standing.init(0);
    standing.run_ms(uphill, 1);
    double load_n = 0;

    for (Wheel wheel : kWheels) {
        load_n += standing.state.tyre[wheel].load_n;
    }

    CHECK(std::abs(load_n - params.mass_kg * kStandardGravity * std::cos(theta)) < 1e-9 * load_n);

    Car coasting(params);
    coasting.init(20 * 3.6);
    const Deceleration slowing = measure(coasting, uphill, 200, 500);
    const double weight_n = params.mass_kg * kStandardGravity;
    const double expected =
        weight_n * (std::sin(theta) + params.rolling_resistance * std::cos(theta)) / effective_mass_kg(params);
    CHECK(std::abs(slowing.value - expected) < 0.002 * expected);
}

// The car is the same on both sides (its tracks, its tyres mirrored): steered left it does what it does steered right,
// mirrored.
TEST(vehicle_steering_left_mirrors_steering_right) {
    constexpr double kSpeed = 20;
    constexpr double kSteeringWheelDeg = 60;
    Car left;
    Car right;
    left.init(kSpeed * 3.6);
    right.init(kSpeed * 3.6);
    Drive to_the_left;
    to_the_left.steer_deg = kSteeringWheelDeg;
    Drive to_the_right;
    to_the_right.steer_deg = -kSteeringWheelDeg;
    left.run_ms(to_the_left, 2000);
    right.run_ms(to_the_right, 2000);

    const double tolerance = 1e-9 * std::abs(left.state.body.yaw_rate);
    CHECK(left.state.body.yaw_rate > 0.1);
    CHECK(std::abs(left.state.body.yaw_rate + right.state.body.yaw_rate) < tolerance);
    CHECK(std::abs(left.state.body.vy + right.state.body.vy) < 1e-9 * std::abs(left.state.body.vy));
    CHECK(std::abs(left.state.body.ay + right.state.body.ay) < 1e-9 * std::abs(left.state.body.ay));
    CHECK(std::abs(left.state.body.roll + right.state.body.roll) < 1e-9 * std::abs(left.state.body.roll));
    CHECK(std::abs(left.state.body.vx - right.state.body.vx) < 1e-9 * kSpeed);
}

// Braked on split friction the grippier side brakes harder, and the car turns towards it (the yaw the regulations'
// split-friction test lets the driver correct, ECE R13-H Annex 6); mirrored roads turn it the other way as much.
TEST(vehicle_split_friction_braking_turns_towards_the_grip) {
    constexpr double kLowMu = 0.2;
    Drive ice_on_the_left;
    ice_on_the_left.pedal = 0.4;
    ice_on_the_left.mu = PerWheel<double>{{kLowMu, 1, kLowMu, 1}};
    Drive ice_on_the_right = ice_on_the_left;
    ice_on_the_right.mu = PerWheel<double>{{1, kLowMu, 1, kLowMu}};
    Car left_iced;
    Car right_iced;
    left_iced.init(80);
    right_iced.init(80);
    left_iced.run_ms(ice_on_the_left, 300);
    right_iced.run_ms(ice_on_the_right, 300);

    CHECK(left_iced.state.body.yaw_rate < -0.01);
    CHECK(std::abs(left_iced.state.body.yaw_rate + right_iced.state.body.yaw_rate) <
          1e-9 * std::abs(left_iced.state.body.yaw_rate));
}

// The closed throttle's drag (EngineParams): overrun_torque_nm from the overrun speed, rising linearly to the rev
// limit's overrun_redline_torque_nm, held beyond both.
TEST(vehicle_engine_overrun_drag_rises_with_engine_speed) {
    const EngineParams engine = e92_m3().engine;
    const double middle = (engine.overrun_min_rpm + engine.rev_limit_rpm) / 2;

    CHECK_EQ(engine.overrun_nm(engine.overrun_min_rpm), engine.overrun_torque_nm);
    CHECK_EQ(engine.overrun_nm(engine.rev_limit_rpm), engine.overrun_redline_torque_nm);
    CHECK(std::abs(engine.overrun_nm(middle) - (engine.overrun_torque_nm + engine.overrun_redline_torque_nm) / 2) <
          1e-9);
    CHECK_EQ(engine.overrun_nm(engine.overrun_min_rpm / 2), engine.overrun_torque_nm);
    CHECK_EQ(engine.overrun_nm(2 * engine.rev_limit_rpm), engine.overrun_redline_torque_nm);
}

namespace {

// The caliper pressure (bar, the same at every wheel) whose brake torque holds the car on a slope: the brakes must
// give m g sin(theta) along the road less what the rolling resistance holds, f_r m g cos(theta) (Gillespie,
// Fundamentals of Vehicle Dynamics, ch. 4), through the tyre's radius.
double holding_bar(const VehicleParams& params, double slope) {
    const double theta = std::atan(std::abs(slope));
    const double weight_n = params.mass_kg * kStandardGravity;
    const double pull_n = weight_n * (std::sin(theta) - params.rolling_resistance * std::cos(theta));
    double torque_nm_per_bar = 0;

    for (Wheel wheel : kWheels) {
        torque_nm_per_bar += kBrakeNmPerBar[wheel];
    }

    return pull_n * params.tyre_radius_m / torque_nm_per_bar;
}

// The roll-away's acceleration with the brakes released: gravity along the road less the rolling resistance, on the
// car and its wheels (no engine: these tests give no gear ratio).
double roll_away_accel(const VehicleParams& params, double slope) {
    const double theta = std::atan(std::abs(slope));
    const double weight_n = params.mass_kg * kStandardGravity;
    return weight_n * (std::sin(theta) - params.rolling_resistance * std::cos(theta)) / effective_mass_kg(params);
}

// A car standing on the slope with its brakes at `bar` for `ms`; its speed at the end.
double speed_after_standing(double slope, double bar, bool reverse, int ms) {
    Car car;
    car.init(0);
    Drive inputs;
    inputs.slope = slope;
    inputs.brake_bar = bar;
    inputs.reverse = reverse;
    car.run_ms(inputs, ms);
    return car.state.body.vx;
}

// Whether that car stands at the end: at rest on its tyres' deflected carcasses, its speed below a micrometre a second
// and its travel over the last second below a micrometre (it does not creep), its wheels still.
bool stands_after(double slope, double bar, bool reverse, int ms) {
    Car car;
    car.init(0);
    Drive inputs;
    inputs.slope = slope;
    inputs.brake_bar = bar;
    inputs.reverse = reverse;
    car.run_ms(inputs, ms - 1000);
    double travel_m = 0;
    for (int step = 0; step < 1000; step++) {
        car.run_ms(inputs, 1);
        travel_m += car.state.body.vx * kStepSeconds;
    }

    bool wheels_still = true;
    for (Wheel wheel : kWheels) {
        wheels_still = wheels_still && car.state.omega_rad_s[wheel] == 0;
    }

    return std::abs(car.state.body.vx) < 1e-6 && std::abs(travel_m) < 1e-6 && wheels_still;
}

}  // namespace

// A car at rest stays at rest while the road can hold it: its wheels by static friction (its brakes up to their
// torque, the rolling resistance's moment up to f_r F_z R), the car on its tyres' carcasses, which deflect until they
// carry the slope's pull and then hold it, up to the tyres' grip. On a 15 % uphill it stands from the holding pressure
// up (1.1 of it stands, without creeping, 0.9 of it rolls back), and with the brakes released it rolls back at
// (m g sin - f_r m g cos) / (m + 4 J / R^2), in a forward gear as in reverse (the mirror: reverse gear on a 15 %
// downhill rolls forwards).
TEST(vehicle_standing_on_a_slope_rolls_back_unless_the_brakes_hold_it) {
    constexpr double kSlope = 0.15;
    constexpr int kStandMs = 3000;
    constexpr int kRollMs = 1000;
    const VehicleParams params = e92_m3();
    const double holding = holding_bar(params, kSlope);

    CHECK(stands_after(kSlope, 1.1 * holding, false, kStandMs));
    CHECK(speed_after_standing(kSlope, 0.9 * holding, false, kStandMs) < -0.1);
    CHECK(stands_after(-kSlope, 1.1 * holding, true, kStandMs));
    CHECK(speed_after_standing(-kSlope, 0.9 * holding, true, kStandMs) > 0.1);

    const double expected = roll_away_accel(params, kSlope) * kRollMs * kStepSeconds;
    const double forward_gear = -speed_after_standing(kSlope, 0, false, kRollMs);
    const double reverse_gear = speed_after_standing(-kSlope, 0, true, kRollMs);

    CHECK(std::abs(forward_gear - expected) < 0.01 * expected);
    CHECK(std::abs(reverse_gear - expected) < 0.01 * expected);
}

// The rolling resistance holds a car with its brakes released on a grade below f_r (here 0.012): on 1 % it stands, on
// 2 % it rolls back (Gillespie, ch. 4). It is the moment f_r F_z R on each wheel, a friction against the wheel's turn
// that holds a still wheel up to it.
TEST(vehicle_standing_on_a_slope_below_the_rolling_resistance_stays) {
    CHECK(stands_after(0.01, 0, false, 5000));
    CHECK(stands_after(-0.01, 0, false, 5000));
    CHECK(speed_after_standing(0.02, 0, false, 3000) < -0.1);
}

// A locked differential turns both rear wheels at one speed and passes the drive to the wheel that grips
// (Milliken and Milliken, Race Car Vehicle Dynamics, on differentials): with the rear left wheel on ice the car still
// accelerates at (T / R - f_r m g) / (m + 4 J / R^2), the whole drive torque through the rear right tyre, and the two
// rear wheels stay together. A lock is the speed-sensing one with an unbounded rate (taken
// explicitly, its torque k dw would overshoot at the sub-step and the rear wheels oscillate apart).
TEST(vehicle_locked_differential_drives_the_wheel_that_grips) {
    constexpr double kAxleTorqueNm = 1200;
    constexpr int kDriveMs = 1000;
    VehicleParams params = e92_m3();
    params.lsd_locking_nm_per_rad_s = 1e9;
    params.lsd_max_nm = 1e6;
    Car car(params);
    car.init(0);
    Drive inputs;
    inputs.drive_torque_nm = kAxleTorqueNm;
    inputs.mu[Wheel::RL] = 0;
    double largest_difference = 0;

    for (int ms = 0; ms < kDriveMs; ms++) {
        car.run_ms(inputs, 1);
        largest_difference =
            std::max(largest_difference, std::abs(car.state.omega_rad_s[Wheel::RL] - car.state.omega_rad_s[Wheel::RR]));
    }

    const double rolling_n = params.rolling_resistance * params.mass_kg * kStandardGravity;
    const double expected_speed =
        (kAxleTorqueNm / params.tyre_radius_m - rolling_n) / effective_mass_kg(params) * kDriveMs * kStepSeconds;

    CHECK(largest_difference < 0.01);  // rad/s: the axle turns as one
    CHECK(std::abs(car.state.body.vx - expected_speed) < 0.03 * expected_speed);
}

namespace {

// A wheel's angular acceleration over `ms` (rad/s^2), each wheel off the road (friction 0: no tyre force; no rolling
// resistance, whose moment acts on the wheel), with the brakes at `bar` where `braked` says.
PerWheel<double> spin_up(VehicleParams params, double bar, PerWheel<bool> braked, double drive_nm, double gear_ratio,
                         int ms) {
    params.lsd_locking_nm_per_rad_s = 0;  // open
    params.rolling_resistance = 0;
    Car car(params);
    car.init(60);
    Drive inputs;
    inputs.mu = PerWheel<double>::all(0);
    inputs.drive_torque_nm = drive_nm;
    inputs.gear_ratio = gear_ratio;
    for (Wheel wheel : kWheels) {
        car.caliper_bar[wheel] = braked[wheel] ? bar : 0;
        inputs.held[wheel] = true;
    }

    PerWheel<double> before;
    for (Wheel wheel : kWheels) {
        before[wheel] = car.state.omega_rad_s[wheel];
    }

    car.run_ms(inputs, ms);

    PerWheel<double> acceleration;
    for (Wheel wheel : kWheels) {
        acceleration[wheel] = (car.state.omega_rad_s[wheel] - before[wheel]) / (ms * kStepSeconds);
    }

    return acceleration;
}

}  // namespace

// A wheel off the road turns by its torques alone, J dw/dt = T: braked at 20 bar a front wheel slows at
// k_b p / J = 18 x 20 / 1.2 = 300 rad/s^2. The rear wheels hang on an open differential (an equal torque on both
// sides of it; the carrier carries the engine's inertia J_e times the gear ratio G squared while the clutch is in).
// Its equations, J dw_L/dt = T_L + tau, J dw_R/dt = T_R + tau, G^2 J_e (dw_L/dt + dw_R/dt) / 2 = -2 tau (Milliken and
// Milliken, Race Car Vehicle Dynamics, on differentials), give
//   dw_L/dt = (T_L + T_R) / (2 J + G^2 J_e) + (T_L - T_R) / (2 J):
// the drive splits equally and spins the axle up against all of the engine's reflected inertia; a brake on one wheel
// slows it and, through the carrier, speeds the other up. Out of gear (G = 0) the rear wheels turn alone. To 1e-6:
// the wheel speeds are a sum of these exact increments.
TEST(vehicle_wheels_and_open_differential_follow_their_inertias) {
    const VehicleParams params = e92_m3();
    const double wheel_j = params.wheel_inertia_kgm2;
    constexpr double kBar = 20;
    constexpr int kMs = 100;
    const PerWheel<bool> all = {{true, true, true, true}};
    const PerWheel<bool> rear_left = {{false, false, true, false}};

    const PerWheel<double> braked = spin_up(params, kBar, all, 0, 0, kMs);
    for (Wheel wheel : kWheels) {
        const double expected = -kBrakeNmPerBar[wheel] * kBar / wheel_j;
        CHECK(std::abs(braked[wheel] / expected - 1) < 1e-6);
    }

    constexpr double kFirstGear = 4.055 * 3.846;  // 60 km/h in first: 7,500 rpm, the clutch in
    const double carrier_j = kFirstGear * kFirstGear * params.engine.inertia_kgm2;
    constexpr double kDriveNm = 300;
    const PerWheel<double> driven = spin_up(params, 0, PerWheel<bool>{}, kDriveNm, kFirstGear, kMs);
    for (Wheel wheel : {Wheel::RL, Wheel::RR}) {
        CHECK(std::abs(driven[wheel] / (kDriveNm / (2 * wheel_j + carrier_j)) - 1) < 1e-6);
    }

    CHECK(std::abs(driven[Wheel::FL]) < 1e-9);

    for (double gear_ratio : {0.0, kFirstGear}) {
        const double reflected_j = gear_ratio * gear_ratio * params.engine.inertia_kgm2;
        const double brake_nm = -kBrakeNmPerBar[Wheel::RL] * kBar;
        const PerWheel<double> one_braked = spin_up(params, kBar, rear_left, 0, gear_ratio, kMs);
        const double sum_part = brake_nm / (2 * wheel_j + reflected_j);
        const double difference_part = brake_nm / (2 * wheel_j);
        CHECK(std::abs(one_braked[Wheel::RL] / (sum_part + difference_part) - 1) < 1e-6);
        CHECK(std::abs(one_braked[Wheel::RR] - (sum_part - difference_part)) < 1e-6 * std::abs(difference_part));
    }
}

// With every wheel locked and no drive, nothing puts energy into the car: its mechanical energy (the body's motion and
// its yaw, and the elastic energy its tyres' carcasses hold, which they give back as the car comes to rest on them)
// never rises past the explicit integration's own gain (PhysicsCheck::kEnergyToleranceJ), and a car that spins slowly
// comes to rest: its kinetic energy below a microjoule. The cases: the slow spin at the end of a split-friction
// stop (a rear tyre sliding sideways at 89.6 degrees, which the axle's compliance steer must not turn past 90: it
// would push the car along its slide for ever), the same on the mirrored road, a uniform road, faster spins, one
// sliding backwards and one on a slippery road.
TEST(vehicle_a_spin_on_locked_wheels_only_loses_energy_and_comes_to_rest) {
    struct Spin {
        PerWheel<double> mu;
        double vx, vy, yaw_rate;
        int at_rest_within_ms;
    };
    // (each the friction's stop and about 3 s for the car to settle on its tyres' carcasses: their critically damped
    // spring-back, and the body's pitch, 1.6 Hz at 0.45 of critical, which moves the tyres' loads)
    const Spin spins[] = {{{1, 0.2, 1, 0.2}, 0.71, -1.27, 0.925, 3600},
                          {{0.2, 1, 0.2, 1}, 0.71, 1.27, -0.925, 3600},
                          {PerWheel<double>::all(1), 0.71, -1.27, 0.925, 3300},
                          {{1, 0.2, 1, 0.2}, 2.0, -3.0, 1.5, 4700},
                          {{1, 0.2, 1, 0.2}, -0.5, -1.5, 2.0, 3800},
                          {PerWheel<double>::all(0.3), 4.0, 2.0, -2.5, 8000}};

    for (const Spin& spin : spins) {
        Car car;
        car.init(0);
        Drive locked;
        locked.brake_bar = 128;
        locked.mu = spin.mu;
        car.run_ms(locked, 300);  // the brakes applied at rest
        car.state.body.vx = spin.vx;
        car.state.body.vy = spin.vy;
        car.state.body.yaw_rate = spin.yaw_rate;
        const VehicleParams& params = car.params();
        const PhysicsCheck check(params);
        auto kinetic_energy = [&] {
            const BodyState& v = car.state.body;
            return 0.5 * params.mass_kg * (v.vx * v.vx + v.vy * v.vy) +
                   0.5 * params.yaw_inertia_kgm2 * v.yaw_rate * v.yaw_rate;
        };
        auto mechanical_energy = [&] { return kinetic_energy() + check.carcass_energy_j(car.state); };

        double before = mechanical_energy();
        double largest_rise = 0;
        for (int ms = 0; ms < spin.at_rest_within_ms; ms++) {
            car.run_ms(locked, 1);
            const double now = mechanical_energy();
            largest_rise = std::max(largest_rise, now - before);
            before = now;
        }

        CHECK(largest_rise <= PhysicsCheck::kEnergyToleranceJ);
        CHECK(kinetic_energy() < 1e-6);
    }
}

// Reversing, the lateral model runs as it does forwards: with the front wheels turned by delta the car yaws at the
// kinematic rate v_x tan(delta) / L (Gillespie, Fundamentals of Vehicle Dynamics, ch. 6: at low speed the slip angles
// are small), the other way round from driving forwards, since v_x is negative. Within 5 % (measured 0.2 %) at about
// 0.8 m/s backwards.
TEST(vehicle_reversing_with_the_wheel_turned_yaws_the_other_way) {
    constexpr double kSteerDeg = 90;
    Car car;
    car.init(0);
    const VehicleParams& params = car.params();
    Drive inputs;
    inputs.reverse = true;
    inputs.steer_deg = kSteerDeg;
    inputs.drive_torque_nm = 0;
    car.run_ms(inputs, 10);  // the steering wheel turned at rest
    inputs.drive_torque_nm = 700;
    car.run_ms(inputs, 800);
    inputs.drive_torque_nm = 0;
    car.run_ms(inputs, 200);  // coasting backwards: no drive, no brake

    const double road_wheel = params.steering_ratio.road_wheel_rad(kSteerDeg * std::numbers::pi / 180);
    const double kinematic = car.state.body.vx * std::tan(road_wheel) / params.wheelbase_m;
    CHECK(car.state.body.vx < -0.5 && car.state.body.vx > -2);
    CHECK(car.state.body.yaw_rate < 0);
    CHECK(std::abs(car.state.body.yaw_rate / kinematic - 1) < 0.05);
}

// Engaging the reverse gear does not change the car's motion: a car that still slides sideways and turns keeps its
// lateral speed and yaw rate, which only the tyres' side forces take away, at most mu g and its yaw moment's worth in
// a millisecond.
TEST(vehicle_engaging_reverse_keeps_a_slide) {
    Car car;
    car.init(0);
    car.state.body.vx = 0.5;
    car.state.body.vy = 1.5;
    car.state.body.yaw_rate = 0.3;
    Drive inputs;
    inputs.reverse = true;
    inputs.drive_torque_nm = 0;
    car.run_ms(inputs, 1);
    CHECK(std::abs(car.state.body.vy - 1.5) < 1.2 * kStandardGravity * kStepSeconds);
    CHECK(car.state.body.yaw_rate > 0.25);
}

// A brake that holds its wheel at rest is static friction: it gives only the torque that holds the wheel, at most
// k_b p. With the rear right wheel held at 193 bar and the rear left turning at 7.6 m/s, braked at 46 bar, the clutch
// in and the engine's overrun drag on the carrier (the wheels off the road), the carrier turns at w_L / 2, and with
// the open differential's equations above (dw_R/dt = 0, the held wheel's brake taking whatever its half-shaft passes)
//   (2 J + G^2 J_e / 2) dw_L/dt = T_d + 2 T_L,
// T_d the drive torque (negative: the drag) and T_L = -k_b p_L: the turning wheel slows. (Were the
// held brake's whole 1930 N m to reach the other wheel through the carrier, that would speed up against its own brake
// and the drag, gaining energy from nothing.) To 1e-6, and the wheels' and the engine's kinetic energy falls
// in every step (no rolling resistance: the wheels off the road).
TEST(vehicle_a_held_rear_wheel_passes_only_the_brake_torque_that_holds_it) {
    VehicleParams params = e92_m3();
    params.lsd_locking_nm_per_rad_s = 0;  // open
    params.rolling_resistance = 0;
    constexpr double kHeldBar = 193;
    constexpr double kTurningBar = 46;
    constexpr double kDragNm = -250;
    constexpr double kFirstGear = 4.055 * 3.846;
    constexpr int kMs = 100;
    Car car(params);
    car.init(27.4);  // 7.6 m/s
    car.state.omega_rad_s[Wheel::RR] = 0;
    Drive inputs;
    inputs.mu = PerWheel<double>::all(0);
    inputs.drive_torque_nm = kDragNm;
    inputs.gear_ratio = kFirstGear;
    for (Wheel wheel : kWheels) {
        car.caliper_bar[wheel] = wheel == Wheel::RR ? kHeldBar : wheel == Wheel::RL ? kTurningBar : 0;
        inputs.held[wheel] = true;
    }

    auto spin_energy = [&] {
        const double left = car.state.omega_rad_s[Wheel::RL];
        const double right = car.state.omega_rad_s[Wheel::RR];
        const double engine = (left + right) / 2 * kFirstGear;
        return 0.5 * params.wheel_inertia_kgm2 * (left * left + right * right) +
               0.5 * params.engine.inertia_kgm2 * engine * engine;
    };

    const double left_before = car.state.omega_rad_s[Wheel::RL];
    CHECK(left_before / 2 * kFirstGear * 60 / (2 * std::numbers::pi) > params.engine.idle_rpm);  // the clutch in
    double energy = spin_energy();
    double largest_rise_j = -1e9;
    double largest_right = 0;

    for (int ms = 0; ms < kMs; ms++) {
        car.run_ms(inputs, 1);
        const double now = spin_energy();
        largest_rise_j = std::max(largest_rise_j, now - energy);
        energy = now;
        largest_right = std::max(largest_right, std::abs(car.state.omega_rad_s[Wheel::RR]));
    }

    CHECK(car.state.omega_rad_s[Wheel::RL] / 2 * kFirstGear * 60 / (2 * std::numbers::pi) > params.engine.idle_rpm);
    const double turning_nm = -kBrakeNmPerBar[Wheel::RL] * kTurningBar;
    const double expected = (kDragNm + 2 * turning_nm) /
                            (2 * params.wheel_inertia_kgm2 + kFirstGear * kFirstGear * params.engine.inertia_kgm2 / 2);
    const double measured = (car.state.omega_rad_s[Wheel::RL] - left_before) / (kMs * kStepSeconds);
    CHECK(std::abs(measured / expected - 1) < 1e-6);
    CHECK_EQ(largest_right, 0.0);
    CHECK(largest_rise_j < 0);
    // the held wheel's brake gave what held it: half the drag and the turning wheel's reaction through the carrier
    const double held_nm = std::abs(kDragNm / 2 - (params.wheel_inertia_kgm2 * expected - turning_nm));
    CHECK(held_nm < kBrakeNmPerBar[Wheel::RR] * kHeldBar);
}

// The rear axle's sub-step (solve_rear_axle) against the conditions that define it, over random axles: every brake
// within +-k_b p; a brake whose wheel turns at the end gives k_b p against that turn, one whose wheel ends at rest
// gives at most that; the lock k times the end speeds' difference, within its limit, from the faster wheel to the
// slower; and the end speeds those torques give, w' = w_free + h A (x + l (-1, 1)). So neither the brakes nor the lock
// do positive work. Brakes off, light and far past what holds a wheel; the lock open, viscous, at its limit and locked;
// the clutch in and out.
TEST(vehicle_rear_axle_step_is_the_friction_solution) {
    std::mt19937 random(20261121);
    auto uniform = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(random); };
    auto pick = [&](std::initializer_list<double> values) {
        return *(values.begin() + std::uniform_int_distribution<size_t>(0, values.size() - 1)(random));
    };
    int solved = 0;
    int held = 0;
    constexpr int kAxles = 200000;

    for (int n = 0; n < kAxles; n++) {
        const double wheel_j = 1.2;
        const double mean_j = wheel_j + pick({0.0, 0.0, 22.0, 243 * 0.18 / 2});
        RearAxleProblem p{.free_left = pick({uniform(-60, 60), uniform(-0.05, 0.05), 0.0}),
                          .free_right = pick({uniform(-60, 60), uniform(-0.05, 0.05), 0.0}),
                          .own = 1 / (2 * mean_j) + 1 / (2 * wheel_j),
                          .cross = 1 / (2 * mean_j) - 1 / (2 * wheel_j),
                          .wheel_inertia = wheel_j,
                          .h = pick({5e-5, 1e-4, 1e-3}),
                          .lock_nm_per_rad_s = pick({0.0, 20.0, uniform(0, 5000), 1e9}),
                          .lock_max_nm = pick({1500.0, uniform(0, 200), 1e6}),
                          .brake_left_nm = pick({0.0, uniform(0, 300), uniform(0, 4000)}),
                          .brake_right_nm = pick({0.0, uniform(0, 300), uniform(0, 4000)})};
        const RearAxleSolution s = solve_rear_axle(p);
        solved += s.solved ? 1 : 0;
        if (!s.solved) {
            continue;
        }

        const double scale = 1e-9 * (1 + std::abs(p.free_left) + std::abs(p.free_right));
        const double torque_scale = 1e-9 * (1 + p.brake_left_nm + p.brake_right_nm + std::abs(s.lock_nm));
        auto brake_ok = [&](double torque, double brake, double speed) {
            if (std::abs(torque) > brake * (1 + 1e-12)) {
                return false;
            }
            return speed == 0 || std::abs(torque + (speed > 0 ? brake : -brake)) <= torque_scale;
        };
        CHECK(brake_ok(s.brake_left_nm, p.brake_left_nm, s.left));
        CHECK(brake_ok(s.brake_right_nm, p.brake_right_nm, s.right));
        CHECK(s.brake_left_nm * s.left <= 0 && s.brake_right_nm * s.right <= 0);
        const double lock_wanted = std::clamp(p.lock_nm_per_rad_s * (s.left - s.right), -p.lock_max_nm, p.lock_max_nm);
        CHECK(std::abs(s.lock_nm - lock_wanted) <= torque_scale + p.lock_nm_per_rad_s * 1e-3 * scale);
        CHECK(s.lock_nm * (s.left - s.right) >= -torque_scale * scale);
        const double left = p.free_left + p.h * (p.own * s.brake_left_nm + p.cross * s.brake_right_nm) -
                            p.h * s.lock_nm / p.wheel_inertia;
        const double right = p.free_right + p.h * (p.cross * s.brake_left_nm + p.own * s.brake_right_nm) +
                             p.h * s.lock_nm / p.wheel_inertia;
        CHECK(std::abs(left - s.left) <= scale);
        CHECK(std::abs(right - s.right) <= scale);
        held += s.left == 0 || s.right == 0 ? 1 : 0;
    }

    CHECK_EQ(solved, kAxles);
    CHECK(held > kAxles / 10);  // the held wheels, the case the solve is for, well represented
}

// Reverse drives the car backwards, straight; the brakes stop it and it stands; a forward gear sets it off forwards.
TEST(vehicle_drives_backwards_and_forwards_again) {
    Car car;
    car.init(0);
    Drive in;
    in.reverse = true;
    in.throttle = 0.3;
    car.run_ms(in, 3000);
    CHECK(car.state.body.vx < -2);
    CHECK(car.state.body.vx > -8);  // 7..29 km/h backwards after 3 s
    for (Wheel wheel : kWheels) {
        CHECK(car.wheel_kmh(wheel) < -5);
    }

    CHECK(car.state.body.ax_sensor < 0);
    CHECK(car.state.body.yaw_rate == 0);
    CHECK(car.state.body.vy == 0);  // straight: no lateral motion
    in.throttle = 0;
    in.pedal = 0.3;
    car.run_ms(in, 4000);
    CHECK(car.state.body.vx <= 0);
    CHECK(car.state.body.vx > -1e-6);
    CHECK(std::abs(car.state.body.ax) < 1e-6);  // stopped and standing
    for (Wheel wheel : kWheels) {
        CHECK(std::abs(car.wheel_kmh(wheel)) < 0.01);
    }

    // forward again from standstill
    in.reverse = false;
    in.pedal = 0;
    in.throttle = 0.2;
    car.run_ms(in, 2000);
    CHECK(car.state.body.vx > 1);
    CHECK(car.wheel_kmh(Wheel::RL) > 3);
    // braked (at 48 bar; 20 bar hold it) on a 20 % uphill in a forward gear: it stands, on
    // its tyres' carcasses once they have taken the slope's pull
    Car uphill;
    uphill.init(0);
    Drive held;
    held.slope = 0.2;
    held.pedal = 0.3;
    uphill.run_ms(held, 4000);
    CHECK(std::abs(uphill.state.body.vx) < 1e-6);
}

// The slip as a signal stays within +-1000 for a wheel that turns at rest.
TEST(vehicle_slip_signal_is_bounded_at_rest) {
    for (const double omega : {20.0, -20.0}) {
        Vehicle vehicle(e92_m3());
        vehicle.init(0);
        VehicleState state = vehicle.state();
        state.omega_rad_s[Wheel::RL] = omega;
        vehicle.set_state(state);
        vehicle.step(1e-4, {}, 1);
        CHECK_EQ(vehicle.state().tyre[Wheel::RL].slip, std::copysign(1000.0, omega));
    }
}

// A tyre whose load rises between sub-steps keeps the force its carcass carries: over a sub-step too short to lay slip
// down, the side force of a steady bend stays.
TEST(vehicle_tyre_load_change_keeps_the_carcass_force) {
    Vehicle vehicle(e92_m3());
    vehicle.init(100);
    VehicleInputs in;
    in.steer_deg = 20;
    for (int ms = 0; ms < 2000; ms++) {
        vehicle.step(0.001, in);
    }

    VehicleState state = vehicle.state();
    const double side_n = state.tyre[Wheel::FL].lateral_n;
    state.tyre[Wheel::FL].load_n *= 0.8;  // the load it had, by the state
    vehicle.set_state(state);
    vehicle.step(1e-7, in, 1);
    CHECK(side_n > 500);
    CHECK(std::abs(vehicle.state().tyre[Wheel::FL].lateral_n - side_n) < 1e-3 * side_n);
}

// The clutch is in above the engine's idle speed at the rear axle and slips below it.
TEST(vehicle_clutch_slips_below_idle) {
    const VehicleParams p = e92_m3();
    VehicleInputs in;
    in.drive_torque_nm = 0;
    in.gear_ratio = p.engine.overall_ratio(0);
    const double idle_kmh = p.engine.idle_rpm / in.gear_ratio * 2 * std::numbers::pi / 60 * p.tyre_radius_m * 3.6;
    for (const double share : {0.9, 1.1}) {
        Vehicle vehicle(p);
        vehicle.init(share * idle_kmh);
        vehicle.step(1e-4, in, 1);
        CHECK_EQ(vehicle.state().driveline.clutch_in, share > 1 ? 1.0 : 0.0);
    }
}
