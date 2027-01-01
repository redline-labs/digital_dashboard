#include "mk60e5/top/car.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <ranges>
#include <stdexcept>

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

namespace {

using sc560002::Port;
using vehicle_dynamics::VehicleInputs;

constexpr double kKmhPerMps = 3.6;
constexpr double kDegreesPerRadian = 180 / std::numbers::pi;

// ---- the wheel sensors
constexpr double kTeeth = 48;
constexpr double kEdgesPerTooth = 2;
constexpr double kStandstillKmh = 0.05;  // below it there are no edges

// ---- the pressure sensors: two outputs each, the second inverted, on ratiometric channels of 10 bits. The registers
// of both, in the order of Sensed::bar.
struct PressureChannels {
    uint32_t output;
    uint32_t inverted;
};
constexpr std::array<PressureChannels, 5> kPressureChannels = {{
    {asic_reg::index(0x078), asic_reg::index(0x0E0)},
    {asic_reg::index(0x088), asic_reg::index(0x080)},
    {asic_reg::index(0x0C0), asic_reg::index(0x070)},
    {asic_reg::index(0x058), asic_reg::index(0x0D0)},
    {asic_reg::index(0x068), asic_reg::index(0x0B8)},
}};
// The software's conversion, turned round: it takes the reading as the upper 10 of 16 bits, whose full scale is
// 242.97 bar, and 0 bar is at 24.29 on the one and 218.67 on the other.
constexpr double kFullScaleCounts = 0xFFC0;
constexpr double kFullScaleCentibar = 24297;
constexpr double kCentibarPerBar = 100;
constexpr double kShift = 64;
constexpr double kCountsPerBar = kCentibarPerBar * kFullScaleCounts / kFullScaleCentibar / kShift;
constexpr double kCountsAtZero = 2429.0 * kFullScaleCounts / kFullScaleCentibar / kShift;
constexpr double kInvertedCountsAtZero = 21867.0 * kFullScaleCounts / kFullScaleCentibar / kShift;

// ---- the driver who holds a speed
constexpr double kThrottlePerMps = 0.3;
constexpr double kSpinRatio = 1.08;  // lifts when the faster rear wheel is this much faster than the car ...
constexpr double kSpinMps = 0.5;     // ... and this

double between(double from, double to, double share) {
    return from + (to - from) * share;
}

// A value that is not a number would reach the unit as a standing wheel or 0 bar, and nobody would know.
void check_finite(double value, const char* what, uint64_t at_us) {
    if (!std::isfinite(value)) {
        throw std::runtime_error(std::format("the car's {} is not a number at {:.4f} s", what, double(at_us) / 1e6));
    }
}

}  // namespace

Car::Car(Ecu& ecu, const CarConfig& config)
    : Timed("car", common::Timing::Input),
      ecu_(ecu),
      ticks_per_us_(ecu.machine().cfg.tick_hz / 1'000'000),
      circumference_m_(config.wheel_circumference_m),
      vehicle_(config.vehicle),
      hydraulics_(config.hydraulics),
      engine_(config.vehicle.engine) {
    if (ticks_per_us_ * 1'000'000 != ecu.machine().cfg.tick_hz) {
        throw std::invalid_argument("the clock is not a whole number of ticks per microsecond");
    }
    sending_.fill(true);
    vehicle_.init(config.speed_kmh);
    for (size_t k = 0; k < kCarFrames.size(); k++) {
        senders_[k] = {.next_us = kCarFrames[k].first_us, .count = 0};
    }
    for (size_t k = 0; k < kBuses; k++) {
        buses_[k].connect(*this, Bus(k));
    }
}

double Car::speed_kmh() const {
    return vehicle_.state().body.vx * kKmhPerMps;
}

// ------------------------------------------------------------------------------------------------ time

uint64_t Car::next_event() const {
    const uint64_t frame = std::ranges::min(senders_, {}, &Sender::next_us).next_us;
    return ticks(std::min({next_tick_us_, next_step_us_, frame}));
}

void Car::sync(uint64_t now) {
    const uint64_t now_us = now / ticks_per_us_;
    for (;;) {
        // the first of those at the same time, which are sent in the table's order
        const auto frame = std::ranges::min_element(senders_, {}, &Sender::next_us);
        const uint64_t due = std::min({next_tick_us_, next_step_us_, frame->next_us});
        if (due > now_us) {
            return;
        }
        if (due == next_tick_us_) {
            tick(due);
            next_tick_us_ += kTickUs;
        } else if (due == next_step_us_) {
            step(due);
            next_step_us_ += kStepUs;
        } else {
            const size_t k = size_t(frame - senders_.begin());
            send(k, due);
            frame->next_us += kCarFrames[k].period_us;
        }
    }
}

