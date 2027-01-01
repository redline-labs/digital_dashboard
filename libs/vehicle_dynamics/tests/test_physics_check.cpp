// PhysicsCheck: what it allows and what it flags. That the vehicle keeps within it is test_road_limits.cpp's.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <utility>

#include "ellipse.h"
#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/physics_check.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

// The friction check sees what it is for: a car's lateral speed of 0.9 m/s dropped within a step is hundreds of times
// the road's friction, and a tyre given 1.3 times its peak passes its ellipse. Read on a car rolling straight on glare
// ice, the check's own state.
TEST(vehicle_friction_use_flags_a_jump_and_an_overloaded_tyre) {
    Car car;
    PhysicsCheck check(car.params());
    car.init(30);
    Drive inputs;
    inputs.mu = PerWheel<double>::all(0.07);
    car.step(kStepSeconds, inputs);
    CHECK(check.friction_use(car.state, car.state, kStepSeconds, inputs).car < 0.2);

    VehicleState sliding = car.state;
    sliding.body.vy = 0.9;
    CHECK(check.friction_use(sliding, car.state, kStepSeconds, inputs).car > 100);

    const VehicleParams& params = car.params();
    const TyreConditions at{.load_n = car.state.tyre[Wheel::FL].load_n,
                            .friction = 0.07 * params.tyre_road_friction,
                            .speed_m_s = car.state.tyre[Wheel::FL].ground_speed_m_s};
    car.state.tyre[Wheel::FL].longitudinal_n = -1.3 * peak_longitudinal_force(params.tyre_front, at);
    CHECK(check.friction_use(car.state, car.state, kStepSeconds, inputs).tyre > 1.2);
}

// The energy check sees what it is for, and only where it applies: a car coasting at 30 km/h whose speed rises by
// 1 cm/s within a step gained about 145 J from nothing; a car rolling down a 10 % grade unbraked gains energy, all of
// it the grade's; a positive drive torque or a trailer leaves the step unchecked, and so does the vehicle's first step,
// whose start has no tyre loads yet (a standing car's carcasses take 0.38 J in it, which no source gave).
TEST(vehicle_energy_use_flags_energy_from_nothing_and_counts_the_sources) {
    Car standing;
    const PhysicsCheck check(standing.params());
    Drive inputs;
    VehicleState before = standing.state;
    standing.step(kStepSeconds, inputs);
    CHECK(!check.energy_use(before, standing.state, kStepSeconds, inputs).checked);
    before = standing.state;
    standing.step(kStepSeconds, inputs);
    const PhysicsCheck::EnergyUse at_rest = check.energy_use(before, standing.state, kStepSeconds, inputs);
    CHECK(at_rest.checked);
    CHECK(at_rest.use <= 1);

    Car car;
    car.init(30);
    before = car.state;
    car.step(kStepSeconds, inputs);
    CHECK(!check.energy_use(before, car.state, kStepSeconds, inputs).checked);
    before = car.state;
    car.step(kStepSeconds, inputs);
    const PhysicsCheck::EnergyUse coasting = check.energy_use(before, car.state, kStepSeconds, inputs);
    CHECK(coasting.checked);
    CHECK(coasting.rise_j < 0);

    before = car.state;
    car.step(kStepSeconds, inputs);
    car.state.body.vx += 0.01;
    CHECK(check.energy_use(before, car.state, kStepSeconds, inputs).use > 100);

    Car downhill;
    downhill.init(30);
    inputs.slope = -0.1;
    downhill.step(kStepSeconds, inputs);
    before = downhill.state;
    downhill.step(kStepSeconds, inputs);
    const PhysicsCheck::EnergyUse rolling = check.energy_use(before, downhill.state, kStepSeconds, inputs);
    CHECK(rolling.rise_j > 0);
    CHECK(rolling.sources_j >= rolling.rise_j);
    CHECK(rolling.use <= 1);

    inputs.slope = 0;
    inputs.throttle = 0.5;
    before = car.state;
    car.step(kStepSeconds, inputs);
    CHECK(!check.energy_use(before, car.state, kStepSeconds, inputs).checked);

    VehicleParams with_trailer = e92_m3();
    with_trailer.trailer.mass_kg = 1000;
    with_trailer.trailer.yaw_inertia_kgm2 = 1500;
    with_trailer.trailer.hitch_to_cg_m = 2.5;
    with_trailer.trailer.hitch_to_axle_m = 2.8;
    with_trailer.trailer.cornering_stiffness_n_per_rad = 60000;
    Car towing(with_trailer);
    towing.init(30);
    inputs.throttle = 0;
    before = towing.state;
    towing.step(kStepSeconds, inputs);
    CHECK(!PhysicsCheck(with_trailer).energy_use(before, towing.state, kStepSeconds, inputs).checked);
}

