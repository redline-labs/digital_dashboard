// The car's other ECUs: counters and checksums, the engine under the unit's torque requests, the chassis sensors.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "mctest/test.h"
#include "mk60e5/top/car_frames.h"
#include "mk60e5/top/chassis_sensors.h"
#include "mk60e5/top/engine_control.h"

using namespace sim::mk60e5;

namespace {

const CarFrame& frame_of(Bus bus, uint16_t id) {
    return *std::ranges::find_if(kCarFrames, [=](const CarFrame& f) { return f.bus == bus && f.id == id; });
}

vehicle_dynamics::EngineParams engine_params() {
    vehicle_dynamics::EngineParams p;
    p.full_load = {{{1000, 250}, {4000, 400}, {8000, 350}}};
    p.full_load_points = 3;
    p.gear_ratios = {4, 2.5, 1.7, 1.25, 1, 0.9};
    p.final_drive_ratio = 4;
    p.idle_rpm = 750;
    p.rev_limit_rpm = 8300;
    p.rev_limit_range_rpm = 200;
    p.upshift_rpm = 7000;
    p.downshift_rpm = 3000;
    p.overrun_torque_nm = -30;
    p.overrun_min_rpm = 1000;
    p.overrun_redline_torque_nm = -70;
    p.torque_delay_s = 0.020;
    p.air_path_lag_s = 0.150;
    return p;
}

bool near(double a, double b, double within) {
    return std::abs(a - b) <= within;
}

constexpr double kRadius = 0.33;
constexpr EngineControl::Motion at(double mps) {
    return {.speed_mps = mps, .rear_axle_rad_s = mps / kRadius, .tyre_radius_m = kRadius};
}

// 0x0B6 as the unit sends it.
std::array<uint8_t, 5> request_frame(int kind, int air, int ignition, uint8_t alive) {
    std::array<uint8_t, 5> bytes{0, uint8_t(alive | ((ignition & 0xF) << 4)), uint8_t(ignition >> 4), uint8_t(air),
                                 uint8_t(((air >> 8) & 0xF) | (kind << 4))};
    bytes[0] = sum8(can_id::kTorqueRequest, bytes);
    return bytes;
}

int signed_at(const Payload& data, size_t at) {
    return int16_t(uint16_t(data[at] | (data[at + 1] << 8)));
}

}  // namespace

// The last of them is a J1850 CRC's check value.
TEST(checksums_of_known_bytes) {
    CHECK_EQ(int(sum8(0x0A8, std::array<uint8_t, 2>{0x00, 0x05})), 0xAD);
    CHECK_EQ(int(sum8(0x130, std::array<uint8_t, 2>{0xF0, 0xF0})), 0x10 + 3);
    CHECK_EQ(int(sum4(0x130, std::array<uint8_t, 2>{0xF0, 0xF0})), 1 + 3);
    CHECK_EQ(int(crc_j1850(std::array<uint8_t, 9>{'1', '2', '3', '4', '5', '6', '7', '8', '9'})), 0x4B);
}

TEST(a_stamp_changes_only_the_counters_and_the_checksums_place) {
    for (const CarFrame& frame : kCarFrames) {
        Payload ones;
        ones.fill(0xFF);
        const Payload out = stamped(frame, ones, 9);
        for (uint8_t at = 0; at < 8; at++) {
            const bool taken = (frame.counts() && at == frame.alive.byte) ||
                               (frame.checksum.kind != ChecksumKind::None && at == frame.checksum.byte);
            CHECK(taken || out[at] == 0xFF);
        }
        if (frame.counts()) {
            const int shift = frame.alive.nibble == Nibble::High ? 4 : 0;
            CHECK_EQ((out[frame.alive.byte] >> shift) & 0xF, 9);
        }
    }
}

TEST(a_receiver_finds_the_checksum_right) {
    const CarFrame& torque = frame_of(Bus::PtCan, can_id::kEngineTorque);
    Payload data = stamped(torque, {0, 0, 1, 2, 3, 4, 5, 6}, 7);
    const uint8_t sum = data[0];
    data[0] = 0;
    CHECK_EQ(int(sum), int(sum8(torque.id, data)));
}

