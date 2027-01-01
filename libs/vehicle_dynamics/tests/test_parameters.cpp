// The vehicle's numbers: set by name, the steering's and the engine's curves, and what the vehicle refuses to run on.
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

#include "mctest/test.h"
#include "vehicle_dynamics/presets.h"
#include "vehicle_dynamics/vehicle.h"

using namespace vehicle_dynamics;

// Values by name: the numbers one by one, the arrays by size, the full-load curve by increasing speed;
// anything else is refused.
TEST(vehicle_overrides) {
    VehicleParams p = e92_m3();
    CHECK(p.set_vehicle("mass_kg", 1650));
    CHECK_EQ(p.mass_kg, 1650.0);
    CHECK(p.set_vehicle("idle_rpm", 800));
    CHECK_EQ(p.engine.idle_rpm, 800.0);
    CHECK(p.set_vehicle("engine_inertia_kgm2", 0.2));
    CHECK_EQ(p.engine.inertia_kgm2, 0.2);
    CHECK(p.set_vehicle("trailer_mass_kg", 1200));
    CHECK(p.has_trailer());
    CHECK(p.set_vehicle("trailer_mass_kg", 0));
    CHECK(!p.set_vehicle("mass", 1650));

    CHECK(p.set_vehicle_each("gear_ratios", {4, 2.5, 1.6, 1.2, 1, 0.8}));
    CHECK_EQ(p.engine.overall_ratio(0), 4 * p.engine.final_drive_ratio);
    CHECK(!p.set_vehicle_each("gear_ratios", {4, 2.5}));
    CHECK(!p.set_vehicle_each("mass_kg", {1, 2, 3, 4, 5, 6}));

    CHECK(!p.set_vehicle_curve("full_load", {{2000, 300}, {1000, 200}}));
    CHECK(!p.set_vehicle_curve("full_load", {}));
    CHECK(p.set_vehicle_curve("full_load", {{1000, 200}, {3000, 400}}));
    CHECK_EQ(p.engine.full_load_nm(500), 200.0);  // held below the first point
    CHECK_EQ(p.engine.full_load_nm(2000), 300.0);
    CHECK_EQ(p.engine.full_load_nm(5000), 400.0);  // and above the last

    // the steering ratio is a curve only: one point is a constant ratio
    CHECK(!p.set_vehicle("steering_ratio", 15));
    CHECK(!p.set_vehicle_curve("steering_ratio", {{100, 15}, {50, 14}}));
    CHECK(!p.set_vehicle_curve("steering_ratio", {{-10, 15}}));
    CHECK(p.set_vehicle_curve("steering_ratio", {{0, 15}}));
    CHECK_EQ(p.steering_ratio.ratio_at(400), 15.0);
    CHECK(p.unusable().empty());
    CHECK(p.set_vehicle_curve("steering_ratio", {{0, 0}}));
    CHECK(!p.unusable().empty());
}

// The preset's steering is the E92's variable ratio, as the brake controller's own model of the car has it (its axis in
// the sensor's counts of 0.04395 degrees): 15.9 at the centre to 12.45 at 474 degrees, linear between the points, the
// same left and right, held beyond the last point. The road-wheel angle is the hand-wheel angle over the ratio at that
// angle.
TEST(vehicle_steering_ratio_curve) {
    const SteeringRatioCurve curve = e92_m3().steering_ratio;
    CHECK_EQ(curve.count, 4);
    CHECK(std::abs(curve.ratio_at(0) - 15.900) < 1e-3);
    CHECK(std::abs(curve.ratio_at(2263 * 0.04395) - 15.480) < 1e-3);
    CHECK(std::abs(curve.ratio_at(5120 * 0.04395) - 14.150) < 1e-3);
    CHECK(std::abs(curve.ratio_at(10788 * 0.04395) - 12.450) < 1e-3);
    CHECK(std::abs(curve.ratio_at(-10788 * 0.04395) - 12.450) < 1e-3);
    CHECK_EQ(curve.ratio_at(600), curve.ratio_at(10788 * 0.04395));

    // half-way between the second and third points
    const double middle_deg = (2263 + 5120) / 2.0 * 0.04395;
    CHECK(std::abs(curve.ratio_at(middle_deg) - (15.480 + 14.150) / 2) < 1e-3);

    const double hand_wheel_rad = 450 * std::numbers::pi / 180;
    CHECK(std::abs(curve.road_wheel_rad(hand_wheel_rad) - hand_wheel_rad / curve.ratio_at(450)) < 1e-12);
    CHECK_EQ(curve.road_wheel_rad(-hand_wheel_rad), -curve.road_wheel_rad(hand_wheel_rad));

    // the road wheels turn further with the angle all the way to the lock
    double previous_rad = 0;
    for (double degrees = 10; degrees <= 480; degrees += 10) {
        const double road_rad = curve.road_wheel_rad(degrees * std::numbers::pi / 180);
        CHECK(road_rad > previous_rad);
        previous_rad = road_rad;
    }
}

