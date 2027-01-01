// How the car handles: its steady yaw rate against the linear single-track model, load transfer, roll, camber, the
// relaxation of its tyres' forces down to rest, split friction, spins, and the differential with the engine on it.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_catalogue.h"
#include "vehicle_dynamics/tyre_transient.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// The static load on each wheel of an axle (N).
double static_wheel_load_n(const VehicleParams& p, bool rear) {
    const double cg_to_axle = rear ? p.cg_to_front_axle_m : p.wheelbase_m - p.cg_to_front_axle_m;
    return p.mass_kg * kStandardGravity * cg_to_axle / p.wheelbase_m / 2;
}

// An axle's cornering stiffness (N/rad): its two tyres' at the static load on the dry road, times its scale.
double axle_cornering_stiffness(const VehicleParams& p, bool rear, double speed_m_s) {
    const TyreCoefficients& tyre = rear ? p.tyre_rear : p.tyre_front;
    const double scale = rear ? p.cornering_stiffness_scale_rear : p.cornering_stiffness_scale_front;
    return 2 * cornering_stiffness(tyre, static_wheel_load_n(p, rear), p.tyre_road_friction, speed_m_s) * scale;
}

// The understeer gradient K (rad per m/s^2) of the linear single-track model with the car's values.
double understeer_gradient(const VehicleParams& p, double speed_m_s) {
    const double cg_to_rear = p.wheelbase_m - p.cg_to_front_axle_m;
    return p.mass_kg / p.wheelbase_m *
           (cg_to_rear / axle_cornering_stiffness(p, false, speed_m_s) -
            p.cg_to_front_axle_m / axle_cornering_stiffness(p, true, speed_m_s));
}

double axle_load(const Car& car, Wheel left, Wheel right) {
    return car.state.tyre[left].load_n + car.state.tyre[right].load_n;
}

}  // namespace

// The static axle loads come from the centre of gravity's position, and their sum is the weight: a car at rest on a
// level road stays at rest.
TEST(vehicle_at_rest) {
    Car car;
    car.init(0);
    car.run_ms(Drive{}, 500);
    CHECK_EQ(car.state.body.vx, 0.0);
    CHECK_EQ(car.state.body.yaw_rate, 0.0);
    const VehicleParams& params = car.params();
    const double front = car.state.tyre[Wheel::FL].load_n + car.state.tyre[Wheel::FR].load_n;
    const double rear = car.state.tyre[Wheel::RL].load_n + car.state.tyre[Wheel::RR].load_n;
    CHECK(std::abs(front - params.mass_kg * kStandardGravity * (params.wheelbase_m - params.cg_to_front_axle_m) /
                               params.wheelbase_m) < 1e-6);
    CHECK(std::abs(front + rear - params.mass_kg * kStandardGravity) < 1e-6);
}

// Steady state at a small steering angle: the yaw rate follows the linear single-track model's
// r = v delta / (L + K v^2), K from the car's masses and cornering stiffnesses. The preset's characteristic
// speed sqrt(L / K) lies between the 105 and 142 km/h that the brake controller's own model takes as possible.
TEST(vehicle_steady_state_yaw_gain) {
    constexpr double kSpeed = 20;  // m/s
    Car car;
    const VehicleParams& params = car.params();
    const double gradient = understeer_gradient(params, kSpeed);
    const double characteristic_kmh = std::sqrt(params.wheelbase_m / gradient) * 3.6;
    CHECK(characteristic_kmh > 105 && characteristic_kmh < 142);

    constexpr double kSteeringWheelDeg = 10;  // about 1.2 m/s^2 lateral: the linear range
    car.init(kSpeed * 3.6);
    Drive in;
    in.steer_deg = kSteeringWheelDeg;
    // the drive torque that holds the speed against the driving resistance
    in.drive_torque_nm = (0.5 * params.air_density_kg_m3 * params.drag_area_m2 * kSpeed * kSpeed +
                          params.rolling_resistance * params.mass_kg * kStandardGravity) *
                         params.tyre_radius_m;
    car.run_ms(in, 4000);

    const double v = car.state.body.vx;
    const double front_angle = params.steering_ratio.road_wheel_rad(kSteeringWheelDeg * std::numbers::pi / 180);
    const double expected = v * front_angle / (params.wheelbase_m + gradient * v * v);
    CHECK(std::abs(v - kSpeed) < 0.5);
    CHECK(std::abs(car.state.body.yaw_rate - expected) < 0.03 * expected);
    CHECK(std::abs(car.state.body.ay - v * car.state.body.yaw_rate) < 0.03 * std::abs(car.state.body.ay));
}