TEST(counters_wrap_after_their_last_value) {
    const AliveCounter bmw{.byte = 0, .nibble = Nibble::Low};
    CHECK_EQ(int(count_after(bmw, 13)), 14);
    CHECK_EQ(int(count_after(bmw, 14)), 0);
    const AliveCounter whole{.byte = 0, .nibble = Nibble::Low, .last = 15};
    CHECK_EQ(int(count_after(whole, 14)), 15);
    CHECK_EQ(int(count_after(whole, 15)), 0);
}

TEST(a_torque_request_is_read_from_its_bits) {
    const auto read = [](int kind, int air, int ignition) {
        Payload data{};
        std::ranges::copy(request_frame(kind, air, ignition, 0), data.begin());
        return TorqueRequest::from(data);
    };
    CHECK(read(2, 200, 100) == (TorqueRequest{TorqueRequest::Kind::Pair, 100, 50}));
    CHECK(read(1, 0xFFE, 0xFFE) == (TorqueRequest{TorqueRequest::Kind::Single, -1, -1}));
    CHECK(read(2, 200, 0x800) == (TorqueRequest{TorqueRequest::Kind::Pair, 100, 100}));
    CHECK(read(2 | 4, 200, 100) == (TorqueRequest{TorqueRequest::Kind::Pair, 100, 50}));  // bit 38 is another signal
    CHECK(read(0, 200, 100) == TorqueRequest{});
    CHECK(read(3, 200, 100) == TorqueRequest{});
    CHECK(read(2, 0x800, 100) == TorqueRequest{});
}

TEST(the_engine_cuts_by_ignition_after_the_dead_time) {
    EngineControl engine(engine_params());
    for (int i = 0; i < 2000; i++) {
        engine.step(1, false, at(10));
    }
    CHECK(engine.torque_nm() > 300);
    int steps = 0;
    for (; engine.torque_nm() > 300 && steps < 100; steps++) {
        engine.receive(can_id::kTorqueRequest, request_frame(2, 200, 100, uint8_t(steps % 15)));
        engine.step(1, false, at(10));
    }
    CHECK_EQ(steps, 21);
    CHECK_EQ(engine.torque_nm(), 50.0);
}

TEST(a_single_request_raises_the_closed_throttles_torque) {
    EngineControl engine(engine_params());
    for (int i = 0; i < 2000; i++) {
        engine.step(0, false, at(20));
    }
    CHECK(engine.torque_nm() < -30);
    for (int i = 0; i < 2000; i++) {
        engine.receive(can_id::kTorqueRequest, request_frame(1, 20, 20, uint8_t(i % 15)));
        engine.step(0, false, at(20));
    }
    CHECK(near(engine.torque_nm(), 10, 0.1));
}

TEST(a_request_that_is_not_renewed_is_dropped) {
    EngineControl engine(engine_params());
    const auto run = [&engine](int steps) {
        for (int i = 0; i < steps; i++) {
            engine.step(1, false, at(10));
        }
        return engine.torque_nm();
    };
    run(2000);
    engine.receive(can_id::kTorqueRequest, request_frame(2, 200, 100, 1));
    CHECK_EQ(run(50), 50.0);
    // (neither a counter that stands still nor a wrong sum renews it)
    for (int i = 0; i < 100; i++) {
        engine.receive(can_id::kTorqueRequest, request_frame(2, 200, 100, 1));
        auto wrong = request_frame(2, 200, 100, 2);
        wrong[0] ^= 1;
        engine.receive(can_id::kTorqueRequest, wrong);
        run(1);
    }
    CHECK(run(50) > 100);
}

TEST(who_brakes_does_not_shift_down) {
    EngineControl engine(engine_params());
    engine.step(0, false, at(60));
    const int gear = engine.gear();
    CHECK(gear >= 3);
    engine.step(0, true, at(5));
    CHECK_EQ(engine.gear(), gear);
    engine.step(0, false, at(5));
    CHECK_EQ(engine.gear(), 0);
}

