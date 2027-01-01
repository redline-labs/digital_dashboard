// In the car's axes (x forward, y left) the hitch H sits d behind the centre of gravity; the trailer's axis
// e_x = (cos theta, sin theta), its lateral axis e_y = (-sin theta, cos theta), its centre of gravity a and its axle b
// behind H. The hitch passes F e_y + P e_x to the trailer and the opposite to the car. With the car's accelerations
// without the hitch (ax0, ay0, its yaw acceleration rdot0):
//   car:      ax = ax0 + (F sin(theta) - P cos(theta)) / M,  ay = ay0 - (F cos(theta) + P sin(theta)) / M,
//             rdot = rdot0 + d (F cos(theta) + P sin(theta)) / I
//   hitch:    a_H . e_y = -sin(theta) (ax + d r^2) + cos(theta) (ay - d rdot) = A0 + kA F + kAX P
//             a_H . e_x =  cos(theta) (ax + d r^2) + sin(theta) (ay - d rdot) = X0 + kAX F + kX P
//   lateral:  m_t (a_H . e_y - a rdot_t) = F + Fy,  I_t rdot_t = a F - (b - a) Fy
//   along:    m_t a_t = P - Q - m_t g sin(slope) cos(theta),  a_t = a_H . e_x + a r_t^2 + s''
// with Fy the axle's lateral force from its slip angle, r_t the trailer's yaw rate, s the overrun device's stroke (the
// trailer closes on the hitch by s) and Q the axle's force against the trailer's motion (its brakes and rolling
// resistance). The overrun device and the axle each close the set in one of their modes:
//   braked:               -P = L(s) + (c + h k) (s' + h s''), the push that holds the stroke and the damper c, both at
//                         the sub-step's end (backward Euler: stable at any stiffness)
//   unbraked:             s'' = -s' / h: the drawbar rigid, the stroke stands
//   the wheels rolling:   Q = +-Q_r: the rolling resistance, forwards with the brakes (backwards their automatic
//                         reversing releases them)
//   the wheels at rest:   a_t = -v_t / h, the trailer stops in this sub-step, while Q stays within the band the brakes
//                         and the rolling resistance hold (Karnopp's stick-slip: the trailer's axle, unlike the car's,
//                         has no tyre carcass to stand on)
// Each pair of modes leaves two linear equations in F and P.
#include "hitch.h"

#include <algorithm>
#include <cmath>

#include "vehicle_dynamics/constants.h"