// The set's cornering stiffness scales make each axle's stiffness on the dry road at the static load, at 100 km/h, that
// of the brake controller's own single-track model of the car (N/rad per axle). From 60 to 140 km/h the speed gradients
// move both axles alike, a few percent.
TEST(tyre_set_fits_the_yaw_reference) {
    const VehicleParams params = e92_m3();
    for (const auto& [rear, wanted] : {std::pair{false, 162322.0}, std::pair{true, 274251.0}}) {
        CHECK(std::abs(axle_cornering_stiffness(params, rear, 100 / 3.6) / wanted - 1) < 0.001);
        for (double kmh : {60.0, 140.0}) {
            CHECK(std::abs(axle_cornering_stiffness(params, rear, kmh / 3.6) / wanted - 1) < 0.04);
        }
    }
}

// Relaxation: after a step of the steering the front tyre's slip angle as its force sees it builds up over the
// distance the tyre rolls, its relaxation length (about 0.54 m at its load): at 20 m/s a time constant of 27 ms.
// Without relaxation the force follows the slip angle at once.
TEST(vehicle_tyre_relaxation_step) {
    auto followed_after = [](double relaxation_scale, int ms) {
        VehicleParams params = e92_m3();
        params.tyre_relaxation_scale = relaxation_scale;
        Car car(params);
        car.init(72);
        Drive in;
        car.run_ms(in, 200);
        in.steer_deg = 20;
        car.run_ms(in, ms);
        const TyreState& front = car.state.tyre[Wheel::FL];
        return front.lagged_tan_slip_angle / std::tan(front.slip_angle_rad);
    };

    const VehicleParams params = e92_m3();
    const double sigma_m = relaxation_lengths(params.tyre_front, static_wheel_load_n(params, false)).lateral_m;
    CHECK(sigma_m > 0.5 && sigma_m < 0.6);
    for (int ms : {5, 10}) {
        const double expected = 1 - std::exp(-20 * ms * 0.001 / sigma_m);
        CHECK(std::abs(followed_after(1, ms) - expected) < 0.03);
    }

    // with lengths a hundredth as long the force follows at once; without any (0) the carcass has no stiffness to stand
    // on, and the vehicle refuses it
    CHECK(std::abs(followed_after(0.01, 5) - 1) < 0.01);
    VehicleParams without = params;
    without.tyre_relaxation_scale = 0;
    CHECK(without.unusable().find("tyre_relaxation_scale") != std::string::npos);
}

// The wheel's own ground velocity and slip (TyreState::ground_speed_m_s, slip): along the wheel's plane, the front
// turned by the steer angle, and the slip against it, (omega R - v) / |v|, which the contact point's slip follows. In a
// steady curve the contact point's slip has caught up with the wheel's; a steered wheel rolls along its own heading,
// slower than the body's vx in a curve.
TEST(vehicle_tyre_ground_speed_and_slip) {
    Car car;
    car.init(72);
    Drive in;
    in.steer_deg = 90;
    car.run_ms(in, 500);

    for (Wheel wheel : kWheels) {
        const TyreState& tyre = car.state.tyre[wheel];
        const double reference = std::abs(tyre.ground_speed_m_s);
        const double omega_r = car.state.omega_rad_s[wheel] * car.params().tyre_radius_m;
        CHECK(std::abs(tyre.slip - tyre.lagged_slip) < 1e-4);
        CHECK(std::abs(tyre.slip - (omega_r - tyre.ground_speed_m_s) / reference) < 1e-3);
        CHECK(std::abs(tyre.ground_speed_m_s - car.state.body.vx) < 1);  // within the yaw rate's track share
    }

    // braked to a lock: the tread stands, the slip is -1 against the wheel's own velocity
    in.pedal = 1;
    car.run_ms(in, 500);
    for (Wheel wheel : kWheels) {
        CHECK(car.state.tyre[wheel].ground_speed_m_s > 5);
        CHECK(car.state.tyre[wheel].slip < -0.9);
    }
}