// ------------------------------------------------------------------------------------------------ the step

void Car::step(uint64_t at_us) {
    ecu_.valves->begin_input_step(ticks(at_us));
    const double seconds = double(at_us) / 1e6;
    ecu_.faults.tick(seconds, common::FaultPhase::Inputs);
    ecu_.faults.tick(seconds, common::FaultPhase::Upsets);
    drive_supply_and_switches(at_us);
    ecu_.faults.tick(seconds, common::FaultPhase::Resets);
    ecu_.valves->end_input_step();

    if (!ecu_.sensor_cluster_supplied()) {
        cluster_supplied_us_ = kNever;
    } else if (cluster_supplied_us_ == kNever) {
        cluster_supplied_us_ = at_us;
    }

    const vehicle_dynamics::VehicleState& car = vehicle_.state();
    const CarInputs in = with_cruise_control(inputs);
    const double axle_torque_nm =
        engine_.step(in.throttle, in.brake_pedal > 0,
                     {.speed_mps = car.body.vx,
                      .rear_axle_rad_s = (car.omega_rad_s[Wheel::RL] + car.omega_rad_s[Wheel::RR]) / 2,
                      .tyre_radius_m = vehicle_.params().tyre_radius_m});
    const Planned next{.in = in, .axle_torque_nm = axle_torque_nm, .gear_ratio = engine_.gear_ratio()};
    before_ = has_planned_ ? planned_ : next;
    planned_ = next;
    has_planned_ = true;
    ticks_into_step_ = 0;
}

void Car::drive_supply_and_switches(uint64_t at_us) {
    ecu_.regulator->set_inputs(inputs.battery_volts, inputs.ignition, ticks(at_us));
    ecu_.soc.ports->set_input(Port::A, port_pin::kBrakePedal, inputs.brake_pedal > 0);
    ecu_.soc.ports->set_input(Port::A, port_pin::kDscButton, !inputs.dsc_button);
    ecu_.soc.ports->set_input(Port::C, port_pin::kParkingBrake, !inputs.parking_brake);
}

CarInputs Car::with_cruise_control(CarInputs in) const {
    if (in.cruise_kmh <= 0 || in.brake_pedal > 0) {
        return in;
    }
    const double direction = in.reverse ? -1 : 1;
    const double speed = direction * vehicle_.state().body.vx;
    in.throttle = std::clamp(in.throttle + kThrottlePerMps * (in.cruise_kmh / kKmhPerMps - speed), 0.0, 1.0);
    const double wheels =
        std::max(direction * vehicle_.wheel_kmh(Wheel::RL), direction * vehicle_.wheel_kmh(Wheel::RR)) / kKmhPerMps;
    if (wheels > speed * kSpinRatio + kSpinMps) {
        in.throttle = 0;
    }
    return in;
}

// ------------------------------------------------------------------------------------------------ the tick

// In the middle of the tick, between the inputs of two steps: held for a step they would be a staircase.
VehicleInputs Car::inputs_now() const {
    const double share = (ticks_into_step_ + 0.5) / kTicksPerStep;
    const auto mid = [share](double from, double to) { return between(from, to, share); };
    const CarInputs& a = before_.in;
    const CarInputs& b = planned_.in;
    VehicleInputs out;
    out.drive_torque_nm = mid(before_.axle_torque_nm, planned_.axle_torque_nm);
    out.throttle = mid(a.throttle, b.throttle);
    out.gear_ratio = planned_.gear_ratio;
    out.reverse = b.reverse;
    out.steer_deg = mid(a.steering_deg, b.steering_deg);
    out.slope = mid(a.slope, b.slope);
    for (const Wheel wheel : kWheels) {
        out.mu[wheel] = mid(a.friction[wheel], b.friction[wheel]);
    }
    return out;
}

Actuators Car::actuators(uint64_t at_us) {
    // where SolenoidBank has each kind; the inlets come first
    constexpr size_t kOutlets = 4;
    constexpr size_t kUsvs = 8;
    constexpr size_t kHsvs = 10;

    Valves& valves = *ecu_.valves;
    valves.begin_input_step(ticks(at_us));
    const SolenoidBank::StepMean mean = valves.take_step_means();
    Actuators out;
    for (const Wheel wheel : kWheels) {
        out.wheel[wheel] = {.inlet_amps = mean.amps[index_of(wheel)],
                            .outlet_open_fraction = mean.pulled_in_fraction[kOutlets + index_of(wheel)]};
    }
    for (const Circuit circuit : kCircuits) {
        out.circuit[circuit] = {.usv_amps = mean.amps[kUsvs + index_of(circuit)],
                                .hsv_open_fraction = mean.pulled_in_fraction[kHsvs + index_of(circuit)]};
    }
    out.pump_speed = valves.advance_pump();
    valves.end_input_step();
    return out;
}