TEST(the_dmes_frames_say_what_the_engine_does) {
    EngineControl engine(engine_params());
    for (int i = 0; i < 3000; i++) {
        engine.step(0.5, false, at(10));
    }
    Payload data{};
    engine.fill(can_id::kEngineSpeed, data);
    CHECK_EQ(int(data[3]), 127);
    CHECK(near((data[4] | (data[5] << 8)) * 0.25, engine.rpm(), 0.13));
    engine.fill(can_id::kEngineTorque, data);
    CHECK(near(((data[1] >> 4) | (data[2] << 4)) * 0.5, engine.torque_nm(), 0.26));
    Payload drag{};
    engine.fill(can_id::kEngineDrag, drag);
    CHECK(near(((drag[2] | (drag[3] << 8)) - 0x1000) * 0.5, engine_params().overrun_nm(engine.rpm()), 0.26));
}

TEST(the_engines_state_comes_back) {
    EngineControl engine(engine_params());
    engine.receive(can_id::kTorqueRequest, request_frame(2, 200, 100, 1));
    for (int i = 0; i < 15; i++) {
        engine.step(1, false, at(10));
    }
    std::vector<uint8_t> saved;
    engine.save(saved);
    EngineControl other(engine_params());
    const uint8_t* in = saved.data();
    other.load(in);
    CHECK(in == saved.data() + saved.size());
    for (int i = 0; i < 200; i++) {
        CHECK_EQ(engine.step(1, false, at(10)), other.step(1, false, at(10)));
    }
}

TEST(the_cluster_counts_turns_to_the_right) {
    SensorCluster cluster;
    Payload data;
    const BodyMotion motion{.yaw_rad_s = 0.1, .lateral_mps2 = 9.80665, .longitudinal_mps2 = -4.903325};
    cluster.fill(can_id::kYawAndLateral, data, motion);
    CHECK_EQ(signed_at(data, 0), -2000);
    CHECK_EQ(signed_at(data, 4), -1000);
    cluster.fill(can_id::kLongitudinal, data, motion);
    CHECK_EQ(signed_at(data, 4), -500);
}

TEST(the_cluster_answers_each_test_while_it_runs) {
    SensorCluster cluster;
    std::vector<int> yaw_offset;
    std::vector<int> lateral_offset;
    std::vector<int> yaw_answer;
    std::vector<int> acceleration_answer;
    cluster.receive(can_id::kSelfTestRequest, 0x03);  // stays on: one test each
    for (int frame = 1; frame <= 60; frame++) {
        Payload data;
        cluster.fill(can_id::kYawAndLateral, data, {});
        if (signed_at(data, 0) == 0x2000) {
            yaw_offset.push_back(frame);
        }
        if (signed_at(data, 4) == 0x900) {
            lateral_offset.push_back(frame);
        }
        cluster.fill(can_id::kSelfTestAnswer, data, {});
        if (data[1] == 0x88) {
            yaw_answer.push_back(frame);
        }
        if (data[0] == 0x80) {
            acceleration_answer.push_back(frame);
        }
    }
    const auto is = [](const std::vector<int>& frames, int first, int last) {
        return int(frames.size()) == last - first + 1 && frames.front() == first && frames.back() == last;
    };
    CHECK(is(yaw_offset, 2, 28) && is(yaw_answer, 2, 28));
    CHECK(is(lateral_offset, 3, 10) && is(acceleration_answer, 2, 12));
}

TEST(the_steering_sensor_sends_its_parts_in_turn) {
    SteeringAngleSensor sensor;
    Payload before{};
    for (int frame = 0; frame < 26; frame++) {
        Payload data;
        sensor.fill(data, frame * 1.0, frame * 0.01);  // 100 degrees a second
        CHECK_EQ(int(data[5] >> 4), frame % 13);
        CHECK(data[4] != before[4]);
        CHECK(near(signed_at(data, 0) * 0.04395 * 1029 / 1024, frame, 0.03));
        if (frame % 13 == 0) {
            CHECK(data[6] == 0x12 && data[7] == 0x34);
        } else if (frame % 13 == 1) {
            CHECK(data[6] == 0x56 && data[7] == 0x78);
        } else if (frame % 13 == 11) {
            CHECK(near(signed_at(data, 6) * 0.04395 * 1029 / 1024, 100, 0.03));
        }
        before = data;
    }
}