// A stop braked to locked wheels ends at rest on the tyres: no wheel turning, the car settled (below a micrometre a
// second), and its tyres hold it with deflected carcasses, which on a flat road carry nothing in all (the four
// longitudinal forces sum to within a newton of 0, the drag gone with the speed); each tyre's patch stuck again, its
// contact slips on the rising branch (their lengths above the sliding floor's).
TEST(vehicle_tyre_relaxation_stop_settles) {
    Car car;
    car.init(50);
    Drive in;
    in.pedal = 1;
    car.run_ms(in, 8000);
    CHECK(std::abs(car.state.body.vx) < 1e-6);

    double sum_n = 0;
    for (Wheel wheel : kWheels) {
        CHECK(car.wheel_kmh(wheel) == 0);
        sum_n += car.state.tyre[wheel].longitudinal_n;
        CHECK(car.state.tyre[wheel].relaxation.longitudinal_m > kMinRelaxationLength);
    }

    CHECK(std::abs(sum_n) < 1);
}

// A stop to rest without locking the wheels, straight, in a bend and in a crawl at full lock: the carcass's springs
// (the single contact point model's lag) do not make the wheels or the car oscillate on the way down. Checked over the
// stop: every wheel's speed only falls and the yaw rate only falls towards 0 (each to within a hundredth of its
// scale), and the car comes to rest. It rolls back only as its tyres' carcasses unwind once the wheels stand: no
// further than their deflection when the car came to rest (the largest tyre's, its forces over its carcass's
// stiffnesses, F / C per direction: at full lock the steered tyres' lateral deflection unwinds along the car too), and
// the unwinding, critically damped, does not swing it forwards again past a tenth of that.
TEST(vehicle_tyre_relaxation_stop_without_oscillation) {
    struct Stop {
        double start_kmh, steer_deg, pedal;
    };
    // about 0.5 g on the dry road, no wheel locks; and the convergence test's crawl, braked gently from 7 km/h
    for (const Stop& stop : {Stop{40, 0, 0.15}, Stop{40, 180, 0.15}, Stop{7, 450, 0.05}}) {
        Car car;
        car.init(stop.start_kmh);
        const VehicleParams& params = car.params();
        Drive in;
        in.steer_deg = stop.steer_deg;
        car.run_ms(in, 1000);  // settled in the bend
        in.pedal = stop.pedal;
        PerWheel<double> last_kmh;
        for (Wheel wheel : kWheels) {
            last_kmh[wheel] = car.wheel_kmh(wheel);
        }

        double last_yaw = std::abs(car.state.body.yaw_rate);
        double largest_rise_kmh = 0;
        double largest_yaw_rise = 0;
        double deflection_m = -1;  // the largest tyre's, when the car first stopped
        double travel_m = 0;       // from there
        double back_m = 0;         // the furthest back
        double forward_again_m = 0;
        int ms = 0;
        for (; ms < 10000 && !(deflection_m >= 0 && std::hypot(car.state.body.vx, car.state.body.vy) < 1e-6); ms++) {
            car.run_ms(in, 1);
            for (Wheel wheel : kWheels) {
                largest_rise_kmh = std::max(largest_rise_kmh, car.wheel_kmh(wheel) - last_kmh[wheel]);
                last_kmh[wheel] = car.wheel_kmh(wheel);
            }

            largest_yaw_rise = std::max(largest_yaw_rise, std::abs(car.state.body.yaw_rate) - last_yaw);
            last_yaw = std::abs(car.state.body.yaw_rate);
            if (deflection_m < 0 && car.state.body.vx <= 0) {
                deflection_m = 0;
                for (Wheel wheel : kWheels) {
                    const TyreState& tyre = car.state.tyre[wheel];
                    const TyreConditions at{.load_n = tyre.load_n,
                                            .camber_rad = tyre.camber_rad,
                                            .cornering_stiffness_scale = is_rear(wheel)
                                                                             ? params.cornering_stiffness_scale_rear
                                                                             : params.cornering_stiffness_scale_front};
                    const CarcassStiffness c =
                        carcass_stiffness(is_rear(wheel) ? params.tyre_rear : params.tyre_front, at);
                    deflection_m =
                        std::max(deflection_m, std::hypot(tyre.carcass_longitudinal_n / c.longitudinal_n_per_m,
                                                          tyre.carcass_lateral_n / c.lateral_n_per_m));
                }
            } else if (deflection_m >= 0) {
                travel_m += car.state.body.vx * 0.001;
                back_m = std::min(back_m, travel_m);
                forward_again_m = std::max(forward_again_m, travel_m - back_m);
            }
        }

        CHECK(ms < 10000);  // at rest
        CHECK(largest_rise_kmh < 0.01 * stop.start_kmh);
        CHECK(largest_yaw_rise < 1e-3);  // rad/s per ms
        CHECK(deflection_m > 0);
        CHECK(-back_m <= deflection_m);
        CHECK(forward_again_m <= 0.1 * deflection_m);
    }
}

