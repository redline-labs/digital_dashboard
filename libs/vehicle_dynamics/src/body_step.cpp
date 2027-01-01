#include "body_step.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

#include "hitch.h"
#include "loads.h"
#include "vehicle_dynamics/constants.h"

namespace vehicle_dynamics::internal {

double axle_drive_torque_nm(const VehicleParams& P, const VehicleInputs& in) {
    return std::isnan(in.drive_torque_nm) ? std::clamp(in.throttle, 0.0, 1.0) * P.max_drive_torque_nm
                                          : in.drive_torque_nm;
}

TyreConditions road_conditions(const VehicleParams& P, Wheel wheel, double mu) {
    return {.friction = mu * P.tyre_road_friction,
            .sliding = P.tyre_road_sliding,
            .cornering_stiffness_scale =
                is_rear(wheel) ? P.cornering_stiffness_scale_rear : P.cornering_stiffness_scale_front,
            .fitted_on = is_right_side(wheel) ? TyreSide::kRight : TyreSide::kLeft};
}

namespace {

constexpr double kLeastRollingSpeed = 1e-9;  // m/s: what the slip as a signal divides by at least
constexpr double kSignalSlipLimit = 1000;    // and the range it is reported in

// +1 on the right side: a force forward there turns the car to the left.
double side_of(Wheel wheel) {
    return is_right_side(wheel) ? 1 : -1;
}

struct Forces {
    double x_n = 0;
    double y_n = 0;
    double yaw_nm = 0;
};

// Where a wheel sits and points: the same over a step.
struct WheelPose {
    double track_m;
    double ahead_of_cg_m;
    double cos_angle;
    double sin_angle;
    double static_camber_rad;
};

class BodyStep {
   public:
    BodyStep(const VehicleParams& P, VehicleState& state, double dt, const VehicleInputs& in, int substeps)
        : P_(P),
          s_(state),
          in_(in),
          substeps_(substeps),
          h_(dt / substeps),
          axle_drive_nm_(axle_drive_torque_nm(P, in)) {
        // the road's angle from its gradient (rise over run): gravity along the road g sin, normal to it g cos
        const double slope_rad = std::atan(in.slope);
        slope_accel_ = kStandardGravity * std::sin(slope_rad);
        cos_slope_ = std::cos(slope_rad);

        const double steering_rad = P.steering_ratio.road_wheel_rad(state.steer_wheel_rad);
        for (Wheel wheel : kWheels) {
            pose_[wheel] = pose_of(wheel, steering_rad);
        }
    }

    BrakesInStep run() {
        s_.trailer.hitch_step_mean_n = 0;
        for (int substep = 0; substep < substeps_; substep++) {
            WheelTorques torques;
            const Forces tyres = step_tyres(torques, substep == substeps_ - 1);
            torques.brake = in_.brake_torque_nm;
            torques.axle_drive = geared_drive_nm();
            s_.driveline = spin_wheels(P_, s_.omega_rad_s, h_, torques, in_.gear_ratio, brakes_);
            move_body(tyres);
            roll_and_pitch();
        }

        return brakes_;
    }

   private:
    WheelPose pose_of(Wheel wheel, double steering_rad) const {
        const double side = side_of(wheel);
        if (is_rear(wheel)) {
            return {.track_m = P_.track_rear_m,
                    .ahead_of_cg_m = -(P_.wheelbase_m - P_.cg_to_front_axle_m),
                    .cos_angle = 1,
                    .sin_angle = 0,
                    .static_camber_rad = side * P_.camber_rear_deg * std::numbers::pi / 180};
        }

        return {.track_m = P_.track_front_m,
                .ahead_of_cg_m = P_.cg_to_front_axle_m,
                .cos_angle = std::cos(steering_rad),
                .sin_angle = std::sin(steering_rad),
                .static_camber_rad = side * P_.camber_front_deg * std::numbers::pi / 180};
    }

