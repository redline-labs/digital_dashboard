#include "mk60e5/top/chassis_sensors.h"

#include <algorithm>
#include <cmath>

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

namespace {

constexpr double kYawCountsPerRadS = -20000;
constexpr double kStandardGravity = 9.80665;
constexpr double kCountsPerMps2 = 1000 / kStandardGravity;  // a count is a thousandth of g
constexpr double kYawTestOffset = 0x2000;
constexpr double kAccelerationTestOffset = 0x900;

constexpr double kSteeringDegreesPerCount = 0.04395 * 1029 / 1024;
constexpr double kSteeringLimit = 32606;

// Low byte first.
void put_signed(Payload& data, size_t at, double counts) {
    const long value = std::lround(std::clamp(counts, -32767.0, 32767.0));
    data[at] = uint8_t(value);
    data[at + 1] = uint8_t(value >> 8);
}

double steering_counts(double degrees) {
    return std::clamp(degrees / kSteeringDegreesPerCount, -kSteeringLimit, kSteeringLimit);
}

}  // namespace

void SensorCluster::receive(uint16_t id, uint8_t first_byte) {
    if (id == can_id::kSelfTestRequest) {
        request_ = first_byte;
    }
}

// A test starts when its bit comes on, and runs to its end.
void SensorCluster::next_frame() {
    const auto advance = [this](int& test, uint8_t bit, int frames) {
        if (test == kIdle && (request_ & ~request_before_ & bit) != 0) {
            test = 0;
        }
        if (test != kIdle && ++test > frames) {
            test = kIdle;
        }
    };
    advance(yaw_test_, 0x01, kYawTestFrames);
    advance(acceleration_test_, 0x02, kAccelerationTestFrames);
    request_before_ = request_;
}

void SensorCluster::fill(uint16_t id, Payload& data, const BodyMotion& motion) {
    const auto offset = [this] { return kAccelerationOffset.has(acceleration_test_) ? kAccelerationTestOffset : 0; };
    data.fill(0);
    if (id == can_id::kYawAndLateral) {
        next_frame();
        put_signed(data, 0, motion.yaw_rad_s * kYawCountsPerRadS + (kYawAnswered.has(yaw_test_) ? kYawTestOffset : 0));
        put_signed(data, 4, -motion.lateral_mps2 * kCountsPerMps2 + offset());
    } else if (id == can_id::kLongitudinal) {
        put_signed(data, 4, motion.longitudinal_mps2 * kCountsPerMps2 + offset());
    } else if (id == can_id::kSelfTestAnswer) {
        data[0] = kAccelerationAnswered.has(acceleration_test_) ? 0x80 : 0;
        data[1] = kYawAnswered.has(yaw_test_) ? 0x88 : 0;
    }
}

void SteeringAngleSensor::fill(Payload& data, double degrees, double seconds) {
    constexpr uint32_t kMultiplex = 13;
    constexpr std::array<uint8_t, 3> kCheckField{0xF7, 0xEF, 0xE7};  // 1, 2, 3, inverted, at bit 3
    const double since = seconds - at_;
    const double rate = at_ < 0 || since <= 0 ? 0 : (degrees - degrees_) / since;
    degrees_ = degrees;
    at_ = seconds;

    const uint32_t part = frames_ % kMultiplex;
    data.fill(0);
    put_signed(data, 0, steering_counts(degrees));
    data[3] = 0xFF;
    data[4] = kCheckField[frames_ % kCheckField.size()];
    data[5] = uint8_t(part << 4);
    switch (part) {
        case 0:
            data[6] = kIdentity[0];
            data[7] = kIdentity[1];
            break;
        case 1:
            data[6] = kIdentity[2];
            data[7] = kIdentity[3];
            break;
        case 2: data[7] = 0xFF; break;
        case 11: put_signed(data, 6, steering_counts(rate)); break;
        default: break;
    }
    frames_++;
}

void SensorCluster::save(std::vector<uint8_t>& out) const {
    common::put_value(out, request_);
    common::put_value(out, request_before_);
    common::put_value(out, yaw_test_);
    common::put_value(out, acceleration_test_);
}

void SensorCluster::load(const uint8_t*& in) {
    common::get_value(in, request_);
    common::get_value(in, request_before_);
    common::get_value(in, yaw_test_);
    common::get_value(in, acceleration_test_);
}

void SteeringAngleSensor::save(std::vector<uint8_t>& out) const {
    common::put_value(out, frames_);
    common::put_value(out, degrees_);
    common::put_value(out, at_);
}

void SteeringAngleSensor::load(const uint8_t*& in) {
    common::get_value(in, frames_);
    common::get_value(in, degrees_);
    common::get_value(in, at_);
}

}  // namespace sim::mk60e5