// A car braked to locked front wheels in a curve runs straight on: with the front tyres sliding the steering has
// nothing to turn the car with, and the yaw rate collapses against the rolling car's.
TEST(vehicle_locked_front_axle_does_not_steer) {
    auto yaw_after_braking = [](double front_brake_bar) {
        Car car;
        car.init(60);
        Drive in;
        in.steer_deg = 45;
        car.run_ms(in, 1500);  // settled in the curve

        in.brake_bar = front_brake_bar;
        in.held[Wheel::RL] = true;  // the rear brakes stay off
        in.held[Wheel::RR] = true;
        car.run_ms(in, 400);

        return std::make_pair(car.state.body.yaw_rate, car.wheel_kmh(Wheel::FL));
    };

    const auto [rolling_yaw, rolling_kmh] = yaw_after_braking(0);
    const auto [locked_yaw, locked_kmh] = yaw_after_braking(150);
    CHECK(rolling_yaw > 0.2);
    CHECK(locked_kmh < 1);  // locked
    CHECK(locked_yaw < 0.5 * rolling_yaw);
}

// On split friction each tyre corners with its own friction: the car with ice under its left wheels holds less
// lateral acceleration than on the dry, and more than on ice all round.
TEST(vehicle_split_mu_lateral_per_wheel) {
    auto lateral_after = [](PerWheel<double> mu) {
        Car car;
        car.init(80);
        Drive in;
        in.steer_deg = 90;
        in.mu = mu;
        car.run_ms(in, 2000);
        return car.state.body.ay;
    };

    const double dry = lateral_after(PerWheel<double>::all(1));
    const double split = lateral_after({{0.1, 1, 0.1, 1}});
    const double ice = lateral_after(PerWheel<double>::all(0.1));
    CHECK(split < 0.85 * dry);
    CHECK(split > 2 * ice);
}

// Braking moves load to the front axle, m h a_x / L once the body has pitched; the loads still sum to the weight, and
// the dive adds to the deceleration the accelerometer reads.
TEST(vehicle_load_transfer_braking) {
    Car car;
    const VehicleParams& params = car.params();
    const double static_front =
        params.mass_kg * kStandardGravity * (params.wheelbase_m - params.cg_to_front_axle_m) / params.wheelbase_m;
    car.init(100);
    Drive in;
    in.pedal = 0.5;  // 80 bar: about 0.8 g
    car.run_ms(in, 2000);
    const double front = axle_load(car, Wheel::FL, Wheel::FR);
    const double rear = axle_load(car, Wheel::RL, Wheel::RR);
    CHECK(car.state.body.ax < -7);
    CHECK(std::abs(car.state.body.pitch_rate) < 1e-3);  // the body has settled
    const double transfer = -params.mass_kg * params.cg_height_m * car.state.body.specific_force_x / params.wheelbase_m;
    CHECK(std::abs(front - static_front - transfer) < 0.01 * transfer);
    CHECK(std::abs(front + rear - params.mass_kg * kStandardGravity) < 1);
    CHECK(car.state.body.ax_sensor < car.state.body.ax);
    CHECK(car.state.body.pitch > 0);  // nose down
}