    // The four tyres' forces on the body, and their torques on the wheels.
    Forces step_tyres(WheelTorques& torques, bool last_substep) {
        const PerWheel<double> load_n = wheel_loads(P_, s_.body, s_.trailer, cos_slope_);
        Forces sum;
        for (Wheel wheel : kWheels) {
            const TyreForce force = step_tyre(wheel, load_n[wheel], last_substep);
            torques.road[wheel] = -force.longitudinal_n * P_.tyre_radius_m;
            torques.rolling[wheel] = P_.rolling_resistance * load_n[wheel] * P_.tyre_radius_m;

            // from the wheel's axes into the body's
            const WheelPose& pose = pose_[wheel];
            const double x_n = force.longitudinal_n * pose.cos_angle - force.lateral_n * pose.sin_angle;
            const double y_n = force.longitudinal_n * pose.sin_angle + force.lateral_n * pose.cos_angle;
            sum.x_n += x_n;
            sum.y_n += y_n;
            sum.yaw_nm += side_of(wheel) * x_n * pose.track_m / 2 + pose.ahead_of_cg_m * y_n;
        }

        return sum;
    }

    TyreForce step_tyre(Wheel wheel, double load_n, bool last_substep) {
        const WheelPose& pose = pose_[wheel];
        const BodyState& body = s_.body;
        TyreState& tyre = s_.tyre[wheel];

        // The wheel's velocity over the ground in the body's axes, along its own plane and across it. The slip
        // velocities take it as it is, with no reference speed: the force opposes the sideways slide whichever way the
        // wheel rolls.
        const double forward_speed = body.vx + side_of(wheel) * body.yaw_rate * pose.track_m / 2;
        const double lateral_speed = body.vy + pose.ahead_of_cg_m * body.yaw_rate;
        const double ground_speed = forward_speed * pose.cos_angle + lateral_speed * pose.sin_angle;
        const double across_speed = lateral_speed * pose.cos_angle - forward_speed * pose.sin_angle;
        const WheelSlipVelocities slip_velocities{
            .longitudinal_m_s = s_.omega_rad_s[wheel] * P_.tyre_radius_m - ground_speed,
            .lateral_m_s = -across_speed,
            .rolling_m_s = std::abs(ground_speed)};

        const TyreCoefficients& coefficients = tyre_of(P_, wheel);
        TyreConditions at = road_conditions(P_, wheel, in_.mu[wheel]);
        at.load_n = load_n;
        at.camber_rad =
            pose.static_camber_rad + (is_rear(wheel) ? P_.camber_per_roll_rear : P_.camber_per_roll_front) * body.roll;
        at.speed_m_s = ground_speed;

        TransientSlips contact{.kappa = tyre.lagged_slip,
                               .tan_alpha = tyre.lagged_tan_slip_angle,
                               .relaxation = tyre.relaxation,
                               .carried = std::nullopt,
                               .slopes = tyre.contact_slopes};
        if (tyre.load_n > 0) {
            contact.carried = {.longitudinal_n = tyre.carcass_longitudinal_n, .lateral_n = tyre.carcass_lateral_n};
        }
        carry_deflection(coefficients, contact, tyre.load_n, load_n, at.camber_rad);
        const TransientForce transient =
            transient_tyre(coefficients, contact, slip_velocities, h_, at, P_.tyre_relaxation_scale);

        tyre.load_n = load_n;
        tyre.longitudinal_n = transient.force.longitudinal_n;
        tyre.lateral_n = transient.force.lateral_n;
        tyre.camber_rad = at.camber_rad;
        tyre.lagged_slip = contact.kappa;
        tyre.lagged_tan_slip_angle = contact.tan_alpha;
        tyre.relaxation = contact.relaxation;
        tyre.carcass_longitudinal_n = transient.carcass.longitudinal_n;
        tyre.carcass_lateral_n = transient.carcass.lateral_n;
        tyre.contact_slopes = contact.slopes;
        if (last_substep) {
            tyre.ground_speed_m_s = ground_speed;
            tyre.slip_angle_rad = std::atan2(slip_velocities.lateral_m_s, slip_velocities.rolling_m_s);
            tyre.slip =
                std::clamp(slip_velocities.longitudinal_m_s / std::max(slip_velocities.rolling_m_s, kLeastRollingSpeed),
                           -kSignalSlipLimit, kSignalSlipLimit);
        }

        return transient.force;
    }