Car::Sensed Car::sense() const {
    Sensed out;
    out.bar[0] = hydraulics_.master_bar;
    for (const Wheel wheel : kWheels) {
        out.wheel_kmh[wheel] = vehicle_.wheel_kmh(wheel);
        out.bar[1 + index_of(wheel)] = hydraulics_.calipers[wheel].bar;
    }
    return out;
}

void Car::tick(uint64_t at_us) {
    constexpr double kTickSeconds = double(kTickUs) / 1e6;
    const Actuators valves = actuators(at_us);
    const double share = (ticks_into_step_ + 0.5) / kTicksPerStep;
    hydraulics_.step(kTickSeconds, {.pedal = between(before_.in.brake_pedal, planned_.in.brake_pedal, share)}, valves,
                     1);
    VehicleInputs in = inputs_now();
    for (const Wheel wheel : kWheels) {
        in.brake_torque_nm[wheel] = hydraulics_.brake_torque(wheel);
    }
    vehicle_.step(kTickSeconds, in, 1);
    ticks_into_step_++;

    const Sensed now = sense();
    for (const double kmh : now.wheel_kmh.items) {
        check_finite(kmh, "wheel speed", at_us);
    }
    for (const double bar : now.bar) {
        check_finite(bar, "brake pressure", at_us);
    }
    check_finite(vehicle_.state().body.yaw_rate, "yaw rate", at_us);

    // The wheels as they will turn in the middle of the next tick, the pressures as they will be at its end.
    const Sensed last = sensed_.value_or(now);
    PerWheel<double> wheel_kmh;
    for (const Wheel wheel : kWheels) {
        const double kmh = now.wheel_kmh[wheel];
        const double coming = kmh + (kmh - last.wheel_kmh[wheel]) / 2;
        wheel_kmh[wheel] = coming * kmh > 0 ? coming : kmh;  // (none turns back within a tick)
    }
    std::array<double, kPressures> bar{};
    for (size_t k = 0; k < bar.size(); k++) {
        bar[k] = std::max(0.0, 2 * now.bar[k] - last.bar[k]);
    }
    sensed_ = now;
    drive_wheel_sensors(wheel_kmh, at_us);
    drive_pressure_sensors(bar, at_us);
}

void Car::drive_wheel_sensors(const PerWheel<double>& kmh, uint64_t at_us) {
    const std::array<Ecu::WheelSpeedInput, 4> channels = ecu_.wheel_speed_inputs();
    for (const Wheel wheel : kWheels) {
        const double speed = std::abs(kmh[wheel]);
        ecu_.asic->wheel_rotation(int(index_of(wheel)), kmh[wheel]);
        uint64_t period = 0;
        if (speed > kStandstillKmh) {
            const double edges_per_second = speed / kKmhPerMps / circumference_m_ * kTeeth * kEdgesPerTooth;
            period = uint64_t(double(ecu_.machine().cfg.tick_hz) / edges_per_second);
        }
        const Ecu::WheelSpeedInput& input = channels[index_of(wheel)];
        input.timer->set_edge_period(input.channel, period, ticks(at_us));
    }
}

void Car::drive_pressure_sensors(const std::array<double, kPressures>& bar, uint64_t at_us) {
    const uint64_t from = ticks(at_us);
    const uint64_t to = ticks(at_us + kTickUs);
    for (size_t k = 0; k < kPressures; k++) {
        ecu_.asic->ramp_fixed_register(kPressureChannels[k].output, bar[k], kCountsPerBar, kCountsAtZero, from, to);
        ecu_.asic->ramp_fixed_register(kPressureChannels[k].inverted, bar[k], -kCountsPerBar, kInvertedCountsAtZero,
                                       from, to);
    }
}

// ------------------------------------------------------------------------------------------------ the frames

bool Car::is_sent(const CarFrame& frame, uint64_t at_us) const {
    if (!sending(frame.sender)) {
        return false;
    }
    if (frame.sender == Neighbour::SensorCluster) {  // (the unit supplies it, not the ignition)
        constexpr auto kWarmUpUs = uint64_t(SensorCluster::kWarmUpSeconds * 1e6);
        return cluster_supplied_us_ != kNever && at_us - cluster_supplied_us_ >= kWarmUpUs;
    }
    return inputs.ignition || frame.sent_without_ignition;
}

