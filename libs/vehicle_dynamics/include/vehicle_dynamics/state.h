// What a vehicle does: its state, and what drives it. Doubles only, so that a state is saved, restored and compared as
// its bytes.
#pragma once

#include <limits>
#include <type_traits>

#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_transient.h"
#include "vehicle_dynamics/wheels.h"

namespace vehicle_dynamics {

// The car's body, in its own axes: x forward, y to the left, yaw to the left.
struct BodyState {
    double vx = 0;  // m/s
    double vy = 0;
    double yaw_rate = 0;  // rad/s
    double ax = 0;        // m/s^2
    double ay = 0;
    double ax_sensor = 0;  // m/s^2: what a longitudinal accelerometer reads (+ gravity on a slope and the dive)
    double ay_sensor = 0;  // m/s^2: what a lateral accelerometer reads (+ gravity across the rolled body)
    // m/s^2: the specific force along the road (a_x with gravity's share on a slope), which moves load and pitches
    double specific_force_x = 0;
    double roll = 0;        // rad, towards the right (the outside of a left curve)
    double roll_rate = 0;   // rad/s
    double pitch = 0;       // rad, nose down
    double pitch_rate = 0;  // rad/s
};

// What a tyre does over the last sub-step, and its carcass's state.
struct TyreState {
    double load_n = 0;
    double longitudinal_n = 0;  // in the wheel's axes, forward
    double lateral_n = 0;       // and to the left
    double slip_angle_rad = 0;
    double camber_rad = 0;        // to the road (ISO: positive leaning the top to the right)
    double ground_speed_m_s = 0;  // the wheel's velocity along its plane (the steer angle included), + forward
    // (omega R - v) / |v| at that speed: - when braked, -1 locked. Within +-1000: a wheel turning at rest has an
    // unbounded slip.
    double slip = 0;
    // the slips the force follows, the contact point's (TransientSlips), and the relaxation lengths at them
    double lagged_slip = 0;
    double lagged_tan_slip_angle = 0;
    RelaxationLengths relaxation{};
    // the force the carcass's spring carries: below VXLOW the tyre's own adds the low-speed damping's
    double carcass_longitudinal_n = 0;
    double carcass_lateral_n = 0;
    TyreSlopes contact_slopes{};  // the force's local slopes at the contact slips
};

// The rear differential over the last sub-step: the lock's torque from the left wheel to the right, and whether the
// clutch was in (1) or slipping at idle (0).
struct DrivelineState {
    double lock_torque_nm = 0;
    double clutch_in = 0;
};

// The trailer. Its articulation is its angle to the car about the hitch, + its drawbar turned to the left of the car's
// axis, its tail out to the right.
struct TrailerState {
    double articulation_rad = 0;
    double articulation_rate = 0;
    double hitch_lateral_n = 0;  // the hitch's force on the trailer, in the trailer's axes, + to the left
    double axle_slip_angle_rad = 0;
    // the overrun device's stroke: 0 drawn out to its stop, up to the usable stroke pushed in; beyond either end that
    // stop's buffer is compressed. Its rate: + the trailer closing on the car.
    double overrun_stroke_m = 0;
    double overrun_stroke_rate = 0;
    double hitch_longitudinal_n = 0;  // the hitch's force along the drawbar, + pulling the trailer forwards
    double axle_longitudinal_n = 0;   // the axle's (its brakes and rolling resistance), + forwards
    double tongue_change_n = 0;       // the tongue weight's change from its static value
    double hitch_step_mean_n = 0;     // the hitch's force on the car, its magnitude averaged over the last step
};

struct VehicleState {
    BodyState body{};
    PerWheel<double> omega_rad_s{};
    PerWheel<TyreState> tyre{};
    DrivelineState driveline{};
    TrailerState trailer{};
    double steer_wheel_rad = 0;
};

static_assert(std::is_trivially_copyable_v<VehicleState>);
static_assert(sizeof(VehicleState) == (12 + 4 + 4 * 15 + 2 + 10 + 1) * sizeof(double));

struct VehicleInputs {
    // N m at the rear axle (an engine model; negative on the overrun), or NaN: throttle x max_drive_torque_nm
    double drive_torque_nm = std::numeric_limits<double>::quiet_NaN();
    double throttle = 0;  // 0..1
    // the overall ratio engine -> rear axle of the engaged gear: the engine's inertia joins the rear axle above its
    // idle speed (0: no engine, the drive torque alone)
    double gear_ratio = 0;
    // the drive torque turns the wheels backwards. In either gear the car rolls either way when nothing holds it.
    bool reverse = false;
    double steer_deg = 0;  // hand-wheel angle, + left
    // the friction torque each brake can give, at least 0. It slows the wheel, holds it at rest, and never turns it
    // back.
    PerWheel<double> brake_torque_nm{};
    PerWheel<double> mu = PerWheel<double>::all(1);  // road friction at each wheel
    double slope = 0;                                // road gradient (rise / run, + uphill)
};

}  // namespace vehicle_dynamics
