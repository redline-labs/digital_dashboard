// A car to test drives with: a Vehicle with a brake pedal, whose state a test may read and write in place.
#pragma once

#include <algorithm>

#include "vehicle_dynamics/presets.h"
#include "vehicle_dynamics/vehicle.h"

namespace vehicle_dynamics::test {

constexpr double kStepSeconds = 0.001;

// Brakes as a car of this size has them: 1 g at about 90 bar.
constexpr PerWheel<double> kBrakeNmPerBar = {{18, 18, 10, 10}};
constexpr double kFullPedalBar = 160;
constexpr double kBuildBarPerSecond = 2000;  // at most; the last of a change takes kBuildSeconds to settle
constexpr double kBuildSeconds = 0.02;

struct Drive : VehicleInputs {
    double pedal = 0;           // 0..1 of kFullPedalBar, or
    double brake_bar = -1;      // (at least 0) the pressure itself
    PerWheel<bool> held{};      // brakes that keep the pressure they have
    PerWheel<bool> released{};  // brakes that let it go
};

// As an anti-lock system cycles each brake, out of phase: build 25 ms, hold 25 ms, release 20 ms.
inline void cycle_brakes(int ms, Drive& in) {
    for (const Wheel wheel : kWheels) {
        const int phase = (ms + 23 * static_cast<int>(index_of(wheel))) % 70;
        in.held[wheel] = phase >= 25 && phase < 50;
        in.released[wheel] = phase >= 50;
    }
}

class Car {
   public:
    explicit Car(const VehicleParams& params = e92_m3()) : vehicle_(params), state(vehicle_.state()) {
    }

    // Rolling straight ahead with the brakes off.
    void init(double speed_kmh) {
        vehicle_.init(speed_kmh);
        state = vehicle_.state();
        caliper_bar = {};
    }

    // The brakes take one step of dt, the vehicle `vehicle_steps` shorter ones.
    void step(double dt, const Drive& in, int substeps = Vehicle::kSubstepsPerMillisecond, int vehicle_steps = 1) {
        const double target_bar = in.brake_bar >= 0 ? in.brake_bar : std::clamp(in.pedal, 0.0, 1.0) * kFullPedalBar;
        VehicleInputs inputs = in;
        for (const Wheel wheel : kWheels) {
            double& bar = caliper_bar[wheel];
            if (!in.held[wheel]) {
                const double rate = ((in.released[wheel] ? 0 : target_bar) - bar) / kBuildSeconds;
                bar += std::clamp(rate, -kBuildBarPerSecond, kBuildBarPerSecond) * dt;
            }
            inputs.brake_torque_nm[wheel] = kBrakeNmPerBar[wheel] * bar;
        }

        vehicle_.set_state(state);
        for (int i = 0; i < vehicle_steps; i++) {
            vehicle_.step(dt / vehicle_steps, inputs, substeps);
        }
        state = vehicle_.state();
    }

    void run_ms(const Drive& in, int ms) {
        for (int i = 0; i < ms; i++) {
            step(kStepSeconds, in);
        }
    }

    const VehicleParams& params() const {
        return vehicle_.params();
    }

    // Vehicle::wheel_loads in the state as it stands, on a level road.
    PerWheel<double> wheel_loads() {
        vehicle_.set_state(state);
        return vehicle_.wheel_loads(1);
    }

    double wheel_kmh(Wheel wheel) const {
        return state.omega_rad_s[wheel] * params().tyre_radius_m * 3.6;
    }

   private:
    Vehicle vehicle_;

   public:
    VehicleState state;
    PerWheel<double> caliper_bar{};
};

}  // namespace vehicle_dynamics::test