// In a steady left curve the right (outer) wheels carry more: m h a_y / track in all. The front axle takes its mass
// share over its roll centre and its roll stiffness's share of the rest, 55 % in all with the preset. The body
// rolls to the outside and the lateral accelerometer reads more than a_y.
TEST(vehicle_load_transfer_cornering) {
    Car car;
    const VehicleParams& params = car.params();
    car.init(80);
    Drive in;
    in.steer_deg = 60;
    in.drive_torque_nm = 500;
    car.run_ms(in, 3000);
    const double ay = car.state.body.ay;
    CHECK(ay > 5);
    CHECK(std::abs(car.state.body.roll_rate) < 1e-3);  // settled

    const double front_moment =
        (car.state.tyre[Wheel::FR].load_n - car.state.tyre[Wheel::FL].load_n) / 2 * params.track_front_m;
    const double rear_moment =
        (car.state.tyre[Wheel::RR].load_n - car.state.tyre[Wheel::RL].load_n) / 2 * params.track_rear_m;
    const double total = params.mass_kg * params.cg_height_m * ay;
    CHECK(std::abs(front_moment + rear_moment - total) < 0.01 * total);
    const double roll_axis_height =
        params.roll_centre_height_front_m + (params.roll_centre_height_rear_m - params.roll_centre_height_front_m) *
                                                params.cg_to_front_axle_m / params.wheelbase_m;
    const double front_expected =
        params.mass_kg * ay *
        ((params.wheelbase_m - params.cg_to_front_axle_m) / params.wheelbase_m * params.roll_centre_height_front_m +
         params.roll_stiffness_front_share * (params.cg_height_m - roll_axis_height));
    CHECK(std::abs(front_moment - front_expected) < 0.01 * total);
    CHECK(std::abs(front_moment / total - 0.55) < 0.01);
    CHECK(std::abs(car.state.body.roll - params.roll_gradient_deg_per_g * std::numbers::pi / 180 * ay /
                                             kStandardGravity) < 0.01 * car.state.body.roll);
    CHECK(car.state.body.roll > 0);
    CHECK(std::abs(car.state.body.ay_sensor - (car.state.body.ay + kStandardGravity * std::sin(car.state.body.roll))) <
          1e-9);
    CHECK(car.state.body.ay_sensor > car.state.body.ay);
}

// A high centre of gravity in a hard curve: the inner front wheel lifts off (no load, no force); the loads still sum to
// the weight.
TEST(vehicle_inner_wheel_lift_off) {
    VehicleParams tall = e92_m3();
    CHECK(tall.set_vehicle("cg_height_m", 1.5));
    Car car(tall);
    car.init(80);
    Drive in;
    in.steer_deg = 120;
    in.drive_torque_nm = 1500;
    car.run_ms(in, 1200);

    CHECK_EQ(car.state.tyre[Wheel::FL].load_n, 0.0);
    CHECK_EQ(car.state.tyre[Wheel::FL].lateral_n, 0.0);
    double sum = 0;
    for (Wheel wheel : kWheels) {
        sum += car.state.tyre[wheel].load_n;
    }

    CHECK(std::abs(sum - tall.mass_kg * kStandardGravity) < 1);
}

