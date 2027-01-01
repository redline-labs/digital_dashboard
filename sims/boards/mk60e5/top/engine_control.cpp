#include "mk60e5/top/engine_control.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

namespace {

constexpr double kNmPerCount = 0.5;
constexpr int kNoTorque = 0x800;

double rpm_of(double rad_s) {
    return rad_s * 60 / (2 * std::numbers::pi);
}

double torque_of(int count) {
    return (count >= 0x800 ? count - 0x1000 : count) * kNmPerCount;
}

uint32_t counts_of(double nm) {
    return uint32_t(std::lround(nm / kNmPerCount)) & 0xFFF;
}

// (member by member: the structs have padding)
template <class Archive, class Request>
void each(Archive&& item, Request& request) {
    item(request.kind);
    item(request.air_nm);
    item(request.ignition_nm);
}
template <class Archive, class State>
void each_of_state(Archive&& item, State& state) {
    item(state.gear);
    item(state.rpm);
    item(state.pedal);
    item(state.wish_nm);
    item(state.air_nm);
    item(state.torque_nm);
    for (auto& request : state.requests) {
        each(item, request);
    }
    item(state.newest);
    each(item, state.taken);
    item(state.taken_age);
    item(state.taken_alive);
}

}  // namespace

TorqueRequest TorqueRequest::from(const Payload& data) {
    const int ignition = (data[1] >> 4) | (data[2] << 4);
    const int air = data[3] | ((data[4] & 0x0F) << 8);
    const int kind = (data[4] >> 4) & 3;
    if (kind == 0 || kind == 3 || air == kNoTorque) {
        return {};
    }
    return {
        .kind = Kind(kind), .air_nm = torque_of(air), .ignition_nm = torque_of(ignition == kNoTorque ? air : ignition)};
}

void EngineControl::receive(uint16_t id, std::span<const uint8_t> bytes) {
    if (id != can_id::kTorqueRequest || bytes.size() < 5 || bytes.size() > 8) {
        return;
    }
    Payload data{};
    std::ranges::copy(bytes, data.begin());
    const uint8_t sum = data[0];
    data[0] = 0;
    const int alive = data[1] & 0x0F;
    if (sum != sum8(id, {data.data(), bytes.size()}) || alive == state_.taken_alive) {
        return;
    }
    state_.taken_alive = alive;
    state_.taken = TorqueRequest::from(data);
    state_.taken_age = 0;
}

// As many gears as the speed calls for, so a run that starts at speed is in its gear at once. Shifting down with the
// clutch in while braking would put the drag of first gear on a rear axle that has little grip: the gear stays until
// the clutch opens.
void EngineControl::shift(bool braking, double wheel_rad_s) {
    constexpr int kTopGear = vehicle_dynamics::EngineParams::kGearCount - 1;
    const auto rpm_in = [&](int gear) { return rpm_of(wheel_rad_s) * params_.overall_ratio(gear); };
    while (state_.gear < kTopGear && rpm_in(state_.gear) > params_.upshift_rpm) {
        state_.gear++;
    }
    while (!braking && state_.gear > 0 && rpm_in(state_.gear - 1) < params_.downshift_rpm) {
        state_.gear--;
    }
}

// The one that the DME had `torque_delay_s` ago.
TorqueRequest EngineControl::delayed_request() {
    state_.newest = (state_.newest + 1) % kHistory;
    state_.requests[state_.newest] = state_.taken_age > kRequestTimeoutSteps ? TorqueRequest{} : state_.taken;
    state_.taken_age = std::min(state_.taken_age + 1, kRequestTimeoutSteps + 1);
    const long delay = std::clamp(std::lround(params_.torque_delay_s / kStepSeconds), 0L, long(kHistory) - 1);
    return state_.requests[(state_.newest + kHistory - size_t(delay)) % kHistory];
}

double EngineControl::step(double throttle, bool braking, const Motion& motion) {
    shift(braking, motion.speed_mps / motion.tyre_radius_m);
    state_.rpm = std::max(params_.idle_rpm, rpm_of(std::abs(motion.rear_axle_rad_s)) * gear_ratio());
    state_.pedal = std::clamp(throttle, 0.0, 1.0);
    state_.wish_nm = params_.driver_wish_nm(state_.pedal, state_.rpm);

    const TorqueRequest request = delayed_request();
    double target = state_.wish_nm;
    switch (request.kind) {
        case TorqueRequest::Kind::None: break;
        case TorqueRequest::Kind::Single: target = std::max(target, request.air_nm); break;
        case TorqueRequest::Kind::Pair: target = std::min(target, request.air_nm); break;
    }
    state_.air_nm +=
        (target - state_.air_nm) * std::min(1.0, kStepSeconds / std::max(params_.air_path_lag_s, kStepSeconds));

    state_.torque_nm = state_.air_nm;
    if (request.kind == TorqueRequest::Kind::Pair) {
        // (the ignition makes no drag that the engine would not make anyway)
        state_.torque_nm = std::max(std::min(state_.air_nm, request.ignition_nm), std::min(state_.air_nm, 0.0));
    }
    return state_.torque_nm * gear_ratio();
}

// Torques are in the high nibble of byte 1 and byte 2, in 0.5 N m. 0x0A8 has the torque that the engine gives, 0x0AA
// the one the driver asks for, with the pedal and the speed in 0.25 rpm. That 0x0A9 has the engine's drag is assumed,
// and its place is another one.
void EngineControl::fill(uint16_t id, Payload& data) const {
    const auto put_torque = [&data](double nm) {
        const uint32_t counts = counts_of(nm);
        data[1] = uint8_t((data[1] & 0x0F) | ((counts & 0x0F) << 4));
        data[2] = uint8_t(counts >> 4);
    };
    if (id == can_id::kEngineTorque) {
        put_torque(state_.torque_nm);
    } else if (id == can_id::kEngineSpeed) {
        put_torque(state_.wish_nm);
        data[3] = uint8_t(std::lround(state_.pedal * 254));
        const long quarter_rpm = std::lround(state_.rpm * 4);
        data[4] = uint8_t(quarter_rpm);
        data[5] = uint8_t(quarter_rpm >> 8);
    } else if (id == can_id::kEngineDrag) {
        const uint32_t counts = counts_of(params_.overrun_nm(state_.rpm));
        data[2] = uint8_t(counts);
        data[3] = uint8_t((data[3] & 0xF0) | (counts >> 8));
    }
}

void EngineControl::save(std::vector<uint8_t>& out) const {
    each_of_state([&out](const auto& item) { common::put_value(out, item); }, state_);
}

void EngineControl::load(const uint8_t*& in) {
    each_of_state([&in](auto& item) { common::get_value(in, item); }, state_);
}

}  // namespace sim::mk60e5