Payload Car::payload_of(const CarFrame& frame, uint64_t at_us) {
    constexpr uint8_t kIgnitionBits = 0x0F;  // of the terminal status: the key's positions
    Payload data = frame.data;
    const vehicle_dynamics::VehicleState& car = vehicle_.state();
    switch (frame.sender) {
        case Neighbour::Dme:
        case Neighbour::Gearbox: engine_.fill(frame.id, data); break;
        case Neighbour::Cas:
            if (!inputs.ignition) {
                data[0] &= uint8_t(~kIgnitionBits);
            }
            break;
        case Neighbour::SteeringAngleSensor:
            steering_sensor_.fill(data, car.steer_wheel_rad * kDegreesPerRadian, double(at_us) / 1e6);
            break;
        case Neighbour::SensorCluster:
            cluster_.fill(frame.id, data,
                          {.yaw_rad_s = car.body.yaw_rate,
                           .lateral_mps2 = car.body.ay_sensor,
                           .longitudinal_mps2 = car.body.ax_sensor});
            break;
        case Neighbour::Others: break;
    }
    return data;
}

void Car::send(size_t k, uint64_t at_us) {
    const CarFrame& frame = kCarFrames[k];
    if (!is_sent(frame, at_us)) {
        return;
    }
    const auto count = uint8_t(senders_[k].count);
    buses_[size_t(frame.bus)].send(frame, stamped(frame, payload_of(frame, at_us), count), ticks(at_us));
    if (frame.counts()) {
        senders_[k].count = count_after(frame.alive, count);
    }
    frames_sent_++;
}

void Car::receive(Bus bus, const common::CanFrame& frame) {
    const std::span<const uint8_t> bytes(frame.data.data(), common::classic_payload_bytes(frame));
    if (bus == Bus::PtCan) {
        engine_.receive(uint16_t(frame.id), bytes);
    } else if (!bytes.empty()) {
        cluster_.receive(uint16_t(frame.id), bytes[0]);
    }
}

void Car::BusEnd::connect(Car& car, Bus bus) {
    car_ = &car;
    bus_ = bus;
    car.ecu_.soc.can_bus[size_t(bus)].attach(*this);
}

void Car::BusEnd::send(const CarFrame& frame, const Payload& data, uint64_t at) {
    common::CanFrame out;
    out.id = frame.id;
    out.len = frame.length;
    std::ranges::copy(data, out.data.begin());
    car_->ecu_.soc.can_bus[size_t(bus_)].send(*this, out, at);
}

// The unit's frames only. What else is on the bus stands for ECUs that the car has its own of.
bool Car::BusEnd::receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t) {
    if (&from == &car_->ecu_.soc.can[size_t(bus_)]->controller() && !frame.isExtended && !frame.isRTR) {
        car_->receive(bus_, frame);
    }
    return false;
}

common::CanTransmitter Car::BusEnd::transmitter_of(const common::CanFrame& frame) const {
    const auto row = std::ranges::find_if(
        kCarFrames, [&](const CarFrame& f) { return f.bus == bus_ && f.id == frame.id && !frame.isExtended; });
    if (row == kCarFrames.end() || row->sender == Neighbour::Others) {
        return {};  // one for each identifier
    }
    return {.kind = common::CanTransmitter::Kind::Ecu, .ecu = uint16_t(row->sender)};
}

// ------------------------------------------------------------------------------------------------ snapshots

void Car::save(std::vector<uint8_t>& out) const {
    common::put_value(out, inputs);
    common::put_value(out, vehicle_.state());
    hydraulics_.save(out);
    engine_.save(out);
    cluster_.save(out);
    steering_sensor_.save(out);
    common::put_value(out, sending_);
    common::put_value(out, next_tick_us_);
    common::put_value(out, next_step_us_);
    common::put_value(out, senders_);
    common::put_value(out, frames_sent_);
    common::put_value(out, before_);
    common::put_value(out, planned_);
    common::put_value(out, has_planned_);
    common::put_value(out, ticks_into_step_);
    common::put_value(out, sensed_.has_value());
    common::put_value(out, sensed_.value_or(Sensed{}));
    common::put_value(out, cluster_supplied_us_);
}

void Car::load(const uint8_t*& in) {
    common::get_value(in, inputs);
    vehicle_dynamics::VehicleState state;
    common::get_value(in, state);
    vehicle_.set_state(state);
    hydraulics_.load(in);
    engine_.load(in);
    cluster_.load(in);
    steering_sensor_.load(in);
    common::get_value(in, sending_);
    common::get_value(in, next_tick_us_);
    common::get_value(in, next_step_us_);
    common::get_value(in, senders_);
    common::get_value(in, frames_sent_);
    common::get_value(in, before_);
    common::get_value(in, planned_);
    common::get_value(in, has_planned_);
    common::get_value(in, ticks_into_step_);
    bool has_sensed = false;
    Sensed sensed;
    common::get_value(in, has_sensed);
    common::get_value(in, sensed);
    sensed_ = has_sensed ? std::optional(sensed) : std::nullopt;
    common::get_value(in, cluster_supplied_us_);
}

}  // namespace sim::mk60e5