// The body's roll after a step of the steering: a damped spring. At its default damping ratio (0.45) it overshoots
// the angle it settles at, critically damped (1) much less; either way it settles at the gradient's angle. The roll
// centres' share of the transfer is there at once, before the body has rolled.
TEST(vehicle_body_roll_step) {
    auto roll_after_step = [](double damping_ratio) {
        VehicleParams params = e92_m3();
        params.roll_damping_ratio = damping_ratio;
        Car car(params);
        car.init(80);
        Drive in;
        car.run_ms(in, 100);
        in.steer_deg = 30;
        car.run_ms(in, 10);

        // at once: no roll yet, but the outer wheels already carry the roll centres' share
        CHECK(std::abs(car.state.body.roll) < 0.01 * std::numbers::pi / 180);
        const double front_moment =
            (car.state.tyre[Wheel::FR].load_n - car.state.tyre[Wheel::FL].load_n) / 2 * params.track_front_m;
        const double geometric = params.mass_kg * (params.wheelbase_m - params.cg_to_front_axle_m) /
                                 params.wheelbase_m * car.state.body.ay * params.roll_centre_height_front_m;
        CHECK(car.state.body.ay > 1);
        CHECK(front_moment > 0.9 * geometric);

        double peak = 0;
        for (int ms = 0; ms < 3000; ms++) {
            car.run_ms(in, 1);
            peak = std::max(peak, car.state.body.roll);
        }

        const double steady =
            params.roll_gradient_deg_per_g * std::numbers::pi / 180 * car.state.body.ay / kStandardGravity;
        CHECK(std::abs(car.state.body.roll - steady) < 0.01 * steady);
        return peak / car.state.body.roll;
    };

    // (the lateral acceleration itself peaks a little before it settles, so even the damped roll peaks above its end)
    CHECK(roll_after_step(0.45) > roll_after_step(1.0) + 0.05);
}

// Camber: the static camber leans the tops in (ISO: the left wheels' to the right), and in a left curve the body's
// roll to the right takes the wheels' tops with it by the camber per roll.
TEST(vehicle_camber_follows_roll) {
    VehicleParams params = e92_m3();
    params.camber_front_deg = -1.5;
    params.camber_per_roll_front = 0.7;
    Car car(params);
    car.init(80);
    Drive in;
    in.steer_deg = 60;
    car.run_ms(in, 2000);
    CHECK(car.state.body.roll > 1 * std::numbers::pi / 180);
    const double static_rad = 1.5 * std::numbers::pi / 180;
    // (within the last sub-step's change of roll: the tyres saw the roll at its start)
    CHECK(std::abs(car.state.tyre[Wheel::FL].camber_rad - (static_rad + 0.7 * car.state.body.roll)) < 1e-5);
    CHECK(std::abs(car.state.tyre[Wheel::FR].camber_rad - (-static_rad + 0.7 * car.state.body.roll)) < 1e-5);
    CHECK(std::abs(car.state.tyre[Wheel::RR].camber_rad) < 1e-12);  // the rear upright
}

// An engine's drive torque reaches the rear wheels whatever its sign: the overrun's drag slows the coasting car more
// than rolling free does.
TEST(vehicle_overrun_drag_reaches_the_wheels) {
    auto speed_after_coasting = [](double drive_torque_nm) {
        Car car;
        car.init(80);
        Drive in;
        in.drive_torque_nm = drive_torque_nm;
        car.run_ms(in, 2000);
        return car.state.body.vx;
    };

    CHECK(speed_after_coasting(-400) < speed_after_coasting(0) - 0.5);
}

