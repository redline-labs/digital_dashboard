// The car against references of its own: the linear single-track model's steady cornering, the road's friction as the
// limit of cornering and braking, closed-form stops and coast-downs, the energy balance of a manoeuvre, and mirror
// symmetry.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/magic_formula.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// The mass the road forces accelerate in a straight line: the car's and its four wheels' inertia at the tyre's radius.
double effective_mass_kg(const VehicleParams& params) {
    return params.mass_kg + 4 * params.wheel_inertia_kgm2 / (params.tyre_radius_m * params.tyre_radius_m);
}

double drag_n_per_m2_s2(const VehicleParams& params) {
    return 0.5 * params.air_density_kg_m3 * params.drag_area_m2;
}

double rolling_n(const VehicleParams& params) {
    return params.rolling_resistance * params.mass_kg * kStandardGravity;
}

// The drive torque on the rear axle that holds a speed against the driving resistance.
double holding_torque_nm(const VehicleParams& params, double speed) {
    return (drag_n_per_m2_s2(params) * speed * speed + rolling_n(params)) * params.tyre_radius_m;
}

double static_wheel_load_n(const VehicleParams& params, bool rear) {
    const double cg_to_axle = rear ? params.cg_to_front_axle_m : params.wheelbase_m - params.cg_to_front_axle_m;
    return params.mass_kg * kStandardGravity * cg_to_axle / params.wheelbase_m / 2;
}

// An axle's cornering stiffness (N/rad, both tyres, at the static load, on the dry road, its compliance's scale).
double axle_cornering_stiffness(const VehicleParams& params, bool rear, double speed) {
    const TyreCoefficients& tyre = rear ? params.tyre_rear : params.tyre_front;
    const double scale = rear ? params.cornering_stiffness_scale_rear : params.cornering_stiffness_scale_front;
    return 2 * scale * cornering_stiffness(tyre, static_wheel_load_n(params, rear), params.tyre_road_friction, speed);
}

}  // namespace

// Steady cornering at small lateral acceleration against the linear single-track model (Gillespie, Fundamentals of
// Vehicle Dynamics, ch. 6; Milliken and Milliken, Race Car Vehicle Dynamics, ch. 5): each axle runs at the slip
// angle its share of the lateral force asks of its cornering stiffness at the static loads, alpha_f = m l_r a_y /
// (L C_f), alpha_r = m l_f a_y / (L C_r), and the steer angle is delta = L / R + K a_y with the understeer gradient
// K = m / L (l_r / C_f - l_f / C_r). The slip angles are measured from the body's motion (alpha_f = delta - beta -
// l_f r / v, alpha_r = l_r r / v - beta), at 90 km/h and two small steering angles (0.9 and 1.7 m/s^2). The
// measured tyre has ply steer and conicity (PHY1, PVY1: each tyre pulls about 0.002 of its stiffness sideways, mirrored
// on the other side), which no longer cancel across an axle once the load transfer loads the outer tyre: about 2.5 %
// more slip angle on both axles. What remains grows by about 1 % per m/s^2, the tyres leaving their linear range and
// the load transfer (a tyre's stiffness grows less than its load). The slip angles and K agree within 6 %.
TEST(vehicle_steady_cornering_follows_the_linear_single_track_model) {
    constexpr double kSpeed = 25;

    VehicleParams params = e92_m3();
    // (no rolling resistance: its moment on each wheel brakes the steered front tyres and takes its share off the
    // driven rear tyres' drive, combined slip the linear model leaves out: with it the gradient is about 2 % larger)
    params.rolling_resistance = 0;
    const double cg_to_rear = params.wheelbase_m - params.cg_to_front_axle_m;
    const double front_stiffness = axle_cornering_stiffness(params, false, kSpeed);
    const double rear_stiffness = axle_cornering_stiffness(params, true, kSpeed);
    const double gradient = params.mass_kg / params.wheelbase_m *
                            (cg_to_rear / front_stiffness - params.cg_to_front_axle_m / rear_stiffness);

    for (double steering_wheel_deg : {5.0, 10.0}) {
        Car car(params);
        car.init(kSpeed * 3.6);
        Drive inputs;
        inputs.steer_deg = steering_wheel_deg;
        inputs.drive_torque_nm = holding_torque_nm(params, kSpeed);
        car.run_ms(inputs, 3000);

        const BodyState& body = car.state.body;
        const double delta = params.steering_ratio.road_wheel_rad(steering_wheel_deg * std::numbers::pi / 180);
        const double beta = std::atan2(body.vy, body.vx);
        const double front_slip = delta - beta - params.cg_to_front_axle_m * body.yaw_rate / body.vx;
        const double rear_slip = cg_to_rear * body.yaw_rate / body.vx - beta;
        const double expected_front = params.mass_kg * cg_to_rear * body.ay / (params.wheelbase_m * front_stiffness);
        const double expected_rear =
            params.mass_kg * params.cg_to_front_axle_m * body.ay / (params.wheelbase_m * rear_stiffness);
        const double measured_gradient = (front_slip - rear_slip) / body.ay;

        CHECK(std::abs(body.ay - body.vx * body.yaw_rate) < 1e-3 * body.ay);  // steady: no change of v_y
        CHECK(std::abs(front_slip / expected_front - 1) < 0.06);
        CHECK(std::abs(rear_slip / expected_rear - 1) < 0.06);
        CHECK(std::abs(measured_gradient / gradient - 1) < 0.06);
    }
}

