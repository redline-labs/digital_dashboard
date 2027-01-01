// The car around the unit: the driver, the engine, the body on its wheels and the brakes, and the other ECUs' frames.
// It reads what the unit does to its valves, its pump and its frames, and drives the unit's sensors, switches, supply
// and buses.
//
// Three things happen at times of their own, in this order where they fall together:
//   a tick   every 100 us: the brakes and the body move over the 100 us that have passed, with what the valves did in
//            them, and the sensors follow
//   a step   every 1 ms: supply, switches, engine, and the inputs of the ticks to come
//   a frame  by its period (car_frames.h)
//
// A sensor cannot wait for the next tick, so between two each signal goes on as it went between the last two.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "common/can_bus.h"
#include "common/clock.h"
#include "common/timed.h"
#include "mk60e5/board/ecu.h"
#include "mk60e5/plant/circuits.h"
#include "mk60e5/plant/hydraulics.h"
#include "mk60e5/top/car_frames.h"
#include "mk60e5/top/chassis_sensors.h"
#include "mk60e5/top/engine_control.h"
#include "vehicle_dynamics/presets.h"
#include "vehicle_dynamics/vehicle.h"

namespace sim::mk60e5 {

// What the driver and the road do. Changed at any time, and taken over the millisecond after the next step.
struct CarInputs {
    double brake_pedal = 0;   // 0 to 1: of HydraulicParams::master_max_bar
    double throttle = 0;      // 0 to 1
    double steering_deg = 0;  // at the steering wheel, left positive
    // A driver who holds this speed while not braking, and lifts when the rear wheels spin. 0: only `throttle`.
    double cruise_kmh = 0;
    double slope = 0;                                      // rise over run, uphill positive
    PerWheel<double> friction = PerWheel<double>::all(1);  // the road's: 1 is dry
    double battery_volts = kNominalBatteryVolts;
    bool ignition = true;
    bool reverse = false;
    bool dsc_button = false;  // pressed
    bool parking_brake = false;
    std::array<uint8_t, 4> unused{};  // (a snapshot takes the bytes: no padding)
};

struct CarConfig {
    vehicle_dynamics::VehicleParams vehicle = vehicle_dynamics::e92_m3();
    HydraulicParams hydraulics{};
    double speed_kmh = 0;  // at the start, rolling straight ahead
    // Chosen so that the unit's software reads the car's speed.
    double wheel_circumference_m = 1.990;
};

class Car final : public common::Timed {
   public:
    static constexpr uint64_t kTickUs = 100;
    static constexpr uint64_t kStepUs = 1000;
    static constexpr int kTicksPerStep = int(kStepUs / kTickUs);

    // `ecu` has to outlive it, and its clock to be a whole number of ticks per microsecond. Add it to the machine.
    Car(Ecu& ecu, const CarConfig& config = {});

    CarInputs inputs{};

    // Whether the frames of one of the other ECUs come from here. Off when something else on the bus sends them, a real
    // one or another simulation; the car goes on as it does.
    void set_sending(Neighbour neighbour, bool on) {
        sending_.at(size_t(neighbour)) = on;
    }
    bool sending(Neighbour neighbour) const {
        return sending_.at(size_t(neighbour));
    }

    const vehicle_dynamics::Vehicle& vehicle() const {
        return vehicle_;
    }
    const Hydraulics& hydraulics() const {
        return hydraulics_;
    }
    const EngineControl& engine() const {
        return engine_;
    }
    double speed_kmh() const;
    uint64_t frames_sent() const {
        return frames_sent_;
    }

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    // The inputs too, so that a restored run goes on as it did.
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    // The other ECUs' end of a bus.
    class BusEnd final : public common::CanNode {
       public:
        void connect(Car& car, Bus bus);
        void send(const CarFrame& frame, const Payload& data, uint64_t at);
        bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override;
        common::CanTransmitter transmitter_of(const common::CanFrame& frame) const override;

       private:
        Car* car_ = nullptr;
        Bus bus_ = Bus::PtCan;
    };

    static constexpr size_t kPressures = 5;  // the master cylinder's, then the wheels'
    // What the sensors were last given.
    struct Sensed {
        PerWheel<double> wheel_kmh{};
        std::array<double, kPressures> bar{};
    };
    struct Sender {
        uint64_t next_us;
        uint64_t count;  // the alive counter's next value
    };

    uint64_t ticks(uint64_t us) const {
        return us * ticks_per_us_;
    }
    void tick(uint64_t at_us);
    void step(uint64_t at_us);
    void send(size_t frame, uint64_t at_us);

    void drive_supply_and_switches(uint64_t at_us);
    CarInputs with_cruise_control(CarInputs in) const;
    vehicle_dynamics::VehicleInputs inputs_now() const;
    Actuators actuators(uint64_t at_us);
    Sensed sense() const;
    void drive_wheel_sensors(const PerWheel<double>& kmh, uint64_t at_us);
    void drive_pressure_sensors(const std::array<double, kPressures>& bar, uint64_t at_us);
    bool is_sent(const CarFrame& frame, uint64_t at_us) const;
    Payload payload_of(const CarFrame& frame, uint64_t at_us);
    void receive(Bus bus, const common::CanFrame& frame);

    Ecu& ecu_;
    uint64_t ticks_per_us_;
    double circumference_m_;
    vehicle_dynamics::Vehicle vehicle_;
    Hydraulics hydraulics_;
    EngineControl engine_;
    SensorCluster cluster_;
    SteeringAngleSensor steering_sensor_;
    std::array<BusEnd, kBuses> buses_;
    std::array<bool, kNeighbourNames.size()> sending_{};

    uint64_t next_tick_us_ = kTickUs;
    uint64_t next_step_us_ = 0;
    std::array<Sender, kCarFrames.size()> senders_{};
    uint64_t frames_sent_ = 0;
    // Of the inputs, at the step before and at the last one. The ticks go from one to the other.
    struct Planned {
        CarInputs in{};
        double axle_torque_nm = 0;
        double gear_ratio = 0;
    };
    Planned before_{};
    Planned planned_{};
    bool has_planned_ = false;
    int ticks_into_step_ = 0;
    std::optional<Sensed> sensed_;
    uint64_t cluster_supplied_us_ = kNever;
};

}  // namespace sim::mk60e5