    // The drive torque the gear's way round; the overrun's drag (a negative torque) against the way the driven axle
    // turns, also when a car that has spun rolls backwards in a forward gear.
    double geared_drive_nm() const {
        const double geared = in_.reverse ? -axle_drive_nm_ : axle_drive_nm_;
        const double driven_omega = s_.omega_rad_s[Wheel::RL] + s_.omega_rad_s[Wheel::RR];
        return axle_drive_nm_ < 0 && geared * driven_omega > 0 ? -geared : geared;
    }

    void move_body(const Forces& tyres) {
        BodyState& body = s_.body;
        const double drag_n = 0.5 * P_.air_density_kg_m3 * P_.drag_area_m2 * body.vx * std::abs(body.vx);
        body.ax = (tyres.x_n - drag_n) / P_.mass_kg - slope_accel_;
        body.ay = tyres.y_n / P_.mass_kg;
        double yaw_accel = tyres.yaw_nm / P_.yaw_inertia_kgm2;
        if (P_.has_trailer()) {
            yaw_accel = pull_trailer(yaw_accel);
        }

        const double dvx = body.ax + body.vy * body.yaw_rate;
        const double dvy = body.ay - body.vx * body.yaw_rate;
        body.vx += dvx * h_;
        body.vy += dvy * h_;
        body.yaw_rate += yaw_accel * h_;
    }

    // The trailer's sub-step, and its force on the car. Returns the car's yaw acceleration with it.
    double pull_trailer(double yaw_accel) {
        BodyState& body = s_.body;
        const HitchInputs hitch_in{.car_ax = body.ax,
                                   .car_ay = body.ay,
                                   .car_yaw_accel = yaw_accel,
                                   .friction = (in_.mu[Wheel::RL] + in_.mu[Wheel::RR]) / 2,
                                   .cos_slope = cos_slope_,
                                   .slope_accel = slope_accel_,
                                   .h = h_};
        const HitchSolution hitch = solve_hitch(P_, body, s_.trailer, hitch_in);
        body.ax += hitch.car_x_n / P_.mass_kg;
        body.ay += hitch.car_y_n / P_.mass_kg;
        yaw_accel += hitch.car_yaw_nm / P_.yaw_inertia_kgm2;
        apply_hitch(P_, s_.trailer, hitch, hitch_in, yaw_accel);
        s_.trailer.hitch_step_mean_n += std::hypot(hitch.car_x_n, hitch.car_y_n) / substeps_;
        return yaw_accel;
    }

    // Towards the angles the accelerations ask for, each a damped spring. An accelerometer in the body, tilted with it,
    // reads gravity's share along its axes too.
    void roll_and_pitch() {
        BodyState& body = s_.body;
        body.specific_force_x = body.ax + slope_accel_;
        auto spring = [this](double& angle, double& rate, double steady, double frequency_hz, double damping_ratio) {
            const double w = angular_frequency(frequency_hz);
            rate += (w * w * (steady - angle) - 2 * damping_ratio * w * rate) * h_;
            angle += rate * h_;
        };
        spring(body.roll, body.roll_rate, steady_roll_rad(P_, body.ay), P_.roll_frequency_hz, P_.roll_damping_ratio);
        spring(body.pitch, body.pitch_rate, steady_pitch_rad(P_, pitching_specific_force_x(P_, body, s_.trailer)),
               P_.pitch_frequency_hz, P_.pitch_damping_ratio);
        body.ax_sensor = body.specific_force_x - kStandardGravity * std::sin(body.pitch);
        body.ay_sensor = body.ay + kStandardGravity * std::sin(body.roll);
    }

    const VehicleParams& P_;
    VehicleState& s_;
    const VehicleInputs& in_;
    int substeps_;
    double h_;
    double axle_drive_nm_;
    double slope_accel_ = 0;
    double cos_slope_ = 1;
    PerWheel<WheelPose> pose_;
    BrakesInStep brakes_;
};

}  // namespace

BrakesInStep step_wheels_and_body(const VehicleParams& P, VehicleState& state, double dt, const VehicleInputs& in,
                                  int substeps) {
    return BodyStep(P, state, dt, in, substeps).run();
}

}  // namespace vehicle_dynamics::internal