namespace {

// A steering ramp at a held speed (the drive torque a proportional speed control's): the largest lateral acceleration
// the car reaches.
double largest_lateral_acceleration(double mu, double speed) {
    Car car;
    car.init(speed * 3.6);
    const VehicleParams& params = car.params();
    Drive inputs;
    inputs.mu = PerWheel<double>::all(mu);
    double largest = 0;

    for (int ms = 0; ms < 6000; ms++) {
        inputs.steer_deg = 120.0 * ms / 6000;
        inputs.drive_torque_nm = holding_torque_nm(params, speed) + 2000 * (speed - car.state.body.vx);
        car.step(kStepSeconds, inputs);
        largest = std::max(largest, car.state.body.ay);
    }

    return largest;
}

}  // namespace

// The limit of cornering is the road's friction: the largest steady lateral acceleration is the tyres' peak lateral
// friction (at the static loads, the dataset's friction times the road's) times g, less what the load transfer costs
// (a tyre's friction falls with its load, PDY2, so the outer tyre gains less than the inner loses): between 0.85 and
// 1.01 of it (measured 0.93, a steering ramp at 80 km/h). And it scales with the road: on mu 0.5 half of it, a little
// more (up to 0.55) as the smaller load transfer costs less.
TEST(vehicle_lateral_limit_is_the_road_friction) {
    constexpr double kSpeed = 22;
    const VehicleParams params = e92_m3();
    const TyreConditions front_at{.load_n = static_wheel_load_n(params, false),
                                  .friction = params.tyre_road_friction,
                                  .sliding = params.tyre_road_sliding,
                                  .speed_m_s = kSpeed};
    double peak_n = 0;
    for (double degrees = 0.05; degrees < 20; degrees += 0.05) {
        peak_n = std::max(
            peak_n, magic_formula(params.tyre_front, 0, degrees * std::numbers::pi / 180, front_at).lateral_n * -1);
    }

    const double front_mu = peak_n / front_at.load_n;
    const double dry = largest_lateral_acceleration(1, kSpeed);
    const double wet = largest_lateral_acceleration(0.5, kSpeed);

    CHECK(dry < front_mu * kStandardGravity * 1.01);
    CHECK(dry > 0.85 * front_mu * kStandardGravity);
    CHECK(wet / dry > 0.5 && wet / dry < 0.55);
}

// A locked-wheel stop: no tyre passes more than its peak force (mu_x F_z at its load at that moment), so the car's
// deceleration is never more than the four peaks' sum and the driving resistance over its mass, at any millisecond.
// Locked, it slides at the road's sliding friction (tyre_road_sliding of the peak).
TEST(vehicle_braking_is_bounded_by_the_friction) {
    Car car;
    car.init(100);
    const VehicleParams& params = car.params();
    Drive inputs;
    inputs.pedal = 1;
    double worst_ratio = 0;

    for (int ms = 0; ms < 6000 && car.state.body.vx > 1; ms++) {
        car.step(kStepSeconds, inputs);
        double peaks_n = 0;

        for (Wheel wheel : kWheels) {
            const TyreConditions at{.load_n = car.state.tyre[wheel].load_n,
                                    .friction = params.tyre_road_friction,
                                    .sliding = params.tyre_road_sliding,
                                    .speed_m_s = car.state.body.vx};
            peaks_n += peak_longitudinal_force(is_rear(wheel) ? params.tyre_rear : params.tyre_front, at);
        }

        const double limit =
            (peaks_n + drag_n_per_m2_s2(params) * car.state.body.vx * car.state.body.vx + rolling_n(params)) /
            params.mass_kg;
        worst_ratio = std::max(worst_ratio, -car.state.body.ax / limit);
    }

    CHECK(worst_ratio < 1 + 1e-9);
}

