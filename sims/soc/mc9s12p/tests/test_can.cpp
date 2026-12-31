// The CAN controller: initialisation mode, transmission and its order, the five-deep receiver, filters, sleep.
#include <utility>
#include <vector>

#include "bench.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::mc9s12p;
using common::CanFrame;

namespace {

constexpr uint16_t kCan = 0x0140;

struct Tester final : common::CanNode {
    std::vector<std::pair<CanFrame, uint64_t>> got;
    bool receive(const CanFrame& frame, const common::CanNode&, uint64_t now) override {
        got.emplace_back(frame, now);
        return true;
    }
};

struct CanBench : Bench {
    common::CanBus bus;
    Tester tester;
    CanBench() {
        soc.can->attach(bus);
        bus.attach(tester);
        fast();
        initialise(0);
    }
    // 1 Mbit/s from the bus clock, every frame taken, plus more of CTL1.
    void initialise(uint8_t control1) {
        w(kCan + 0, 0x01);
        w(kCan + 1, uint8_t(0xC0 | control1));
        w(kCan + 2, 0x41);
        w(kCan + 3, 0x76);
        for (uint16_t k = 0; k < 4; k++) {
            w(uint16_t(kCan + 0x14 + k), 0xFF);
            w(uint16_t(kCan + 0x1C + k), 0xFF);
        }
        w(kCan + 0, 0x00);
    }
    void queue(uint8_t buffer, uint32_t id, uint8_t priority, uint8_t first = 0) {
        w(kCan + 0x0A, buffer);
        w(kCan + 0x30, uint8_t(id >> 3));
        w(kCan + 0x31, uint8_t((id & 7) << 5));
        w(kCan + 0x34, first);
        w(kCan + 0x3C, 8);
        w(kCan + 0x3D, priority);
        w(kCan + 6, buffer);
    }
    void from_outside(uint32_t id, uint8_t first = 0) {
        CanFrame f;
        f.id = id;
        f.len = 8;
        f.data[0] = first;
        bus.send(tester, f, soc.m.now());
    }
};

}  // namespace

TEST(off_the_bus_after_reset) {
    Bench b;
    CHECK_EQ(int(b.r(kCan + 0)), 0x01);
    CHECK_EQ(int(b.r(kCan + 1)), 0x11);
    CHECK_EQ(int(b.r(kCan + 6)), 0x07);
    CHECK(!b.soc.can->on_bus());
    CHECK_EQ(b.soc.can->bit_rate(), 0u);
}

TEST(timing_is_set_in_initialisation_mode_only) {
    CanBench b;
    CHECK_EQ(b.soc.can->bit_rate(), 1'000'000u);
    b.w(kCan + 2, 0x43);
    b.w(kCan + 1, 0x90);
    CHECK_EQ(b.soc.can->bit_rate(), 1'000'000u);
    CHECK_EQ(int(b.r(kCan + 1)), 0xC0);
}

TEST(a_frame_takes_its_time) {
    CanBench b;
    b.queue(1, 0x0F0, 0, 0x80);
    CHECK_EQ(b.r(kCan + 6) & 7, 6);
    b.run_us(110);
    CHECK(b.tester.got.empty());
    b.run_us(2);
    CHECK_EQ(b.tester.got.size(), 1u);
    CHECK_EQ(b.tester.got[0].first.id, 0x0F0u);
    CHECK_EQ(int(b.tester.got[0].first.data[0]), 0x80);
    CHECK_EQ(b.r(kCan + 6) & 7, 7);
}

TEST(the_window_is_the_lowest_selected_buffer) {
    CanBench b;
    b.w(kCan + 0x0A, 0x06);
    CHECK_EQ(int(b.r(kCan + 0x0A)), 0x02);
    b.w(kCan + 0x34, 0x5A);
    b.w(kCan + 0x0A, 0x04);
    CHECK_EQ(int(b.r(kCan + 0x34)), 0);
    b.w(kCan + 0x0A, 0x02);
    CHECK_EQ(int(b.r(kCan + 0x34)), 0x5A);
    b.w(kCan + 0x0A, 0x00);
    CHECK_EQ(int(b.r(kCan + 0x34)), 0);
}

TEST(priority_and_then_the_lowest_buffer) {
    CanBench b;
    b.queue(4, 0x104, 9);  // on the wire at once
    b.queue(1, 0x101, 5);
    b.queue(2, 0x102, 5);
    b.run_us(120);
    b.queue(4, 0x105, 1);
    b.run_us(500);
    CHECK_EQ(b.tester.got.size(), 4u);
    CHECK_EQ(b.tester.got[1].first.id, 0x101u);
    CHECK_EQ(b.tester.got[2].first.id, 0x105u);
    CHECK_EQ(b.tester.got[3].first.id, 0x102u);
}

