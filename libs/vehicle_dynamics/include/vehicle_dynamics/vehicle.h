// A car on four tyres, for closed-loop simulation: the body in the plane (longitudinal and lateral speed, yaw) with its
// roll, pitch and load transfer, four wheels with their own slips, loads and friction, a rear differential, steering
// with a variable ratio, and a trailer. Deterministic, and right down to rest: nothing is captured at low speed.
//
// The caller gives the drive torque, the steering angle, each brake's friction torque and the road. What makes a
// brake's torque (pressure, pads) and what makes the drive torque (an engine model, EngineParams' numbers) is the
// caller's.
#pragma once

#include "vehicle_dynamics/parameters.h"
#include "vehicle_dynamics/state.h"
#include "vehicle_dynamics/wheels.h"

namespace vehicle_dynamics {

class Vehicle {
   public:
    // At rest. Throws std::invalid_argument for parameters that are not usable (VehicleParams::unusable).
    explicit Vehicle(const VehicleParams& params);

    // Rolling straight ahead, every wheel at the car's speed.
    void init(double speed_kmh);

    // One step of dt seconds, in `substeps` sub-steps: as many as make each at most 100 us (the tyres' carcasses and
    // the wheels are the fastest modes).
    static constexpr int kSubstepsPerMillisecond = 10;
    void step(double dt, const VehicleInputs& in, int substeps = kSubstepsPerMillisecond);

    // Everything a run depends on besides the parameters: a vehicle given another's state goes on exactly as it does.
    const VehicleState& state() const {
        return state_;
    }
    void set_state(const VehicleState& state) {
        state_ = state;
    }

    const VehicleParams& params() const {
        return params_;
    }

    double wheel_kmh(Wheel wheel) const {
        return state_.omega_rad_s[wheel] * params_.tyre_radius_m * 3.6;
    }

    // The tyres' loads normal to the road (N) in the state as it stands, on a slope with this cosine, with the load
    // transfer and a trailer's tongue weight; never below 0 (a wheel that would carry less lifts off).
    PerWheel<double> wheel_loads(double cos_slope) const;

   private:
    // The last step that ended exactly where it started: a step that starts there again, with the same inputs, ends
    // there again, and is skipped. Not state: a skipped step gives what the sub-steps would.
    struct Rest {
        // what the step starts from besides the brakes, compared byte for byte
        struct Start {
            double dt = 0;
            double substeps = 0;
            double drive_torque_nm = 0;
            double throttle = 0;
            double gear_ratio = 0;
            double reverse = 0;
            double slope = 0;
            PerWheel<double> mu;
            VehicleState state;
        };
        bool valid = false;
        bool brakes_exactly = false;  // the same brake torques only, or else any that are at least least_nm
        PerWheel<double> least_nm;
        PerWheel<double> brake_torque_nm;
        Start start;
    };

    bool stands_as_before(const Rest::Start& start, const PerWheel<double>& brake_torque_nm) const;
    void settle_body_at_rest();

    VehicleParams params_;
    VehicleState state_;
    Rest rest_;
};

}  // namespace vehicle_dynamics