// Braked at a fixed pressure below the wheels' limit from 100 km/h: m_eff dv/dt = -(F_b + f_r m g + k v^2), with
// F_b = sum k_b p / R the calipers' torques at the tyre's radius, gives the stopping distance in closed form,
// s = m_eff / (2 k) ln(1 + k v0^2 / (F_b + f_r m g)) (the work-energy theorem with the drag). Counted from the moment
// the calipers hold the master's pressure. Within 0.2 % (measured 0.04 and 0.08 %): the tyres' slip (a few %) makes
// the wheels' share of the inertia that much smaller than rolling, and the car rests the last cm/s on static friction.
TEST(vehicle_fixed_pressure_stop_matches_the_closed_form_distance) {
    for (double pedal : {0.35, 0.5}) {
        Car car;
        car.init(100);
        const VehicleParams& params = car.params();
        Drive inputs;
        inputs.pedal = pedal;
        const double bar = pedal * kFullPedalBar;

        while (std::abs(car.caliper_bar[Wheel::RR] - bar) > 0.01 * bar) {
            car.step(kStepSeconds, inputs);
        }

        const double start_speed = car.state.body.vx;
        double distance = 0;
        while (car.state.body.vx > 0) {
            const double before = car.state.body.vx;
            car.step(kStepSeconds, inputs);
            distance += (before + car.state.body.vx) / 2 * kStepSeconds;
        }

        double brake_n = 0;
        for (Wheel wheel : kWheels) {
            brake_n += kBrakeNmPerBar[wheel] * bar / params.tyre_radius_m;
        }

        const double k = drag_n_per_m2_s2(params);
        const double constant_n = brake_n + rolling_n(params);
        const double expected =
            effective_mass_kg(params) / (2 * k) * std::log(1 + k * start_speed * start_speed / constant_n);
        CHECK(std::abs(distance / expected - 1) < 0.002);
    }
}

// Coasting down from 120 km/h for 20 s, no drive, no brake: m_eff dv/dt = -(f_r m g + k v^2) integrates in closed
// form, v(t) = sqrt(a / b) tan(atan(v0 sqrt(b / a)) - sqrt(a b) t) with a = f_r m g / m_eff, b = k / m_eff (the
// coast-down test of SAE J2263 fits these two terms). The speed after 10 and 20 s within 0.01 % (measured under
// 1e-6): the vehicle integrates the same two forces, so what this checks is that nothing else acts on a coasting car
// (no drag of the brakes or the drive, no tyre force from a rolling wheel) and that 20000 steps do not drift.
TEST(vehicle_coast_down_follows_the_closed_form) {
    Car car;
    car.init(120);
    const VehicleParams& params = car.params();
    const double v0 = car.state.body.vx;
    const double a = rolling_n(params) / effective_mass_kg(params);
    const double b = drag_n_per_m2_s2(params) / effective_mass_kg(params);

    for (int seconds = 1; seconds <= 2; seconds++) {
        car.run_ms(Drive{}, 10000);
        const double t = 10.0 * seconds;
        const double expected = std::sqrt(a / b) * std::tan(std::atan(v0 * std::sqrt(b / a)) - std::sqrt(a * b) * t);
        CHECK(std::abs(car.state.body.vx / expected - 1) < 1e-4);
    }
}

