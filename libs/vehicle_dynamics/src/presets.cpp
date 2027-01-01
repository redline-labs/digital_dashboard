#include "vehicle_dynamics/presets.h"

#include "vehicle_dynamics/tyre_catalogue.h"

namespace vehicle_dynamics {

namespace {

// The variable-ratio rack, as the brake controller's own model of the car has it: the angle in counts of the
// steering-angle sensor, the ratio in 1/1024. The controller clamps the angle at the last point.
constexpr double kSensorDegreesPerCount = 0.04395;
constexpr SteeringRatioCurve kSteeringRatio = {
    .points = {{{0 * kSensorDegreesPerCount, 16282 / 1024.0},
                {2263 * kSensorDegreesPerCount, 15852 / 1024.0},
                {5120 * kSensorDegreesPerCount, 14490 / 1024.0},
                {10788 * kSensorDegreesPerCount, 12749 / 1024.0}}},
    .count = 4,
};

// The S65 V8 and the manual gearbox. The full-load curve is a rounded reading of published figures (400 N m at
// 3900 rpm, 309 kW at 8300 rpm), not measured data.
constexpr EngineParams kEngine = {
    .full_load =
        {{{1000, 250}, {2000, 310}, {3000, 350}, {3900, 400}, {5000, 385}, {6000, 370}, {7000, 370}, {8300, 355}}},
    .full_load_points = 8,
    .gear_ratios = {{4.055, 2.396, 1.582, 1.192, 1.000, 0.872}},
    .final_drive_ratio = 3.846,
    .idle_rpm = 750,
    .rev_limit_rpm = 8300,
    .rev_limit_range_rpm = 200,
    .upshift_rpm = 4500,
    .downshift_rpm = 2500,
    .overrun_torque_nm = -30,
    .overrun_min_rpm = 1000,
    .overrun_redline_torque_nm = -70,
    .torque_delay_s = 0.02,
    .air_path_lag_s = 0.15,
    .inertia_kgm2 = 0.18,
};

}  // namespace

VehicleParams e92_m3() {
    VehicleParams car;
    // mass, yaw inertia, axle distances, tracks and the centre of gravity's height: the brake controller's own model
    car.mass_kg = 1731;
    car.yaw_inertia_kgm2 = 3006;
    car.wheelbase_m = 2.76;
    car.cg_to_front_axle_m = 1.370;
    car.track_front_m = 1.575;
    car.track_rear_m = 1.573;
    car.cg_height_m = 0.532;
    car.tyre_radius_m = 0.33;
    car.wheel_inertia_kgm2 = 1.2;
    car.max_drive_torque_nm = 2400;
    car.steering_ratio = kSteeringRatio;
    car.set_tyres(continental_sc5_19());

    // typical values, not the car's. With these roll centres 55 % of the steady lateral transfer goes through the front
    // axle, and a step overshoots by about 20 %.
    car.roll_stiffness_front_share = 0.58;
    car.roll_gradient_deg_per_g = 3.5;
    car.pitch_gradient_deg_per_g = 1.5;
    car.roll_frequency_hz = 1.8;
    car.roll_damping_ratio = 0.45;
    car.pitch_frequency_hz = 1.6;
    car.pitch_damping_ratio = 0.45;
    car.roll_centre_height_front_m = 0.06;
    car.roll_centre_height_rear_m = 0.10;
    car.anti_pitch_share = 0.25;

    car.lsd_locking_nm_per_rad_s = 20;  // (a guess)
    car.lsd_max_nm = 1500;
    car.drag_area_m2 = 0.68;  // cd 0.31, about 2.2 m^2; next to no downforce
    car.rolling_resistance = 0.012;
    car.hitch_behind_cg_m = 2.46;  // 1.07 m behind the rear axle
    car.hitch_height_m = 0.40;     // (UN R55: 350 to 420 mm, laden)
    car.engine = kEngine;
    return car;
}

}  // namespace vehicle_dynamics
