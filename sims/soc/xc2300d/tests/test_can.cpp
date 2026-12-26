// MultiCAN: the bit rate and what a frame takes, transmission and arbitration, acceptance, overruns, and frames that make no
// sense.
#include <utility>
#include <vector>

#include "bench.h"

using namespace sim;
using namespace sim::xc2300d;
using common::CanFrame;

namespace {

constexpr uint64_t kBit = 64;  // cycles at 1 Mbit/s
constexpr uint32_t kNode0 = kCanBase + 0x200;
constexpr uint32_t object(unsigned n) {
    return kCanBase + 0x1000 + 0x20 * n;
}
constexpr unsigned kMsgval = 0x20, kRxen = 0x80, kTxrq = 0x100, kTxen = 0x600, kDir = 0x800, kNewdat = 8, kMsglst = 0x10;

struct Tester final : common::CanNode {
    std::vector<std::pair<CanFrame, uint64_t>> got;
    bool receive(const CanFrame& frame, const common::CanNode&, uint64_t now) override {
        got.emplace_back(frame, now);
        return true;
    }
};

CanFrame frame(uint32_t id, std::initializer_list<uint8_t> data, bool extended = false) {
    CanFrame f;
    f.id = id;
    f.isExtended = extended;
    f.len = uint8_t(data.size());
    std::copy(data.begin(), data.end(), f.data.begin());
    return f;
}

struct CanBench : Bench {
    common::CanBus bus;
    Tester tester;

    CanBench() {
        soc.can->attach_bus(0, bus);
        bus.attach(tester);
        w(kCanBase + 0x0C, 0x43FF);  // the module's clock undivided
        w(kNode0, 0x0041);           // CCE, INIT
        w(kNode0 + 0x10, 0x2307);    // 8 clocks a quantum, 1 + 4 + 3 quanta
    }
    void start() {
        w(kNode0, 0);
    }
    void allocate(unsigned n, unsigned list) {
        w(kCanBase + 0x1C6, list << 8 | n);
        w(kCanBase + 0x1C4, 2);
    }
    void identifier(unsigned n, uint32_t id, bool extended = false) {
        const uint32_t arbitration = (1u << 30) | (extended ? id | 1u << 29 : id << 18);
        w(object(n) + 0x18, arbitration & 0xFFFF);
        w(object(n) + 0x1A, arbitration >> 16);
    }
    void set(unsigned n, unsigned bits) {
        w(object(n) + 0x1E, bits);
    }
    void clear(unsigned n, unsigned bits) {
        w(object(n) + 0x1C, bits);
    }
    unsigned status(unsigned n) {
        return r(object(n) + 0x1C);
    }
};

}  // namespace

TEST(can_an_object_is_sent_when_asked) {
    CanBench b;
    b.allocate(3, 1);
    b.identifier(3, 0x123);
    b.w(object(3) + 2, 0x0200);     // two bytes
    b.w(object(3) + 0x10, 0xBBAA);
    b.set(3, kMsgval | kTxrq | kTxen | kDir);
    CHECK_EQ(b.soc.can->bit_rate(0), 0u);
    b.run(1000 * kBit);
    CHECK(b.tester.got.empty());  // still initialising
    b.start();
    CHECK_EQ(b.soc.can->bit_rate(0), 1'000'000u);
    const uint64_t from = b.now();
    b.run(1000 * kBit);
    CHECK_EQ(b.tester.got.size(), 1u);
    const auto& [f, at] = b.tester.got.at(0);
    CHECK_EQ(f.id, 0x123u);
    CHECK(f.len == 2 && f.data[0] == 0xAA && f.data[1] == 0xBB && !f.isExtended);
    // eleven bits of idle bus first; then 47 and the data, less the three behind the frame
    CHECK(at - from >= 71 * kBit && at - from <= 72 * kBit);
    CHECK((b.status(3) & kTxrq) == 0);
}

TEST(can_the_lower_identifier_wins_the_bus) {
    CanBench b;
    b.allocate(1, 1);
    b.identifier(1, 0x200);
    b.set(1, kMsgval | kTxen | kDir);
    b.allocate(2, 1);
    b.identifier(2, 0x100);
    b.set(2, kMsgval | kRxen);
    b.w(object(2) + 0x0C, 0);  // takes any identifier
    b.w(object(2) + 0x0E, 0);
    b.start();
    b.run(20 * kBit);
    b.bus.send(b.tester, frame(0x300, {}), b.now());  // on the wire at once
    b.bus.send(b.tester, frame(0x100, {}), b.now());
    b.set(1, kTxrq);
    b.run(50 * kBit);
    CHECK_EQ(b.soc.can->frames_received(0), 1u);
    CHECK(b.tester.got.empty());
    b.run(50 * kBit);
    CHECK_EQ(b.soc.can->frames_received(0), 2u);
    CHECK((b.status(2) & kMsglst) != 0);  // nobody read the first
    CHECK(b.tester.got.empty());
    b.run(50 * kBit);
    CHECK_EQ(b.tester.got.size(), 1u);
}