namespace {

// The car's kinetic energy: the body's translation and yaw, the wheels' rotation.
double kinetic_energy_j(const Car& car) {
    const VehicleParams& params = car.params();
    const BodyState& body = car.state.body;
    double energy = 0.5 * params.mass_kg * (body.vx * body.vx + body.vy * body.vy) +
                    0.5 * params.yaw_inertia_kgm2 * body.yaw_rate * body.yaw_rate;

    for (Wheel wheel : kWheels) {
        energy += 0.5 * params.wheel_inertia_kgm2 * std::pow(car.state.omega_rad_s[wheel], 2);
    }

    return energy;
}

// The powers (W) that change it: the drive into the rear wheels, the brakes and the driving resistance out, and what
// the tyres dissipate slipping, sum over the wheels of F_x (omega R - v_along) - F_y v_across in each wheel's axes
// (the work the road forces do on the body less what the wheels' rotation gives them; Pacejka, ch. 1).
struct Powers {
    double drive;
    double brakes;
    double resistance;
    double tyre_slip;
};

Powers powers(const Car& car, const Drive& inputs) {
    const VehicleParams& params = car.params();
    const BodyState& body = car.state.body;
    const double cg_to_rear = params.wheelbase_m - params.cg_to_front_axle_m;
    const double steer = params.steering_ratio.road_wheel_rad(inputs.steer_deg * std::numbers::pi / 180);
    Powers p{};
    p.drive = inputs.drive_torque_nm / 2 * (car.state.omega_rad_s[Wheel::RL] + car.state.omega_rad_s[Wheel::RR]);
    p.resistance = (drag_n_per_m2_s2(params) * body.vx * body.vx + rolling_n(params)) * std::abs(body.vx);

    for (Wheel wheel : kWheels) {
        const bool rear = is_rear(wheel);
        const double side = is_right_side(wheel) ? 1 : -1;
        const double track = rear ? params.track_rear_m : params.track_front_m;
        const double ahead = rear ? -cg_to_rear : params.cg_to_front_axle_m;
        const double angle = rear ? 0 : steer;
        const double forward = body.vx + side * body.yaw_rate * track / 2;
        const double sideways = body.vy + ahead * body.yaw_rate;
        const double along = forward * std::cos(angle) + sideways * std::sin(angle);
        const double across = sideways * std::cos(angle) - forward * std::sin(angle);
        const double omega = car.state.omega_rad_s[wheel];
        const TyreState& tyre = car.state.tyre[wheel];

        p.brakes += kBrakeNmPerBar[wheel] * car.caliper_bar[wheel] * std::abs(omega);
        p.tyre_slip += tyre.longitudinal_n * (omega * params.tyre_radius_m - along) - tyre.lateral_n * across;
    }

    return p;
}

}  // namespace

// The energy balance over a manoeuvre: accelerating out of a bend, then braking in it: the kinetic energy's change is
// the drive's work less the brakes', the driving resistance's and the tyres' slip losses, each integrated over the run
// from the vehicle's states every millisecond (trapezoidal). Within 0.2 % of the energy turned over (the work in plus
// the work out; measured 0.05 %): the powers are sampled at the steps' ends where the vehicle integrates within them,
// and the differential's lock dissipates a little that is not counted. A vehicle that made or lost energy (a force
// applied twice, a wrong sign in a transform, a brake that drives) misses by far more.
TEST(vehicle_energy_balance_over_a_manoeuvre) {
    Car car;
    car.init(60);
    Drive inputs;
    inputs.steer_deg = 40;
    inputs.drive_torque_nm = 900;
    double turned_over_j = 0;
    double bend_yaw_rate = 0;
    double balance_j = 0;
    const double start_j = kinetic_energy_j(car);
    Powers previous = powers(car, inputs);

    for (int ms = 0; ms < 6000; ms++) {
        inputs.drive_torque_nm = ms < 3000 ? 900 : 0;
        inputs.pedal = ms < 3000 ? 0 : 0.3;
        car.step(kStepSeconds, inputs);
        const Powers now = powers(car, inputs);
        const double in_w = (previous.drive + now.drive) / 2;
        const double out_w =
            (previous.brakes + now.brakes + previous.resistance + now.resistance + previous.tyre_slip + now.tyre_slip) /
            2;
        balance_j += (in_w - out_w) * kStepSeconds;
        turned_over_j += (std::abs(in_w) + std::abs(out_w)) * kStepSeconds;
        previous = now;
        bend_yaw_rate = ms == 3000 ? car.state.body.yaw_rate : bend_yaw_rate;
    }

    const double change_j = kinetic_energy_j(car) - start_j;
    CHECK(bend_yaw_rate > 0.2);
    CHECK(car.state.body.vx > 5);
    CHECK(std::abs(change_j - balance_j) < 0.002 * turned_over_j);
}

