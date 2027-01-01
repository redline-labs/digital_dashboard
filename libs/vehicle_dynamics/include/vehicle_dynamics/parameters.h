// What a vehicle is: the numbers Vehicle runs on. A default-constructed set is no car (unusable() says what it lacks):
// start from a preset (presets.h), or fill it in.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "vehicle_dynamics/engine.h"
#include "vehicle_dynamics/steering.h"
#include "vehicle_dynamics/tyre_catalogue.h"
#include "vehicle_dynamics/tyre_coefficients.h"

namespace vehicle_dynamics {

// A single-axle trailer: one more degree of freedom, its articulation about the hitch, with a linear axle that
// saturates at the road's friction. How far its centre of gravity lies ahead of the axle, with its yaw inertia, decides
// the speed above which a sway grows by itself. Along the drawbar it pushes on the car through an overrun brake: a
// sliding drawbar with a damper, whose stroke applies the trailer's wheel brakes once the push passes a threshold (UN
// R13 Annex 12); unbraked, the drawbar is rigid. The device's forces are shares of the trailer's weight, as R13 states
// them, and its defaults lie within R13's bounds.
struct TrailerParams {
    double mass_kg = 0;                        // 0: no trailer
    double yaw_inertia_kgm2 = 0;               // about its centre of gravity
    double hitch_to_cg_m = 0;                  // along the drawbar, backwards
    double hitch_to_axle_m = 0;                // the same to its axle
    double cornering_stiffness_n_per_rad = 0;  // the axle's two tyres together
    double cg_height_m = 1.0;                  // its centre of gravity over the road
    double rolling_resistance = 0.01;          // of its axle's load (R13 Annex 12 reckons 0.01)
    double braked = 1;                         // 1: an overrun brake; 0: unbraked, a rigid drawbar
    double overrun_stroke_m = 0.09;            // the drawbar's usable stroke, to its end stop
    double overrun_free_stroke_m = 0.03;       // the stroke before the brake shoes bear (their clearance)
    double overrun_threshold = 0.03;           // the push that starts the stroke (R13: 0.02..0.04)
    double overrun_full_push = 0.10;           // the push at the stroke's end
    double overrun_ratio = 8;                  // the brakes' force at the tyres per N of push past the threshold
    double overrun_push_in = 0.07;             // the push that drives it in at a whole stroke per s (R13: <= 0.10)
    double overrun_pull_out = 0.20;            // the pull that draws it out at a whole stroke per s (R13: 0.1..0.5)
    // the end stops' buffer at either end of the stroke: its stiffness, with the structure in series, and its damping
    // as an elastomer's loss factor (chosen: no measured value)
    double overrun_stop_n_per_m = 5e6;
    double overrun_stop_loss_factor = 0.2;
};

struct VehicleParams {
    double mass_kg = 0;
    double yaw_inertia_kgm2 = 0;
    double wheelbase_m = 0;
    double cg_to_front_axle_m = 0;
    double track_front_m = 0;
    double track_rear_m = 0;
    double tyre_radius_m = 0;  // dynamic rolling radius
    double wheel_inertia_kgm2 = 0;
    double max_drive_torque_nm = 0;  // sum over the rear axle at throttle 1, for a caller without an engine model
    SteeringRatioCurve steering_ratio{};

    // ---- the tyres, a set per axle
    TyreCoefficients tyre_front{};
    TyreCoefficients tyre_rear{};
    // a dry road's friction (mu 1) as a multiple of the dataset's own: a tyre measured on a flat-track machine's
    // sandpaper grips more than on a road, about 1/0.75 times
    double tyre_road_friction = 1;
    // the road's sliding friction as a fraction of the tyre's peak, below which no force falls past it (0: the
    // dataset's own locked-wheel force)
    double tyre_road_sliding = 0;
    // each axle's cornering stiffness as a multiple of its tyres': the suspension's compliance and steer
    double cornering_stiffness_scale_front = 1;
    double cornering_stiffness_scale_rear = 1;
    // the relaxation lengths as a multiple of the tyre's; above 0 (the carcass stiffens as they shorten)
    double tyre_relaxation_scale = 1;
    double camber_front_deg = 0;  // static camber, negative with the wheels' tops leaning in
    double camber_rear_deg = 0;

    // ---- the body's roll and pitch, and the load transfer. Each is a damped spring: its steady angle is the gradient
    // times the acceleration (0: a rigid body), its frequency and damping ratio set how it gets there. Part of the
    // transfer acts at once through the suspension's geometry: laterally each axle's share of the mass times its roll
    // centre's height, longitudinally the anti-pitch share. The rest goes through the springs and dampers, shared
    // between the axles by their roll stiffness.
    double cg_height_m = 0;
    double roll_stiffness_front_share = 0.5;  // springs and anti-roll bars
    double roll_gradient_deg_per_g = 0;
    double pitch_gradient_deg_per_g = 0;
    double roll_frequency_hz = 0;
    double roll_damping_ratio = 0;
    double pitch_frequency_hz = 0;
    double pitch_damping_ratio = 0;
    double roll_centre_height_front_m = 0;
    double roll_centre_height_rear_m = 0;
    double anti_pitch_share = 0;
    // each axle's camber change to the road per degree of body roll, towards the roll (1: the wheels lean with the
    // body; 0: they stay upright)
    double camber_per_roll_front = 0;
    double camber_per_roll_rear = 0;

    // ---- the rear differential: open, with a speed-sensing lock that moves torque from the faster rear wheel to the
    // slower one in proportion to their speed difference, up to a limit
    double lsd_locking_nm_per_rad_s = 0;
    double lsd_max_nm = 0;

    // ---- driving resistance: drag 0.5 rho cd A v^2, downforce per axle 0.5 rho cl A v^2, and rolling resistance as a
    // fraction of the load
    double drag_area_m2 = 0;
    double air_density_kg_m3 = 1.2;
    double downforce_area_front_m2 = 0;
    double downforce_area_rear_m2 = 0;
    double rolling_resistance = 0;

    // ---- the tow hitch, and what hangs on it
    double hitch_behind_cg_m = 0;
    double hitch_height_m = 0;  // the ball's centre over the road
    TrailerParams trailer{};

    EngineParams engine{};

    bool has_trailer() const {
        return trailer.mass_kg > 0;
    }

    // Any value above by its name: the field's, the trailer's with "trailer_" before it, the engine's as in
    // EngineParams
    // ("engine_inertia_kgm2" for its inertia). False: no such key.
    bool set_vehicle(const std::string& key, double value);
    // "gear_ratios": one per gear. False: no such key, or not that many values.
    bool set_vehicle_each(const std::string& key, const std::vector<double>& values);
    // "full_load": [[rpm, N m], ...] by increasing speed; "steering_ratio": [[hand-wheel degrees, ratio], ...] by
    // increasing angle from 0 up (one point: a constant ratio). False: no such key, or empty, too many points or not
    // increasing.
    bool set_vehicle_curve(const std::string& key, const std::vector<std::array<double, 2>>& points);
    // A set's tyres, road friction, road sliding and cornering stiffness scales.
    void set_tyres(const TyreSet& set);

    // The first value the vehicle cannot run with (a zero it divides by, a negative inertia), named and with its value;
    // empty when every value is usable.
    std::string unusable() const;
};

}  // namespace vehicle_dynamics
