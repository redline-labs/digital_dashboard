// The engine, its control unit (the DME) and the gearbox as the brake controller meets them: a torque at the rear axle,
// the frames that report it, and the torque requests it obeys.
//
// Six gears by the car's speed; the full-load curve scaled by the pedal up to the rev limiter; the closed throttle's
// drag; the idle speed held by a slipping clutch. A request acts after a dead time. A pair caps the air path, which
// follows with a lag, and cuts by ignition below it at once. A single request raises the air path's target above the
// drag.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "mk60e5/top/car_frames.h"
#include "vehicle_dynamics/engine.h"

namespace sim::mk60e5 {

// What the unit asks for in its frame 0x0B6: two signed 12-bit crank torques of 0.5 N m, 0x800 for none, and a kind in
// bits 36 and 37.
struct TorqueRequest {
    enum class Kind : uint8_t { None, Single, Pair };
    Kind kind = Kind::None;
    double air_nm = 0;
    double ignition_nm = 0;

    static TorqueRequest from(const Payload& data);
    bool operator==(const TorqueRequest&) const = default;
};

class EngineControl {
   public:
    static constexpr double kStepSeconds = 0.001;
    // Without a valid request frame for this long, five of its periods, the DME drops the last one. Assumed.
    static constexpr int kRequestTimeoutSteps = 100;

    struct Motion {
        double speed_mps = 0;        // the car's
        double rear_axle_rad_s = 0;  // the mean of its wheels
        double tyre_radius_m = 0;
    };

    explicit EngineControl(const vehicle_dynamics::EngineParams& params) : params_(params) {
    }

    // A frame of the unit's on PT-CAN. Only a 0x0B6 with its sum right and its alive counter moved on is taken.
    void receive(uint16_t id, std::span<const uint8_t> bytes);

    // A step of kStepSeconds: the torque at the rear axle. Who brakes does not shift down.
    double step(double throttle, bool braking, const Motion& motion);

    int gear() const {  // 0: first
        return state_.gear;
    }
    double gear_ratio() const {
        return params_.overall_ratio(state_.gear);
    }
    double rpm() const {
        return state_.rpm;
    }
    double torque_nm() const {  // at the crank, after the unit's request
        return state_.torque_nm;
    }
    const TorqueRequest& request() const {
        return state_.taken;
    }

    // What one of the DME's frames says.
    void fill(uint16_t id, Payload& data) const;

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    static constexpr size_t kHistory = 128;  // steps: the longest dead time

    struct State {
        int gear = 0;
        double rpm = 750;
        double pedal = 0;
        double wish_nm = 0;
        double air_nm = 0;
        double torque_nm = 0;
        std::array<TorqueRequest, kHistory> requests{};  // one a step
        size_t newest = 0;
        TorqueRequest taken{};
        int taken_age = kRequestTimeoutSteps + 1;  // steps
        int taken_alive = -1;
    };

    void shift(bool braking, double wheel_rad_s);
    TorqueRequest delayed_request();

    vehicle_dynamics::EngineParams params_;
    State state_;
};

}  // namespace sim::mk60e5