// The open differential with the engine's inertia on its carrier. A rear wheel on ice spins up more slowly with the
// engine coupled (its inertia times the ratio squared) than alone; braking the spinning wheel passes the brake's
// torque across, and the wheel on the grip drives harder (brake-based traction control).
TEST(vehicle_open_differential_and_engine_inertia) {
    constexpr double kFirstGear = 4.055 * 3.846;
    auto launch = [](double gear_ratio, bool brake_spinning_wheel) {
        VehicleParams open = e92_m3();
        CHECK(open.set_vehicle("lsd_locking_nm_per_rad_s", 0));
        Car car(open);
        car.init(20);
        Drive in;
        in.drive_torque_nm = 1200;
        in.gear_ratio = gear_ratio;
        in.mu = {{1, 1, 0.05, 1}};  // the left rear on ice
        car.run_ms(in, 300);
        const double spin_up_kmh = car.wheel_kmh(Wheel::RL) - car.wheel_kmh(Wheel::RR);
        const double free_drive_n = car.state.tyre[Wheel::RR].longitudinal_n;

        if (brake_spinning_wheel) {
            in.pedal = 0.4;
            in.held = {{true, true, false, true}};  // the left rear's brake only
        }
        car.run_ms(in, 300);

        return std::pair{spin_up_kmh, car.state.tyre[Wheel::RR].longitudinal_n - free_drive_n};
    };

    const auto [alone_spin, alone_gain] = launch(0, false);
    const auto [coupled_spin, coupled_gain] = launch(kFirstGear, false);
    const auto [braked_spin, braked_gain] = launch(kFirstGear, true);
    CHECK(alone_spin > 20);
    CHECK(coupled_spin < 0.5 * alone_spin);
    CHECK(std::abs(coupled_gain) < 100);  // open: the grip side drives no harder than the ice side
    CHECK(braked_gain > 1000);            // N more on the grip side
}

// The speed-sensing lock passes torque from the faster rear wheel to the slower one, more the larger their
// difference; an open differential (no lock) passes none.
TEST(vehicle_differential_lock) {
    auto grip_side_drive = [](double locking) {
        VehicleParams params = e92_m3();
        CHECK(params.set_vehicle("lsd_locking_nm_per_rad_s", locking));
        Car car(params);
        car.init(20);
        Drive in;
        in.drive_torque_nm = 1200;
        in.mu = {{1, 1, 0.05, 1}};
        car.run_ms(in, 300);
        CHECK(locking == 0 || car.state.driveline.lock_torque_nm > 0);  // from the spinning left to the right
        return car.state.tyre[Wheel::RR].longitudinal_n;
    };

    CHECK(grip_side_drive(20) > grip_side_drive(0) + 200);
}

// Downforce adds 0.5 rho cl A v^2 to its axle's load (none by default).
TEST(vehicle_downforce) {
    VehicleParams winged = e92_m3();
    CHECK(winged.set_vehicle("downforce_area_rear_m2", 0.5));
    Car plain;
    Car car(winged);
    plain.init(200);
    car.init(200);
    plain.run_ms(Drive{}, 1);
    car.run_ms(Drive{}, 1);
    const double v = car.state.body.vx;
    const double expected = 0.5 * winged.air_density_kg_m3 * 0.5 * v * v;
    const double gained = axle_load(car, Wheel::RL, Wheel::RR) - axle_load(plain, Wheel::RL, Wheel::RR);
    CHECK(std::abs(gained - expected) < 0.01 * expected);
    CHECK(std::abs(axle_load(car, Wheel::FL, Wheel::FR) - axle_load(plain, Wheel::FL, Wheel::FR)) < 1);
}

// A car that spins on ice keeps sliding: its speed over the ground falls no faster than the friction allows, also
// when it has turned across its path and its longitudinal speed passes zero.
TEST(vehicle_spin_slides_on) {
    Car car;
    car.init(100);
    Drive in;
    in.mu = {{0.3, 0.3, 0.1, 0.1}};  // the rear on ice: the car spins
    in.steer_deg = 300;
    double previous = std::hypot(car.state.body.vx, car.state.body.vy);
    bool crossed = false;

    for (int second = 0; second < 6; second++) {
        car.run_ms(in, 1000);
        const double speed = std::hypot(car.state.body.vx, car.state.body.vy);
        CHECK(previous - speed < 0.3 * kStandardGravity * 1.2 + 0.5);  // at most the front's friction, and the drag
        crossed |= car.state.body.vx < 1;
        previous = speed;
    }

    CHECK(crossed);  // it did turn across its path
}

