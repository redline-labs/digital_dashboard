// The sensors on the chassis bus, F-CAN: the cluster with the yaw rate and the accelerations, which tests itself when
// the brake controller asks, and the steering-angle sensor.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "mk60e5/top/car_frames.h"

namespace sim::mk60e5 {

// What the cluster measures, in the car's directions: forward, left and a turn to the left are positive.
struct BodyMotion {
    double yaw_rad_s = 0;
    double lateral_mps2 = 0;
    double longitudinal_mps2 = 0;
};

// In the frames a turn to the right and an acceleration to the right are positive. The scales are of low confidence.
//
// The unit asks for a test in its frame 0x080: bit 0 of byte 0 for the yaw rate, bit 1 for the accelerations. The
// cluster acknowledges in 0x0D4 and meanwhile adds an offset to what it measures. Times are in frames of 0x0CD.
class SensorCluster {
   public:
    static constexpr double kWarmUpSeconds = 0.2;  // from its supply, which the unit switches, to its first frame

    void receive(uint16_t id, uint8_t first_byte);
    void fill(uint16_t id, Payload& data, const BodyMotion& motion);

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    struct Window {
        int first;
        int last;
        bool has(int frame) const {
            return frame >= first && frame <= last;
        }
    };
    static constexpr int kIdle = -1;
    static constexpr int kYawTestFrames = 30;
    static constexpr int kAccelerationTestFrames = 14;
    static constexpr Window kYawAnswered{2, 28};
    static constexpr Window kAccelerationAnswered{2, 12};
    static constexpr Window kAccelerationOffset{3, 10};

    void next_frame();

    uint8_t request_ = 0;
    uint8_t request_before_ = 0;
    int yaw_test_ = kIdle;
    int acceleration_test_ = kIdle;
};

// Multiplexed over 13 frames: the angle and a check field in all, and in some its identity, a status word and the
// rate. The check field is never 0 and changes with each frame, or the receiver holds the last one; the sensor's own
// sequence is not known.
class SteeringAngleSensor {
   public:
    // The unit has the identity in its EEPROM and compares.
    static constexpr std::array<uint8_t, 4> kIdentity{0x12, 0x34, 0x56, 0x78};

    // `degrees` at the steering wheel, left positive, at `seconds`.
    void fill(Payload& data, double degrees, double seconds);

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    uint32_t frames_ = 0;
    double degrees_ = 0;  // the last frame's
    double at_ = -1;      // and when that was
};

}  // namespace sim::mk60e5