TEST(a_queued_buffer_cannot_be_written) {
    CanBench b;
    b.queue(1, 0x101, 0, 0x11);
    b.w(kCan + 0x34, 0x22);
    b.run_us(200);
    CHECK_EQ(int(b.tester.got.at(0).first.data[0]), 0x11);
}

TEST(aborting) {
    CanBench b;
    b.queue(1, 0x101, 0);
    b.queue(2, 0x102, 0);
    b.w(kCan + 8, 0x03);
    CHECK_EQ(int(b.r(kCan + 9)), 0x02);  // the other is on the wire
    CHECK_EQ(b.r(kCan + 6) & 7, 6);
    b.run_us(500);
    CHECK_EQ(b.tester.got.size(), 1u);
}

TEST(five_messages_wait_and_the_sixth_is_lost) {
    CanBench b;
    for (uint8_t k = 0; k < 6; k++) {
        b.from_outside(0x200, k);
    }
    CHECK_EQ(b.r(kCan + 4) & 0x03, 0x03);
    CHECK_EQ(b.soc.can->frames_missed(), 1u);
    for (uint8_t k = 0; k < 5; k++) {
        CHECK_EQ(b.r(kCan + 4) & 1, 1);
        CHECK_EQ(int(b.r(kCan + 0x24)), int(k));
        b.w(kCan + 4, 0x01);
    }
    CHECK_EQ(b.r(kCan + 4) & 1, 0);
    CHECK_EQ(int(b.r(kCan + 0x24)), 4);
    b.w(kCan + 4, 0x01);  // nothing waits: nothing happens
    b.from_outside(0x200, 9);
    CHECK_EQ(int(b.r(kCan + 0x24)), 9);
}

TEST(the_second_filter_bank) {
    CanBench b;
    b.w(kCan + 0, 0x01);
    b.w(kCan + 0x0B, 0x10);  // four of 16 bits
    for (uint16_t k = 0; k < 4; k++) {
        b.w(uint16_t(kCan + 0x14 + k), 0x00);
        b.w(uint16_t(kCan + 0x1C + k), 0x00);
    }
    b.w(kCan + 0x1A, 0x01);  // filter 3: id 0x008
    b.w(kCan + 0x1B, 0x00);
    b.w(kCan + 0, 0x00);
    b.from_outside(0x009);
    CHECK_EQ(b.r(kCan + 4) & 1, 0);
    b.from_outside(0x008);
    CHECK_EQ(b.r(kCan + 4) & 1, 1);
    CHECK_EQ(int(b.r(kCan + 0x0B)), 0x13);
}

TEST(sleep_and_wake_up) {
    CanBench b;
    b.queue(1, 0x101, 0);
    b.w(kCan + 0, 0x06);
    CHECK(!b.soc.can->sleeping());  // it has something to send
    b.run_us(200);
    CHECK(b.soc.can->sleeping());
    b.from_outside(0x200);
    CHECK(!b.soc.can->sleeping());
    CHECK_EQ(int(b.r(kCan + 4)), 0x80);  // woken, and the frame lost
    b.from_outside(0x200);
    CHECK_EQ(int(b.r(kCan + 4)), 0x81);
}

TEST(listen_only_and_loop_back) {
    CanBench b;
    b.initialise(0x10);
    b.queue(1, 0x101, 0);
    b.run_us(200);
    CHECK(b.tester.got.empty());
    b.from_outside(0x200);
    CHECK_EQ(b.r(kCan + 4) & 1, 1);
    b.initialise(0x20);
    b.from_outside(0x200);
    CHECK_EQ(b.r(kCan + 4) & 1, 0);
    b.queue(1, 0x101, 0, 0x77);
    b.run_us(200);
    CHECK(b.tester.got.empty());
    CHECK_EQ(int(b.r(kCan + 0x24)), 0x77);
}

TEST(classic_frames_only) {
    CanBench b;
    CanFrame f;
    f.id = 1;
    f.isFD = true;
    f.len = 64;
    b.bus.send(b.tester, f, b.soc.m.now());
    CHECK_EQ(b.r(kCan + 4) & 1, 0);
}

TEST(initialisation_mode_forgets_what_was_queued) {
    CanBench b;
    b.queue(1, 0x101, 0);
    b.from_outside(0x200);
    b.w(kCan + 0, 0x01);
    CHECK_EQ(int(b.r(kCan + 6)), 7);
    CHECK_EQ(int(b.r(kCan + 4)), 0);
    b.w(kCan + 5, 0xFF);  // not writable here
    CHECK_EQ(int(b.r(kCan + 5)), 0);
    b.run_us(300);
    CHECK(b.tester.got.empty());
}