// A car that has spun past 90 degrees slides backwards and sideways, its wheels rolling free, no drive: the tyres'
// side forces oppose the slide, so its speed over the ground falls, as it does when it slides forwards.
TEST(vehicle_backward_slide_loses_speed) {
    for (double forward : {20.0, -20.0}) {
        Car car;
        car.init(0);
        car.state.body.vx = forward;
        car.state.body.vy = -4;

        for (Wheel wheel : kWheels) {
            car.state.omega_rad_s[wheel] = forward / car.params().tyre_radius_m;
        }

        Drive in;
        in.drive_torque_nm = 0;
        const double start = std::hypot(car.state.body.vx, car.state.body.vy);
        car.run_ms(in, 3000);

        CHECK(std::hypot(car.state.body.vx, car.state.body.vy) < start);
        CHECK(std::abs(car.state.body.vy) < 0.5);  // the slide is stopped
    }
}

// The overrun's drag slows the driven wheels whichever way they turn: a car that rolls backwards in a forward gear
// (after a spin) with the throttle closed loses speed faster than rolling free, as it does rolling forwards.
TEST(vehicle_overrun_drag_against_a_backward_roll) {
    for (double forward : {15.0, -15.0}) {
        auto speed_after_coasting = [forward](double drive_torque_nm) {
            Car car;
            car.init(0);
            car.state.body.vx = forward;

            for (Wheel wheel : kWheels) {
                car.state.omega_rad_s[wheel] = forward / car.params().tyre_radius_m;
            }

            Drive in;
            in.drive_torque_nm = drive_torque_nm;
            car.run_ms(in, 2000);
            return std::abs(car.state.body.vx);
        };

        CHECK(speed_after_coasting(-400) < speed_after_coasting(0) - 0.5);
    }
}

// The body's dampers carry load while it rolls or pitches: c times the rate, c = 2 zeta k / omega with k the stiffness
// that holds the gradient's angle, over the track or the wheelbase.
TEST(vehicle_dampers_carry_load_with_the_roll_and_pitch_rates) {
    const VehicleParams p = e92_m3();
    const double to_rad = std::numbers::pi / 180;
    const double weight_n = p.mass_kg * kStandardGravity;
    constexpr double kRate = 0.05;  // rad/s
    Car car(p);
    const PerWheel<double> still = car.wheel_loads();

    const double roll_axis_m =
        p.roll_centre_height_front_m +
        (p.roll_centre_height_rear_m - p.roll_centre_height_front_m) * p.cg_to_front_axle_m / p.wheelbase_m;
    const double roll_stiffness = weight_n * (p.cg_height_m - roll_axis_m) / (p.roll_gradient_deg_per_g * to_rad);
    const double roll_moment =
        roll_stiffness * 2 * p.roll_damping_ratio / (2 * std::numbers::pi * p.roll_frequency_hz) * kRate;
    car.state.body.roll_rate = kRate;
    const PerWheel<double> rolling = car.wheel_loads();
    const double front_n = p.roll_stiffness_front_share * roll_moment / p.track_front_m;
    const double rear_n = (1 - p.roll_stiffness_front_share) * roll_moment / p.track_rear_m;
    CHECK(std::abs(rolling[Wheel::FR] - still[Wheel::FR] - front_n) < 1e-6 * weight_n);
    CHECK(std::abs(rolling[Wheel::RL] - still[Wheel::RL] + rear_n) < 1e-6 * weight_n);

    const double pitch_stiffness =
        (1 - p.anti_pitch_share) * weight_n * p.cg_height_m / (p.pitch_gradient_deg_per_g * to_rad);
    const double pitch_moment =
        pitch_stiffness * 2 * p.pitch_damping_ratio / (2 * std::numbers::pi * p.pitch_frequency_hz) * kRate;
    car.state.body.roll_rate = 0;
    car.state.body.pitch_rate = kRate;
    const PerWheel<double> pitching = car.wheel_loads();
    CHECK(std::abs(pitching[Wheel::FL] - still[Wheel::FL] - pitch_moment / p.wheelbase_m / 2) < 1e-6 * weight_n);
}