// The preset's full-load curve: the S65's 400 N m at 3900 rpm, and the published 309 kW near 8300 rpm.
TEST(vehicle_engine_curve) {
    const EngineParams engine = e92_m3().engine;
    CHECK_EQ(engine.full_load_nm(3900), 400.0);
    const double power_kw = engine.full_load_nm(8300) * 8300 * 2 * std::numbers::pi / 60 / 1000;
    CHECK(power_kw > 290 && power_kw < 320);
    CHECK(engine.full_load_nm(2500) > engine.full_load_nm(2000));
}

// The driver's wish has no step on the pedal's travel: the overrun's drag at the closed pedal, the throttle's torque
// from 5 % up, linear in between.
TEST(vehicle_engine_drivers_wish_is_continuous) {
    const EngineParams engine = e92_m3().engine;
    const double rpm = 3000;
    const double edge = EngineParams::kOverrunPedal;
    CHECK_EQ(engine.driver_wish_nm(0, rpm), engine.overrun_nm(rpm));
    CHECK_EQ(engine.driver_wish_nm(edge, rpm), edge * engine.full_load_nm(rpm));
    CHECK(std::abs(engine.driver_wish_nm(edge - 1e-9, rpm) - engine.driver_wish_nm(edge, rpm)) < 1e-3);
    const double half = engine.driver_wish_nm(edge / 2, rpm);
    CHECK(std::abs(half - (engine.overrun_nm(rpm) + edge * engine.full_load_nm(rpm)) / 2) < 1e-9);
    // below the clutch's opening speed the closed pedal gives no drag
    CHECK_EQ(engine.driver_wish_nm(0, engine.overrun_min_rpm), 0.0);
}

// The engine's revs are limited: full torque up to the limit, falling to nothing over the range above it.
TEST(engine_rev_limiter) {
    const EngineParams engine = e92_m3().engine;
    const double limit = engine.rev_limit_rpm;
    CHECK_EQ(engine.driver_wish_nm(1, limit), engine.full_load_nm(limit));
    CHECK(std::abs(engine.driver_wish_nm(1, limit + engine.rev_limit_range_rpm / 2) - engine.full_load_nm(limit) / 2) <
          1e-9);
    CHECK_EQ(engine.driver_wish_nm(1, limit + 2 * engine.rev_limit_range_rpm), 0.0);
}

// Every value the vehicle divides by, or that gives it no car, is refused by its name, and a Vehicle of such values is
// not made. A default-constructed set is no car.
TEST(vehicle_unusable_parameters_are_refused) {
    CHECK(e92_m3().unusable().empty());
    CHECK(!VehicleParams{}.unusable().empty());

    const double kNaN = std::numeric_limits<double>::quiet_NaN();
    const std::pair<const char*, double> refused[] = {
        {"mass_kg", 0},
        {"mass_kg", kNaN},
        {"yaw_inertia_kgm2", 0},
        {"wheelbase_m", -1},
        {"track_front_m", 0},
        {"track_rear_m", 0},
        {"tyre_radius_m", 0},
        {"wheel_inertia_kgm2", 0},
        {"tyre_relaxation_scale", 0},
        {"cg_to_front_axle_m", 3},
        {"cg_to_front_axle_m", -0.1},
        {"engine_inertia_kgm2", -1},
    };
    for (const auto& [name, value] : refused) {
        VehicleParams params = e92_m3();
        CHECK(params.set_vehicle(name, value));
        CHECK(params.unusable().starts_with(name));

        bool thrown = false;
        try {
            const Vehicle vehicle(params);
        } catch (const std::invalid_argument&) {
            thrown = true;
        }
        CHECK(thrown);
    }

    const std::pair<const char*, std::function<void(VehicleParams&)>> no_car[] = {
        {"steering_ratio", [](VehicleParams& p) { p.steering_ratio.count = 0; }},
        {"tyre_front fnomin", [](VehicleParams& p) { p.tyre_front.fnomin = 0; }},
        {"tyre_rear fnomin", [](VehicleParams& p) { p.tyre_rear.fnomin = 0; }},
        {"tyre_front longvl", [](VehicleParams& p) { p.tyre_front.longvl = 0; }},
        {"tyre_rear pdx1", [](VehicleParams& p) { p.tyre_rear.pdx1 = 0; }},
    };
    for (const auto& [name, spoil] : no_car) {
        VehicleParams params = e92_m3();
        spoil(params);
        CHECK(params.unusable().find(name) != std::string::npos);
    }
}