// The tyre check's allowance (PhysicsCheck::tyre_ellipse_allowance) is the measured tyre's own excess at the tyre's
// load, speed and camber: from its table, at random points between the table's corners, never below the excess at the
// point itself and at most 0.35 % above it (linear between the corners: 0.012 % below where the excess curves down
// over a cell, made up by the table's tolerance, and 0.3 % above across a camber cell where the peak moves to another
// slip).
TEST(vehicle_tyre_ellipse_allowance_bounds_the_excess_from_above) {
    const VehicleParams params = e92_m3();
    PhysicsCheck check(params);
    std::mt19937 random(20261121);
    auto uniform = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(random); };
    double lowest = 1e9;
    double highest = -1e9;

    for (std::size_t n = 0; n < 24; n++) {
        const Wheel wheel = kWheels[n % 4];
        const TyreConditions at{.load_n = uniform(800, 9500),
                                .camber_rad = n % 3 == 0 ? uniform(-0.03, 0.03) : 0.0,
                                .friction = 0.3,  // (not read: the test surface's)
                                .speed_m_s = n % 2 == 0 ? uniform(0, 3) : uniform(-60, 60),
                                .fitted_on = is_right_side(wheel) ? TyreSide::kRight : TyreSide::kLeft};
        TyreConditions test_surface = at;
        test_surface.friction = 1;
        const double excess = fine_ellipse_excess(is_rear(wheel) ? params.tyre_rear : params.tyre_front, test_surface);
        const double allowance = check.tyre_ellipse_allowance(wheel, at);
        lowest = std::min(lowest, allowance - excess);
        highest = std::max(highest, allowance - excess);
    }

    CHECK(lowest >= 0);
    CHECK(highest <= 0.0035);
}

// The allowance follows the load and the speed: a rear tyre at 3971.5 N and 0.98 m/s, braking on mu 0.95 (kappa -0.057,
// alpha 0.065 rad) with F_x -2585.4 N and F_y 3235.7 N, is 5.1 % past its friction ellipse. That is more than the 4.7 %
// the measured tyre shows at 10 m/s, and less than it shows at that load and speed (fine sweep: 5.2 %), so the check
// passes it.
TEST(vehicle_tyre_check_takes_the_measured_excess_at_the_tyres_load_and_speed) {
    Car car;
    PhysicsCheck check(car.params());
    car.init(3.3);
    const VehicleParams& params = car.params();
    Drive inputs;
    inputs.mu = PerWheel<double>::all(0.95);
    TyreState& tyre = car.state.tyre[Wheel::RR];
    tyre.load_n = 3971.5;
    tyre.longitudinal_n = -2585.4;
    tyre.lateral_n = 3235.7;
    tyre.ground_speed_m_s = 0.9838;
    const TyreConditions at{.load_n = tyre.load_n,
                            .friction = 0.95 * params.tyre_road_friction,
                            .speed_m_s = tyre.ground_speed_m_s,
                            .fitted_on = TyreSide::kRight};
    const double used = std::hypot(tyre.longitudinal_n / peak_longitudinal_force(params.tyre_rear, at),
                                   tyre.lateral_n / peak_lateral_force(params.tyre_rear, at));
    TyreConditions test_surface = at;
    test_surface.friction = 1;
    CHECK(used > 1.05);
    CHECK(used < fine_ellipse_excess(params.tyre_rear, test_surface));
    CHECK(check.friction_use(car.state, car.state, kStepSeconds, inputs).tyre < 1);
}

// The sources an energy check counts, from states laid down by hand: the grade's pull at the faster of the two ends,
// and the engine's energy when its clutch goes in over the step; and the tolerance goes with the step's length.
TEST(vehicle_energy_sources_are_the_grade_and_the_engine) {
    const VehicleParams p = e92_m3();
    const PhysicsCheck check(p);
    VehicleState before;
    for (TyreState& tyre : before.tyre.items) {
        tyre.load_n = 4000;
    }

    VehicleInputs in;
    in.drive_torque_nm = 0;
    in.slope = -0.1;
    VehicleState after = before;
    after.body.vx = 0.01;
    const double pull_n = p.mass_kg * kStandardGravity * std::sin(std::atan(0.1));
    for (const auto& [from, to] : {std::pair{&before, &after}, std::pair{&after, &before}}) {
        CHECK(std::abs(check.energy_use(*from, *to, 0.001, in).sources_j - pull_n * 0.01 * 0.001) < 1e-9);
    }

    in.slope = 0;
    const double rise_j = check.energy_use(before, after, 0.001, in).rise_j;
    CHECK(std::abs(check.energy_use(before, after, 0.001, in).use - rise_j / 0.5) < 1e-9);
    CHECK(std::abs(check.energy_use(before, after, 0.0001, in).use - rise_j / 0.05) < 1e-9);

    in.gear_ratio = 10;
    const double idle_rad_s = p.engine.idle_rpm * std::numbers::pi / 30;
    before.omega_rad_s = PerWheel<double>::all(0.99 * idle_rad_s / in.gear_ratio);
    after = before;
    after.omega_rad_s = PerWheel<double>::all(1.01 * idle_rad_s / in.gear_ratio);
    const double engine_j = 0.5 * p.engine.inertia_kgm2 * std::pow(1.01 * idle_rad_s, 2);
    CHECK(std::abs(check.energy_use(before, after, 0.001, in).sources_j - engine_j) < 1e-9);
    CHECK_EQ(check.energy_use(after, after, 0.001, in).sources_j, 0.0);
}

// A trailer's pull on the hitch may accelerate the car as the road's friction does.
TEST(vehicle_friction_use_counts_the_hitch) {
    PhysicsCheck check(e92_m3());
    VehicleState before;
    for (TyreState& tyre : before.tyre.items) {
        tyre.load_n = 4000;
    }
    VehicleState after = before;
    after.body.vx = 0.02;
    const double alone = check.friction_use(before, after, 0.001, {}).car;
    const double limit_n = e92_m3().mass_kg * 20 / alone;
    after.trailer.hitch_step_mean_n = limit_n;
    CHECK(std::abs(check.friction_use(before, after, 0.001, {}).car - alone / 2) < 1e-9);
}