TEST(can_acceptance) {
    CanBench b;
    b.allocate(5, 1);
    b.identifier(5, 0x110);
    b.w(object(5) + 0x0C, 0xFFFF);
    b.w(object(5) + 0x0E, 0x3FFF & ~(1 << 2));  // MIDE; the identifier's bit 0 does not matter
    b.set(5, kMsgval | kRxen);
    b.start();
    const auto send = [&](const CanFrame& f) {
        const uint64_t before = b.soc.can->frames_received(0);
        b.bus.send(b.tester, f, b.now());
        b.run(200 * kBit);
        return b.soc.can->frames_received(0) != before;
    };
    CHECK(send(frame(0x110, {1, 2, 3, 4, 5, 6, 7, 8})));
    CHECK_EQ(b.r(object(5) + 0x10), 0x0201);
    CHECK_EQ(b.r(object(5) + 0x16), 0x0807);
    b.clear(5, kNewdat);
    CHECK(send(frame(0x111, {9})));
    CHECK_EQ(b.r(object(5) + 0x10), 0x0009);
    CHECK_EQ(b.r(object(5) + 0x16), 0);
    CHECK_EQ(b.r(object(5) + 2) >> 8, 1);
    CHECK((b.status(5) & kMsglst) == 0);
    CHECK(!send(frame(0x112, {})));
    CHECK(!send(frame(0x110u << 18, {}, true)));  // the same bits, extended
    CanFrame odd = frame(0x110, {1});
    odd.isFD = true;
    CHECK(!send(odd));
    odd.isFD = false;
    odd.isRTR = true;
    CHECK(!send(odd));
    odd.isRTR = false;
    odd.len = 15;  // a DLC past 8 is 8
    CHECK(send(odd));
    CHECK_EQ(b.r(object(5) + 2) >> 8, 8);
    b.clear(5, kMsgval);
    CHECK(!send(frame(0x110, {})));
    CHECK_EQ(b.soc.can->frames_missed(0), 5u);
}

TEST(can_a_received_frame_interrupts) {
    CanBench b;
    b.allocate(4, 1);
    b.identifier(4, 0x42);
    b.w(object(4) + 0x08, 4 << 8 | 0x03);  // message 4, line 3
    b.w(object(4) + 2, 0x0001);            // RXIE
    b.set(4, kMsgval | kRxen);
    b.w(kCanBase + 0x1C0, 0xFFFF);
    b.w(kCanBase + 0x1C2, 0xFFFF);
    b.start();
    CHECK_EQ(b.r(kCanBase + 0x180), 32);  // nothing pending
    b.bus.send(b.tester, frame(0x42, {}), b.now());
    b.run(100 * kBit);
    CHECK_EQ(b.r(kCanBase + 0x180), 4);
    CHECK((b.r(0xF146) & 0x80) != 0);  // CAN_3IC's request flag
}

TEST(can_a_panel_command_for_what_does_not_exist) {
    CanBench b;
    b.allocate(200, 1);
    b.allocate(1, 99);
    b.w(kCanBase + 0x1C4, 0x77);
    b.allocate(1, 1);
    CHECK_EQ(b.r(kCanBase + 0x104), 0x0101);  // node 0's list: object 1 is its first and last
}

TEST(can_a_snapshot_with_frames_on_the_way) {
    CanBench b;
    b.allocate(1, 1);
    b.identifier(1, 0x200);
    b.w(object(1) + 2, 0x0100);
    b.w(object(1) + 0x10, 0x005A);
    b.set(1, kMsgval | kTxen | kDir);
    b.allocate(2, 1);
    b.identifier(2, 0x100);
    b.set(2, kMsgval | kRxen);
    b.start();
    b.run(20 * kBit);
    b.bus.send(b.tester, frame(0x100, {1, 2}), b.now());
    b.bus.send(b.tester, frame(0x100, {3, 4}), b.now());
    b.set(1, kTxrq);
    b.run(10 * kBit);
    CHECK_EQ(b.soc.can->frames_received(0), 0u);

    const auto snapshot = b.soc.m.snapshot();
    uint64_t sent_at = 0;
    for (int pass = 0; pass < 2; pass++) {
        b.run(300 * kBit);
        CHECK_EQ(b.soc.can->frames_received(0), 2u);
        CHECK_EQ(b.r(object(2) + 0x10), 0x0403);
        CHECK_EQ(b.tester.got.size(), 1u);
        if (!b.tester.got.empty()) {
            CHECK_EQ(b.tester.got[0].first.data[0], 0x5A);
            CHECK(pass == 0 || b.tester.got[0].second == sent_at);
            sent_at = b.tester.got[0].second;
        }
        b.tester.got.clear();
        b.soc.m.restore(snapshot);
        CHECK_EQ(b.soc.can->frames_received(0), 0u);
    }
}