namespace {

// The car's and the road's mirror image: left and right wheels swapped (their inputs and brakes).
Wheel mirrored(Wheel wheel) {
    switch (wheel) {
        case Wheel::FL: return Wheel::FR;
        case Wheel::FR: return Wheel::FL;
        case Wheel::RL: return Wheel::RR;
        case Wheel::RR: return Wheel::RL;
    }

    std::unreachable();
}

}  // namespace

// Mirror symmetry of a whole manoeuvre: braking in a bend on split friction with each wheel's brake cycling, static
// negative camber, the measured tyres (measured as right ones, so the left ones are mirrored: their ply steer and
// conicity point the other way). The mirrored manoeuvre (the other way round the bend, the friction and the brakes
// swapped side to side) gives the mirrored car: lateral speed, yaw rate and roll negated, the wheels swapped, to
// round-off.
TEST(vehicle_braking_in_a_bend_on_split_friction_mirrors) {
    VehicleParams params = e92_m3();
    params.camber_front_deg = -1.5;
    params.camber_rear_deg = -1.8;
    params.camber_per_roll_front = 0.6;

    auto drive = [&](bool mirror) {
        Car car(params);
        car.init(90);

        for (int ms = 0; ms < 2500; ms++) {
            Drive inputs;
            inputs.steer_deg = (mirror ? -1 : 1) * 35;
            inputs.pedal = ms < 300 ? 0 : 0.7;
            const PerWheel<double> mu = {{0.4, 0.9, 0.5, 1.0}};
            Drive cycled;
            cycle_brakes(ms, cycled);

            for (Wheel wheel : kWheels) {
                inputs.mu[wheel] = mu[mirror ? mirrored(wheel) : wheel];
                inputs.held[wheel] = cycled.held[mirror ? mirrored(wheel) : wheel];
                inputs.released[wheel] = cycled.released[mirror ? mirrored(wheel) : wheel];
            }

            car.step(kStepSeconds, inputs);
        }

        return car;
    };

    const Car left = drive(false);
    const Car right = drive(true);
    auto same = [](double a, double b) { return std::abs(a - b) <= 1e-9 * std::max(1.0, std::abs(a)); };

    CHECK(std::abs(left.state.body.yaw_rate) > 0.05);
    CHECK(same(left.state.body.vx, right.state.body.vx));
    CHECK(same(left.state.body.vy, -right.state.body.vy));
    CHECK(same(left.state.body.yaw_rate, -right.state.body.yaw_rate));
    CHECK(same(left.state.body.roll, -right.state.body.roll));
    CHECK(same(left.state.body.pitch, right.state.body.pitch));

    for (Wheel wheel : kWheels) {
        CHECK(same(left.state.omega_rad_s[wheel], right.state.omega_rad_s[mirrored(wheel)]));
        CHECK(same(left.caliper_bar[wheel], right.caliper_bar[mirrored(wheel)]));
        CHECK(same(left.state.tyre[wheel].lateral_n, -right.state.tyre[mirrored(wheel)].lateral_n));
    }
}

// A symmetric car rolls straight: static camber leans both sides' tops in, the measured tyre is mirrored on the left;
// their camber thrust, ply steer and conicity cancel across each axle, so with the steering straight the car keeps no
// yaw and no lateral speed (exactly: the mirrored terms are the same numbers).
TEST(vehicle_symmetric_camber_rolls_straight) {
    VehicleParams params = e92_m3();
    params.camber_front_deg = -2;
    params.camber_rear_deg = -2;
    Car car(params);
    car.init(120);
    Drive inputs;
    inputs.drive_torque_nm = holding_torque_nm(params, car.state.body.vx);
    car.run_ms(inputs, 2000);

    CHECK(std::abs(car.state.tyre[Wheel::FL].lateral_n) > 5);  // each tyre does pull (its camber thrust and ply steer)
    CHECK(std::abs(car.state.tyre[Wheel::FL].lateral_n + car.state.tyre[Wheel::FR].lateral_n) < 1e-9);
    CHECK_EQ(car.state.body.yaw_rate, 0.0);
    CHECK_EQ(car.state.body.vy, 0.0);
}