// Each key sets the field it names and no other.
TEST(vehicle_each_key_sets_its_own_field) {
    using V = VehicleParams;
    using T = TrailerParams;
    using E = EngineParams;
    struct Key {
        const char* name;
        double V::* car = nullptr;
        double T::* trailer = nullptr;
        double E::* engine = nullptr;
    };
#define CAR(field) Key{.name = #field, .car = &V::field}
#define TRAILER(field) Key{.name = "trailer_" #field, .trailer = &T::field}
#define ENGINE(field)                       \
    Key {                                   \
        .name = #field, .engine = &E::field \
    }
    const Key keys[] = {CAR(mass_kg),
                        CAR(yaw_inertia_kgm2),
                        CAR(wheelbase_m),
                        CAR(cg_to_front_axle_m),
                        CAR(track_front_m),
                        CAR(track_rear_m),
                        CAR(tyre_radius_m),
                        CAR(wheel_inertia_kgm2),
                        CAR(max_drive_torque_nm),
                        CAR(tyre_road_friction),
                        CAR(tyre_road_sliding),
                        CAR(cornering_stiffness_scale_front),
                        CAR(cornering_stiffness_scale_rear),
                        CAR(tyre_relaxation_scale),
                        CAR(camber_front_deg),
                        CAR(camber_rear_deg),
                        CAR(cg_height_m),
                        CAR(roll_stiffness_front_share),
                        CAR(roll_gradient_deg_per_g),
                        CAR(pitch_gradient_deg_per_g),
                        CAR(roll_frequency_hz),
                        CAR(roll_damping_ratio),
                        CAR(pitch_frequency_hz),
                        CAR(pitch_damping_ratio),
                        CAR(roll_centre_height_front_m),
                        CAR(roll_centre_height_rear_m),
                        CAR(anti_pitch_share),
                        CAR(camber_per_roll_front),
                        CAR(camber_per_roll_rear),
                        CAR(lsd_locking_nm_per_rad_s),
                        CAR(lsd_max_nm),
                        CAR(drag_area_m2),
                        CAR(air_density_kg_m3),
                        CAR(downforce_area_front_m2),
                        CAR(downforce_area_rear_m2),
                        CAR(rolling_resistance),
                        CAR(hitch_behind_cg_m),
                        CAR(hitch_height_m),
                        TRAILER(mass_kg),
                        TRAILER(yaw_inertia_kgm2),
                        TRAILER(hitch_to_cg_m),
                        TRAILER(hitch_to_axle_m),
                        TRAILER(cornering_stiffness_n_per_rad),
                        TRAILER(cg_height_m),
                        TRAILER(rolling_resistance),
                        TRAILER(braked),
                        TRAILER(overrun_stroke_m),
                        TRAILER(overrun_free_stroke_m),
                        TRAILER(overrun_threshold),
                        TRAILER(overrun_full_push),
                        TRAILER(overrun_ratio),
                        TRAILER(overrun_push_in),
                        TRAILER(overrun_pull_out),
                        TRAILER(overrun_stop_n_per_m),
                        TRAILER(overrun_stop_loss_factor),
                        ENGINE(idle_rpm),
                        ENGINE(rev_limit_rpm),
                        ENGINE(rev_limit_range_rpm),
                        ENGINE(upshift_rpm),
                        ENGINE(downshift_rpm),
                        ENGINE(overrun_torque_nm),
                        ENGINE(overrun_min_rpm),
                        ENGINE(overrun_redline_torque_nm),
                        ENGINE(torque_delay_s),
                        ENGINE(air_path_lag_s),
                        ENGINE(final_drive_ratio),
                        Key{.name = "engine_inertia_kgm2", .engine = &E::inertia_kgm2}};
#undef CAR
#undef TRAILER
#undef ENGINE
    VehicleParams p;
    auto field = [&](const Key& key) -> double& {
        return key.car ? p.*key.car : key.trailer ? p.trailer.*key.trailer : p.engine.*key.engine;
    };
    double value = 1000;
    for (const Key& key : keys) {
        mctest::check(p.set_vehicle(key.name, ++value), key.name);
    }
    value = 1000;
    for (const Key& key : keys) {
        mctest::check(field(key) == ++value, key.name);
    }
}
