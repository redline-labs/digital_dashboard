#include "vehicle_dynamics/parameters.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <span>
#include <string_view>

namespace vehicle_dynamics {

namespace {

// A value by its name.
template <class Params>
struct Key {
    std::string_view name;
    double Params::* field;
};

constexpr Key<VehicleParams> kVehicleKeys[] = {
    {"mass_kg", &VehicleParams::mass_kg},
    {"yaw_inertia_kgm2", &VehicleParams::yaw_inertia_kgm2},
    {"wheelbase_m", &VehicleParams::wheelbase_m},
    {"cg_to_front_axle_m", &VehicleParams::cg_to_front_axle_m},
    {"track_front_m", &VehicleParams::track_front_m},
    {"track_rear_m", &VehicleParams::track_rear_m},
    {"tyre_radius_m", &VehicleParams::tyre_radius_m},
    {"wheel_inertia_kgm2", &VehicleParams::wheel_inertia_kgm2},
    {"max_drive_torque_nm", &VehicleParams::max_drive_torque_nm},
    {"tyre_road_friction", &VehicleParams::tyre_road_friction},
    {"tyre_road_sliding", &VehicleParams::tyre_road_sliding},
    {"cornering_stiffness_scale_front", &VehicleParams::cornering_stiffness_scale_front},
    {"cornering_stiffness_scale_rear", &VehicleParams::cornering_stiffness_scale_rear},
    {"tyre_relaxation_scale", &VehicleParams::tyre_relaxation_scale},
    {"camber_front_deg", &VehicleParams::camber_front_deg},
    {"camber_rear_deg", &VehicleParams::camber_rear_deg},
    {"cg_height_m", &VehicleParams::cg_height_m},
    {"roll_stiffness_front_share", &VehicleParams::roll_stiffness_front_share},
    {"roll_frequency_hz", &VehicleParams::roll_frequency_hz},
    {"roll_damping_ratio", &VehicleParams::roll_damping_ratio},
    {"pitch_frequency_hz", &VehicleParams::pitch_frequency_hz},
    {"pitch_damping_ratio", &VehicleParams::pitch_damping_ratio},
    {"roll_centre_height_front_m", &VehicleParams::roll_centre_height_front_m},
    {"roll_centre_height_rear_m", &VehicleParams::roll_centre_height_rear_m},
    {"anti_pitch_share", &VehicleParams::anti_pitch_share},
    {"camber_per_roll_front", &VehicleParams::camber_per_roll_front},
    {"camber_per_roll_rear", &VehicleParams::camber_per_roll_rear},
    {"roll_gradient_deg_per_g", &VehicleParams::roll_gradient_deg_per_g},
    {"pitch_gradient_deg_per_g", &VehicleParams::pitch_gradient_deg_per_g},
    {"lsd_locking_nm_per_rad_s", &VehicleParams::lsd_locking_nm_per_rad_s},
    {"lsd_max_nm", &VehicleParams::lsd_max_nm},
    {"drag_area_m2", &VehicleParams::drag_area_m2},
    {"air_density_kg_m3", &VehicleParams::air_density_kg_m3},
    {"downforce_area_front_m2", &VehicleParams::downforce_area_front_m2},
    {"downforce_area_rear_m2", &VehicleParams::downforce_area_rear_m2},
    {"rolling_resistance", &VehicleParams::rolling_resistance},
    {"hitch_behind_cg_m", &VehicleParams::hitch_behind_cg_m},
    {"hitch_height_m", &VehicleParams::hitch_height_m},
};

constexpr Key<TrailerParams> kTrailerKeys[] = {
    {"trailer_mass_kg", &TrailerParams::mass_kg},
    {"trailer_yaw_inertia_kgm2", &TrailerParams::yaw_inertia_kgm2},
    {"trailer_hitch_to_cg_m", &TrailerParams::hitch_to_cg_m},
    {"trailer_hitch_to_axle_m", &TrailerParams::hitch_to_axle_m},
    {"trailer_cornering_stiffness_n_per_rad", &TrailerParams::cornering_stiffness_n_per_rad},
    {"trailer_cg_height_m", &TrailerParams::cg_height_m},
    {"trailer_rolling_resistance", &TrailerParams::rolling_resistance},
    {"trailer_braked", &TrailerParams::braked},
    {"trailer_overrun_stroke_m", &TrailerParams::overrun_stroke_m},
    {"trailer_overrun_free_stroke_m", &TrailerParams::overrun_free_stroke_m},
    {"trailer_overrun_threshold", &TrailerParams::overrun_threshold},
    {"trailer_overrun_full_push", &TrailerParams::overrun_full_push},
    {"trailer_overrun_ratio", &TrailerParams::overrun_ratio},
    {"trailer_overrun_push_in", &TrailerParams::overrun_push_in},
    {"trailer_overrun_pull_out", &TrailerParams::overrun_pull_out},
    {"trailer_overrun_stop_n_per_m", &TrailerParams::overrun_stop_n_per_m},
    {"trailer_overrun_stop_loss_factor", &TrailerParams::overrun_stop_loss_factor},
};

constexpr Key<EngineParams> kEngineKeys[] = {
    {"final_drive_ratio", &EngineParams::final_drive_ratio},
    {"idle_rpm", &EngineParams::idle_rpm},
    {"rev_limit_rpm", &EngineParams::rev_limit_rpm},
    {"rev_limit_range_rpm", &EngineParams::rev_limit_range_rpm},
    {"upshift_rpm", &EngineParams::upshift_rpm},
    {"downshift_rpm", &EngineParams::downshift_rpm},
    {"overrun_torque_nm", &EngineParams::overrun_torque_nm},
    {"overrun_min_rpm", &EngineParams::overrun_min_rpm},
    {"engine_inertia_kgm2", &EngineParams::inertia_kgm2},
    {"overrun_redline_torque_nm", &EngineParams::overrun_redline_torque_nm},
    {"torque_delay_s", &EngineParams::torque_delay_s},
    {"air_path_lag_s", &EngineParams::air_path_lag_s},
};

template <class Params>
bool set_by_name(Params& params, std::span<const Key<Params>> keys, std::string_view name, double value) {
    for (const Key<Params>& key : keys) {
        if (key.name == name) {
            params.*key.field = value;
            return true;
        }
    }

    return false;
}

}  // namespace

bool VehicleParams::set_vehicle(const std::string& key, double value) {
    return set_by_name<VehicleParams>(*this, kVehicleKeys, key, value) ||
           set_by_name<TrailerParams>(trailer, kTrailerKeys, key, value) ||
           set_by_name<EngineParams>(engine, kEngineKeys, key, value);
}

bool VehicleParams::set_vehicle_each(const std::string& key, const std::vector<double>& values) {
    if (key != "gear_ratios" || values.size() != engine.gear_ratios.size()) {
        return false;
    }

    std::ranges::copy(values, engine.gear_ratios.begin());
    return true;
}

void VehicleParams::set_tyres(const TyreSet& set) {
    tyre_front = *set.front;
    tyre_rear = *set.rear;
    tyre_road_friction = set.road_friction;
    tyre_road_sliding = set.road_sliding;
    cornering_stiffness_scale_front = set.cornering_stiffness_scale_front;
    cornering_stiffness_scale_rear = set.cornering_stiffness_scale_rear;
}

bool VehicleParams::set_vehicle_curve(const std::string& key, const std::vector<std::array<double, 2>>& points) {
    auto not_rising = [](const auto& a, const auto& b) { return !(b[0] > a[0]); };
    if (points.empty() || std::ranges::adjacent_find(points, not_rising) != points.end()) {
        return false;
    }

    if (key == "steering_ratio") {
        // (the curve is of |angle|: it starts at the centre or right of it)
        if (points.size() > steering_ratio.points.size() || points[0][0] < 0) {
            return false;
        }

        std::ranges::transform(points, steering_ratio.points.begin(), [](const auto& point) {
            return SteeringRatioPoint{.hand_wheel_deg = point[0], .ratio = point[1]};
        });
        steering_ratio.count = static_cast<int>(points.size());
        return true;
    }

    if (key != "full_load" || points.size() > engine.full_load.size()) {
        return false;
    }

    std::ranges::transform(points, engine.full_load.begin(),
                           [](const auto& point) { return TorquePoint{.rpm = point[0], .nm = point[1]}; });
    engine.full_load_points = static_cast<int>(points.size());
    return true;
}

namespace {

// A named value and what it must be. A NaN meets no bound.
struct Requirement {
    std::string_view name;
    double value;
    bool met;
    std::string_view why;
};

Requirement above_0(std::string_view name, double value, std::string_view why = "must be above 0") {
    return {.name = name, .value = value, .met = value > 0, .why = why};
}

Requirement not_below_0(std::string_view name, double value, std::string_view why = "must not be below 0") {
    return {.name = name, .value = value, .met = value >= 0, .why = why};
}

// "name value: why" of the first that is not met.
std::string first_unmet(std::initializer_list<Requirement> requirements) {
    for (const Requirement& r : requirements) {
        if (!r.met) {
            return std::format("{} {}: {}", r.name, r.value, r.why);
        }
    }

    return {};
}

std::string unusable_overrun_brake(const TrailerParams& t) {
    return first_unmet({
        {.name = "trailer_overrun_free_stroke_m",
         .value = t.overrun_free_stroke_m,
         .met = t.overrun_free_stroke_m >= 0 && t.overrun_free_stroke_m < t.overrun_stroke_m,
         .why = "must lie between 0 and below trailer_overrun_stroke_m"},
        {.name = "trailer_overrun_full_push",
         .value = t.overrun_full_push,
         .met = t.overrun_threshold >= 0 && t.overrun_full_push > t.overrun_threshold,
         .why = "must be above trailer_overrun_threshold, itself not below 0"},
        not_below_0("trailer_overrun_ratio", t.overrun_ratio),
        {.name = "trailer_overrun_push_in",
         .value = t.overrun_push_in,
         .met = t.overrun_push_in > t.overrun_threshold && t.overrun_pull_out > 0,
         .why = "must be above trailer_overrun_threshold, and trailer_overrun_pull_out above 0"},
        {.name = "trailer_overrun_stop_n_per_m",
         .value = t.overrun_stop_n_per_m,
         .met = t.overrun_stop_n_per_m > 0 && t.overrun_stop_loss_factor >= 0,
         .why = "must be above 0, and trailer_overrun_stop_loss_factor not below 0"},
    });
}

// Its axle behind its centre of gravity (the tongue weight not negative), behind the hitch.
std::string unusable_trailer(const TrailerParams& t, double hitch_height_m) {
    constexpr std::string_view kAbove = "must be above 0 with a trailer";
    constexpr std::string_view kNotBelow = "must not be below 0 with a trailer";
    const std::string unmet = first_unmet({
        above_0("trailer_yaw_inertia_kgm2", t.yaw_inertia_kgm2, kAbove),
        above_0("trailer_hitch_to_axle_m", t.hitch_to_axle_m, kAbove),
        above_0("trailer_cornering_stiffness_n_per_rad", t.cornering_stiffness_n_per_rad, kAbove),
        {.name = "trailer_hitch_to_cg_m",
         .value = t.hitch_to_cg_m,
         .met = t.hitch_to_cg_m >= 0 && t.hitch_to_cg_m <= t.hitch_to_axle_m,
         .why = "must lie between the hitch and the trailer's axle"},
        not_below_0("hitch_height_m", hitch_height_m, kNotBelow),
        not_below_0("trailer_cg_height_m", t.cg_height_m, kNotBelow),
        not_below_0("trailer_rolling_resistance", t.rolling_resistance, kNotBelow),
        {.name = "trailer_braked",
         .value = t.braked,
         .met = t.braked == 0 || t.braked == 1,
         .why = "must be 1 (an overrun brake) or 0 (unbraked)"},
    });
    return unmet.empty() && t.braked == 1 ? unusable_overrun_brake(t) : unmet;
}

std::string unusable_steering(const SteeringRatioCurve& steering) {
    if (steering.count < 1) {
        return "steering_ratio: no curve given";
    }

    for (std::size_t i = 0; i < static_cast<std::size_t>(steering.count); i++) {
        const std::string unmet = first_unmet({above_0("steering_ratio", steering.points[i].ratio)});
        if (!unmet.empty()) {
            return unmet;
        }
    }

    return {};
}

}  // namespace

std::string VehicleParams::unusable() const {
    std::string unmet = first_unmet({
        above_0("mass_kg", mass_kg),
        above_0("yaw_inertia_kgm2", yaw_inertia_kgm2),
        above_0("wheelbase_m", wheelbase_m),
        above_0("track_front_m", track_front_m),
        above_0("track_rear_m", track_rear_m),
        above_0("tyre_radius_m", tyre_radius_m),
        above_0("wheel_inertia_kgm2", wheel_inertia_kgm2),
        above_0("tyre_relaxation_scale", tyre_relaxation_scale),
        above_0("tyre_front fnomin", tyre_front.fnomin),
        above_0("tyre_rear fnomin", tyre_rear.fnomin),
        above_0("tyre_front longvl", tyre_front.longvl),
        above_0("tyre_rear longvl", tyre_rear.longvl),
        {.name = "tyre_front pdx1", .value = tyre_front.pdx1, .met = tyre_front.pdx1 != 0, .why = "no tyre given"},
        {.name = "tyre_rear pdx1", .value = tyre_rear.pdx1, .met = tyre_rear.pdx1 != 0, .why = "no tyre given"},
    });
    if (unmet.empty() && has_trailer()) {
        unmet = unusable_trailer(trailer, hitch_height_m);
    }
    if (unmet.empty()) {
        unmet = unusable_steering(steering_ratio);
    }
    if (unmet.empty()) {
        unmet = first_unmet({
            {.name = "cg_to_front_axle_m",
             .value = cg_to_front_axle_m,
             .met = cg_to_front_axle_m >= 0 && cg_to_front_axle_m <= wheelbase_m,
             .why = "must lie between the axles"},
            not_below_0("engine_inertia_kgm2", engine.inertia_kgm2),
        });
    }

    return unmet;
}

}  // namespace vehicle_dynamics