namespace vehicle_dynamics::internal {

namespace {

constexpr double kTrailerStandstillSpeed = 0.05;  // m/s: the trailer's axle may be at rest below this
constexpr double kLeastRollingSpeed = 1e-9;       // m/s: what the axle's slip angle divides by at least

// The overrun device over a sub-step: nothing for an unbraked trailer.
struct OverrunDevice {
    double linkage_n = 0;   // the push that holds the stroke where it is
    double compliance = 0;  // 1 / (c + h k): the stroke's rate per N of push past the linkage's
    double brake_n = 0;     // the brakes' force at the tyres
};

// The push that holds the stroke, and its slope: the return spring's preload (the threshold) up to the shoes'
// clearance, then the linkage's stiffness up to the full push at the usable stroke's end, and past either end the end
// stop's buffer. Drawn out (the stroke below 0) the buffer takes the pull, from the preload down.
struct Linkage {
    double push_n;
    double stiffness;
};

Linkage linkage_at(const TrailerParams& T, double stroke, double threshold_n, double full_push_n) {
    if (stroke < 0) {
        return {.push_n = threshold_n + T.overrun_stop_n_per_m * stroke, .stiffness = T.overrun_stop_n_per_m};
    }
    if (stroke > T.overrun_stroke_m) {
        return {.push_n = full_push_n + T.overrun_stop_n_per_m * (stroke - T.overrun_stroke_m),
                .stiffness = T.overrun_stop_n_per_m};
    }

    const double stiffness = (full_push_n - threshold_n) / (T.overrun_stroke_m - T.overrun_free_stroke_m);
    return {.push_n = threshold_n + stiffness * std::max(0.0, stroke - T.overrun_free_stroke_m),
            .stiffness = stroke >= T.overrun_free_stroke_m ? stiffness : 0};
}

// The damper, from the push and the pull that move the coupling head a whole stroke per second (the return spring helps
// the pull and resists the push). On a buffer its own damping too, a loss factor eta at the buffer's frequency with the
// car and the trailer on it: eta sqrt(k m_r), m_r = M m / (M + m).
double damping_at(const VehicleParams& P, double stroke, double stroke_rate) {
    constexpr double kTestSeconds = 1.0;
    const TrailerParams& T = P.trailer;
    const double weight_n = T.mass_kg * kStandardGravity;
    const double test_speed = T.overrun_stroke_m / kTestSeconds;
    double damping = stroke_rate >= 0 ? (T.overrun_push_in - T.overrun_threshold) * weight_n / test_speed
                                      : (T.overrun_pull_out + T.overrun_threshold) * weight_n / test_speed;
    if (stroke < 0 || stroke > T.overrun_stroke_m) {
        const double reduced_mass_kg = P.mass_kg * T.mass_kg / (P.mass_kg + T.mass_kg);
        damping += T.overrun_stop_loss_factor * std::sqrt(T.overrun_stop_n_per_m * reduced_mass_kg);
    }

    return damping;
}

// The brakes follow the linkage, which stops at the end stop, up to the road's grip (the wheels lock).
OverrunDevice overrun_device(const VehicleParams& P, const TrailerState& t, double grip_n, double h) {
    const TrailerParams& T = P.trailer;
    const double weight_n = T.mass_kg * kStandardGravity;
    const double threshold_n = T.overrun_threshold * weight_n;
    const double full_push_n = T.overrun_full_push * weight_n;
    const Linkage linkage = linkage_at(T, t.overrun_stroke_m, threshold_n, full_push_n);
    const double damping = damping_at(P, t.overrun_stroke_m, t.overrun_stroke_rate);
    const double brake_push_n = std::clamp(linkage.push_n, threshold_n, full_push_n) - threshold_n;
    return {.linkage_n = linkage.push_n,
            .compliance = 1 / (damping + h * linkage.stiffness),
            .brake_n = std::min(T.overrun_ratio * brake_push_n, grip_n)};
}

// What the trailer's sub-step starts from.
struct Motion {
    double sin_theta;
    double cos_theta;
    double hitch_vy;
    double hitch_forward;  // the hitch's velocity along the trailer's axis
    double trailer_speed;  // and the trailer's, with the stroke's
    double yaw_rate;
};

Motion motion_of(const VehicleParams& P, const BodyState& car, const TrailerState& t) {
    const double sin_theta = std::sin(t.articulation_rad);
    const double cos_theta = std::cos(t.articulation_rad);
    const double hitch_vy = car.vy - P.hitch_behind_cg_m * car.yaw_rate;
    const double hitch_forward = car.vx * cos_theta + hitch_vy * sin_theta;
    return {.sin_theta = sin_theta,
            .cos_theta = cos_theta,
            .hitch_vy = hitch_vy,
            .hitch_forward = hitch_forward,
            .trailer_speed = hitch_forward + t.overrun_stroke_rate,
            .yaw_rate = car.yaw_rate + t.articulation_rate};
}

// The axle's lateral force: linear in the slip angle, saturating at the grip its brakes leave it (the friction circle,
// with the last sub-step's braking).
double axle_lateral_n(const TrailerParams& T, double slip_angle_rad, double grip_n, double braking_n) {
    const double lateral_grip_n = std::max(std::sqrt(std::max(0.0, grip_n * grip_n - braking_n * braking_n)), 1.0);
    return lateral_grip_n * std::tanh(T.cornering_stiffness_n_per_rad * slip_angle_rad / lateral_grip_n);
}

// The hitch's acceleration along e_y and e_x: the car's without the hitch, and what F and P add.
struct Mobility {
    double a0;
    double x0;
    double k_a;
    double k_ax;
    double k_x;
};

Mobility mobility_of(const VehicleParams& P, const BodyState& car, const Motion& m, const HitchInputs& in) {
    const double d = P.hitch_behind_cg_m;
    const double r = car.yaw_rate;
    const double s = m.sin_theta;
    const double c = m.cos_theta;
    return {.a0 = -s * (in.car_ax + d * r * r) + c * (in.car_ay - d * in.car_yaw_accel),
            .x0 = c * (in.car_ax + d * r * r) + s * (in.car_ay - d * in.car_yaw_accel),
            .k_a = -1 / P.mass_kg - d * d * c * c / P.yaw_inertia_kgm2,
            .k_ax = -d * d * s * c / P.yaw_inertia_kgm2,
            .k_x = -1 / P.mass_kg - d * d * s * s / P.yaw_inertia_kgm2};
}

// The stroke's acceleration, s'' = s0 + s1 P.
struct StrokeLaw {
    double s0;
    double s1;
};

StrokeLaw stroke_law(const TrailerParams& T, const OverrunDevice& device, double stroke_rate, double h) {
    if (T.braked != 1) {
        return {.s0 = -stroke_rate / h, .s1 = 0};
    }

    return {.s0 = -device.linkage_n * device.compliance / h - stroke_rate / h, .s1 = -device.compliance / h};
}

// What the axle can hold against the trailer's motion.
struct AxleResistance {
    double rolling_n;
    double brake_n;
};

struct HitchForces {
    double lateral_n = 0;       // F
    double longitudinal_n = 0;  // P
    double stroke_accel = 0;
    double trailer_accel = 0;
    double resistance_n = 0;  // Q
};

// F and P with the axle's wheels at rest, or rolling in a direction (+1 forwards).
HitchForces forces_in_mode(const TrailerParams& T, const Mobility& k, const StrokeLaw& stroke, const Motion& motion,
                           const AxleResistance& axle, double lateral_n, double slope_n, double h, bool at_rest,
                           double direction) {
    const double m = T.mass_kg;
    const double a = T.hitch_to_cg_m;
    const double b = T.hitch_to_axle_m;
    const double centripetal = a * motion.yaw_rate * motion.yaw_rate;
    const double rolling_resistance_n = direction > 0 ? axle.rolling_n + axle.brake_n : -axle.rolling_n;

    // the lateral equation and the longitudinal one, c11 F + c12 P = r1, c21 F + c22 P = r2
    const double c11 = m * k.k_a - m * a * a / T.yaw_inertia_kgm2 - 1;
    const double c12 = m * k.k_ax;
    const double r1 = lateral_n * (1 - m * a * (b - a) / T.yaw_inertia_kgm2) - m * k.a0;
    const double c21 = at_rest ? k.k_ax : m * k.k_ax;
    const double c22 = at_rest ? k.k_x + stroke.s1 : m * (k.k_x + stroke.s1) - 1;
    const double r2 = at_rest ? -motion.trailer_speed / h - k.x0 - centripetal - stroke.s0
                              : -rolling_resistance_n - slope_n - m * (k.x0 + centripetal + stroke.s0);

    // (c11 < 0 and c22 < 0, c12 c21 >= 0 smaller: the car's mass and yaw inertia in the hitch's mobility)
    const double det = c11 * c22 - c12 * c21;
    HitchForces f;
    f.lateral_n = (r1 * c22 - c12 * r2) / det;
    f.longitudinal_n = (c11 * r2 - c21 * r1) / det;
    f.stroke_accel = stroke.s0 + stroke.s1 * f.longitudinal_n;
    f.trailer_accel = k.x0 + k.k_ax * f.lateral_n + k.k_x * f.longitudinal_n + centripetal + f.stroke_accel;
    f.resistance_n = at_rest ? f.longitudinal_n - slope_n - m * f.trailer_accel : rolling_resistance_n;
    return f;
}

}  // namespace

HitchSolution solve_hitch(const VehicleParams& P, const BodyState& car, const TrailerState& t, const HitchInputs& in) {
    const TrailerParams& T = P.trailer;
    const double a = T.hitch_to_cg_m;
    const double b = T.hitch_to_axle_m;
    const double weight_n = T.mass_kg * kStandardGravity;
    const Motion motion = motion_of(P, car, t);

    // the axle's load (its static share, less the tongue weight's change), and what the road holds of it
    const double axle_load_n = std::max(0.0, weight_n * in.cos_slope * a / b - t.tongue_change_n);
    const double grip_n = in.friction * axle_load_n;
    const double rolling_n = T.rolling_resistance * axle_load_n;
    const OverrunDevice device = T.braked == 1 ? overrun_device(P, t, grip_n, in.h) : OverrunDevice{};
    const AxleResistance axle{.rolling_n = rolling_n, .brake_n = device.brake_n};

    HitchSolution out;
    const double axle_vy = -car.vx * motion.sin_theta + motion.hitch_vy * motion.cos_theta - b * motion.yaw_rate;
    out.axle_slip_angle_rad = -std::atan2(axle_vy, std::max(std::abs(motion.hitch_forward), kLeastRollingSpeed));
    const double braking_n = std::max(0.0, std::abs(t.axle_longitudinal_n) - rolling_n);
    const double lateral_n = axle_lateral_n(T, out.axle_slip_angle_rad, grip_n, braking_n);
    const Mobility mobility = mobility_of(P, car, motion, in);
    const StrokeLaw stroke = stroke_law(T, device, t.overrun_stroke_rate, in.h);
    const double slope_n = weight_n * in.slope_accel / kStandardGravity * motion.cos_theta;

    // The axle's mode is the state's, switched while the solution contradicts it: rolling on while the trailer does not
    // pass through rest, at rest while the band holds it.
    constexpr int kMaxAttempts = 8;
    bool at_rest = std::abs(motion.trailer_speed) < kTrailerStandstillSpeed;
    double direction = motion.trailer_speed >= 0 ? 1 : -1;
    HitchForces f;
    for (int attempt = 0; attempt < kMaxAttempts; attempt++) {
        f = forces_in_mode(T, mobility, stroke, motion, axle, lateral_n, slope_n, in.h, at_rest, direction);
        if (!at_rest && direction * (motion.trailer_speed + in.h * f.trailer_accel) < 0) {
            at_rest = true;
        } else if (at_rest && (f.resistance_n > rolling_n + device.brake_n || f.resistance_n < -rolling_n)) {
            at_rest = false;
            direction = f.resistance_n > 0 ? 1 : -1;
        } else {
            break;
        }
    }

    out.lateral_n = f.lateral_n;
    out.longitudinal_n = f.longitudinal_n;
    out.trailer_yaw_accel = (a * f.lateral_n - (b - a) * lateral_n) / T.yaw_inertia_kgm2;
    out.axle_longitudinal_n = -f.resistance_n;
    out.trailer_accel = f.trailer_accel;
    if (T.braked == 1) {
        out.stroke_rate = t.overrun_stroke_rate + in.h * f.stroke_accel;
        out.stroke_m = t.overrun_stroke_m + in.h * out.stroke_rate;
    }

    out.car_x_n = f.lateral_n * motion.sin_theta - f.longitudinal_n * motion.cos_theta;
    out.car_y_n = -f.lateral_n * motion.cos_theta - f.longitudinal_n * motion.sin_theta;
    out.car_yaw_nm = P.hitch_behind_cg_m * (f.lateral_n * motion.cos_theta + f.longitudinal_n * motion.sin_theta);
    return out;
}

void apply_hitch(const VehicleParams& P, TrailerState& t, const HitchSolution& hitch, const HitchInputs& in,
                 double car_yaw_accel) {
    const TrailerParams& T = P.trailer;
    t.articulation_rate += (hitch.trailer_yaw_accel - car_yaw_accel) * in.h;
    t.articulation_rad += t.articulation_rate * in.h;
    t.hitch_lateral_n = hitch.lateral_n;
    t.axle_slip_angle_rad = hitch.axle_slip_angle_rad;
    t.overrun_stroke_m = hitch.stroke_m;
    t.overrun_stroke_rate = hitch.stroke_rate;
    t.hitch_longitudinal_n = hitch.longitudinal_n;
    t.axle_longitudinal_n = hitch.axle_longitudinal_n;

    // The tongue weight's change, from the trailer's moments about its axle's contact with the road: the drawbar's
    // force at the hitch's height, and the trailer's inertia and slope pull at its centre of gravity's. At most the
    // axle's static share, where the axle's load is 0 (the trailer would pitch onto its nose, a motion the model has
    // not).
    const double along_slope_accel = in.slope_accel * std::cos(t.articulation_rad);
    const double axle_share_n = T.mass_kg * kStandardGravity * in.cos_slope * T.hitch_to_cg_m / T.hitch_to_axle_m;
    t.tongue_change_n = std::min((P.hitch_height_m * hitch.longitudinal_n -
                                  T.cg_height_m * T.mass_kg * (hitch.trailer_accel + along_slope_accel)) /
                                     T.hitch_to_axle_m,
                                 axle_share_n);
}

}  // namespace vehicle_dynamics::internal
