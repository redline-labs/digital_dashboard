// The CAN controller: bit timing, transmission and arbitration, the acceptance filters, frame-buffer reception, and what
// it does with frames and register values that make no sense.
#include <utility>
#include <vector>

#include "bench.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::atmega32c1;
using common::CanFrame;

namespace {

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

constexpr uint8_t kTx = 0x40, kRx = 0x80, kRxBuffer = 0xC0;
constexpr uint64_t kBit = 8;  // cycles at 1 Mbit/s

struct CanBench : Bench {
    common::CanBus bus;
    Tester tester;

    CanBench() {
        soc.can->attach_bus(bus);
        bus.attach(tester);
        w(reg::CANBT1, 0x00);
        w(reg::CANBT2, 0x04);
        w(reg::CANBT3, 0x12);
        w(reg::CANGCON, 0x02);
        run(20 * kBit);
    }
    void page(uint8_t mob) {
        w(reg::CANPAGE, uint8_t(mob << 4));
    }
    void standard(uint16_t base, uint32_t id) {
        w(uint16_t(base + 3), uint8_t(id >> 3));
        w(uint16_t(base + 2), uint8_t(id << 5));
        w(uint16_t(base + 1), 0);
        w(base, 0);
    }
    void send(uint8_t mob, uint32_t id, std::initializer_list<uint8_t> data) {
        page(mob);
        w(reg::CANSTMOB, 0);
        standard(reg::CANIDT4, id);
        for (const uint8_t b : data) {
            w(reg::CANMSG, b);
        }
        w(reg::CANCDMOB, uint8_t(kTx | data.size()));
    }
    // Receives `id` where `mask` has ones; standard data frames only.
    void listen(uint8_t mob, uint32_t id, uint32_t mask, uint8_t mode = kRx) {
        page(mob);
        w(reg::CANSTMOB, 0);
        standard(reg::CANIDT4, id);
        standard(reg::CANIDM4, mask);
        w(reg::CANIDM4, 0x05);
        w(reg::CANCDMOB, uint8_t(mode | 8));
    }
    void from_bus(const CanFrame& f) {
        bus.send(tester, f, soc.m.now());
    }
};

}  // namespace

TEST(can_bit_rate_and_joining_the_bus) {
    Bench b;
    b.w(reg::CANBT2, 0x04);
    b.w(reg::CANBT3, 0x12);
    CHECK_EQ(b.soc.can->bit_rate(), 0u);
    b.w(reg::CANGCON, 0x02);
    CHECK_EQ(b.r(reg::CANGSTA) & 0x04, 0);
    b.run(12 * kBit);
    CHECK_EQ(b.r(reg::CANGSTA) & 0x04, 0x04);
    CHECK_EQ(b.soc.can->bit_rate(), 1'000'000u);

    // BRP 2, 16 time quanta: 250 kbit/s
    Bench slow;
    slow.w(reg::CANBT1, 0x02);
    slow.w(reg::CANBT2, 0x0C);
    slow.w(reg::CANBT3, 0x36);
    slow.w(reg::CANGCON, 0x02);
    slow.run(1000);
    CHECK_EQ(slow.soc.can->bit_rate(), 8'000'000u / (2 * (1 + 7 + 4 + 4)));
}

TEST(can_transmits_after_the_time_on_the_wire) {
    CanBench b;
    const uint64_t start = b.soc.m.now();
    b.send(3, 0x18A, {1, 2, 3});
    CHECK_EQ(b.r(reg::CANEN2), 0x08);
    CHECK_EQ(b.r(reg::CANGSTA) & 0x10, 0x10);
    b.run(2000);
    CHECK_EQ(b.tester.got.size(), 1u);
    CHECK_EQ(b.tester.got[0].first.id, 0x18Au);
    CHECK_EQ(b.tester.got[0].first.len, 3);
    CHECK_EQ(b.tester.got[0].first.data[2], 3);
    CHECK_EQ(b.tester.got[0].second, start + (44 + 24) * kBit);
    CHECK_EQ(b.r(reg::CANEN2), 0);
    CHECK_EQ(b.r(reg::CANSTMOB), 0x40);
    CHECK_EQ(b.r(reg::CANCDMOB), kTx | 3);
    b.w(reg::CANSTMOB, 0xFF);  // ones leave the flags alone
    CHECK_EQ(b.r(reg::CANSTMOB), 0x40);
    b.w(reg::CANSTMOB, 0x00);
    CHECK_EQ(b.r(reg::CANSTMOB), 0);
}

TEST(can_extended_identifier_survives_the_registers) {
    CanBench b;
    const uint32_t id = 0x1234'5678 & 0x1FFF'FFFF;
    b.page(0);
    b.w(reg::CANIDT1, uint8_t(id >> 21));
    b.w(uint16_t(reg::CANIDT1 - 1), uint8_t(id >> 13));
    b.w(uint16_t(reg::CANIDT1 - 2), uint8_t(id >> 5));
    b.w(reg::CANIDT4, uint8_t(id << 3));
    b.w(reg::CANCDMOB, kTx | 0x10);
    b.run(2000);
    CHECK_EQ(b.tester.got.size(), 1u);
    CHECK(b.tester.got[0].first.isExtended);
    CHECK_EQ(b.tester.got[0].first.id, id);

    // and back in: accept anything
    b.page(1);
    b.w(reg::CANCDMOB, kRx);
    b.from_bus(frame(id, {9}, true));
    b.run(2000);
    b.page(1);
    CHECK_EQ(b.r(reg::CANIDT1), uint8_t(id >> 21));
    CHECK_EQ(b.r(reg::CANIDT4), uint8_t(id << 3));
    CHECK_EQ(b.r(reg::CANCDMOB), kRx | 0x10 | 1);
}

TEST(can_lowest_mob_first_and_arbitration_with_the_bus) {
    CanBench b;
    b.send(5, 0x700, {});  // on the wire at once
    b.send(4, 0x100, {});
    b.send(2, 0x300, {});
    b.listen(0, 0, 0);
    b.from_bus(frame(0x200, {}));
    b.run(4000);
    // MOb 2 goes before MOb 4 though its identifier is higher, and loses to the bus's 0x200
    CHECK_EQ(b.tester.got.size(), 3u);
    CHECK_EQ(b.tester.got[0].first.id, 0x700u);
    CHECK_EQ(b.tester.got[1].first.id, 0x300u);
    CHECK_EQ(b.tester.got[2].first.id, 0x100u);
    CHECK_EQ(b.tester.got[1].second - b.tester.got[0].second, 2 * 47 * kBit);
    CHECK_EQ(b.soc.can->frames_received(), 1u);
}

TEST(can_acceptance_filter) {
    CanBench b;
    b.listen(1, 0x20A, 0x7FF);
    b.listen(2, 0x300, 0x700);
    for (const uint32_t id : {0x20Bu, 0x20Au, 0x355u, 0x20Au}) {
        b.from_bus(frame(id, {uint8_t(id)}));
    }
    CanFrame remote = frame(0x20A, {});
    remote.isRTR = true;
    b.from_bus(remote);
    b.from_bus(frame(0x20A << 18, {1}, true));
    b.run(8000);
    CHECK_EQ(b.soc.can->frames_received(), 2u);
    CHECK_EQ(b.soc.can->frames_missed(), 4u);  // a used MOb is off until it is set up again
    b.page(1);
    CHECK_EQ(b.r(reg::CANSTMOB), 0x80 | 0x20);  // one byte where eight were expected
    CHECK_EQ(b.r(reg::CANCDMOB), kRx | 1);
    CHECK_EQ(b.r(reg::CANMSG), 0x0A);
    b.page(2);
    CHECK_EQ(b.r(reg::CANIDT1), 0x355 >> 3);
    CHECK_EQ(b.r(reg::CANEN2), 0);
}

TEST(can_frame_buffer_reception) {
    CanBench b;
    for (uint8_t mob = 0; mob < 3; mob++) {
        b.listen(mob, 0, 0, kRxBuffer);
    }
    b.w(reg::CANIE2, 0x07);
    b.w(reg::CANGIE, 0x80 | 0x04);  // the buffer's interrupt, not each frame's
    b.from_bus(frame(1, {1}));
    b.from_bus(frame(2, {2}));
    b.run(1500);
    CHECK_EQ(b.r(reg::CANGIT), 0);
    b.from_bus(frame(3, {3}));
    b.run(1000);
    CHECK_EQ(b.r(reg::CANGIT), 0x80 | 0x10);
    for (uint8_t mob = 0; mob < 3; mob++) {
        b.page(mob);
        CHECK_EQ(b.r(reg::CANMSG), mob + 1);
    }
    // the flag stays until all three are set up again
    b.w(reg::CANGIT, 0x10);
    CHECK_EQ(b.r(reg::CANGIT) & 0x10, 0x10);
    for (uint8_t mob = 0; mob < 3; mob++) {
        b.listen(mob, 0, 0, kRxBuffer);
    }
    b.w(reg::CANGIT, 0x10);
    CHECK_EQ(b.r(reg::CANGIT), 0);
}

TEST(can_interrupt_flags_and_the_highest_priority_mob) {
    CanBench b;
    b.w(reg::CANIE2, 0x0A);
    b.w(reg::CANGIE, 0x80 | 0x20 | 0x10);
    CHECK_EQ(b.r(reg::CANHPMOB), 0xF0);
    b.listen(1, 0x10, 0x7FF);
    b.send(3, 0x20, {});
    b.run(1000);
    CHECK_EQ(b.r(reg::CANHPMOB), 0x30);
    b.from_bus(frame(0x10, {}));
    b.run(1000);
    CHECK_EQ(b.r(reg::CANSIT2), 0x0A);
    CHECK_EQ(b.r(reg::CANHPMOB), 0x10);
    CHECK_EQ(b.r(reg::CANGIT), 0x80);
    CHECK((b.soc.m.core().irq_lines >> vector::kCan) & 1);
    b.w(reg::CANGIT, 0x80);  // read-only
    CHECK_EQ(b.r(reg::CANGIT), 0x80);
    for (const uint8_t mob : {uint8_t{1}, uint8_t{3}}) {
        b.page(mob);
        b.w(reg::CANSTMOB, 0);
    }
    CHECK_EQ(b.r(reg::CANGIT), 0);
    CHECK(!((b.soc.m.core().irq_lines >> vector::kCan) & 1));
}

TEST(can_data_pointer_counts_and_wraps) {
    CanBench b;
    b.page(4);
    for (uint8_t k = 0; k < 10; k++) {
        b.w(reg::CANMSG, k);
    }
    CHECK_EQ(b.r(reg::CANPAGE), 0x42);
    b.w(reg::CANPAGE, 0x40 | 0x08);  // no auto-increment
    CHECK_EQ(b.r(reg::CANMSG), 8);
    CHECK_EQ(b.r(reg::CANMSG), 8);
    CHECK_EQ(b.soc.m.peek(reg::CANMSG), 8);
}

TEST(can_values_that_make_no_sense) {
    CanBench b;
    // a DLC of 15 is eight bytes
    b.page(0);
    b.w(reg::CANIDT1, 0x01);
    b.w(reg::CANCDMOB, kTx | 0x0F);
    b.run(2000);
    CHECK_EQ(b.tester.got.size(), 1u);
    CHECK_EQ(b.tester.got[0].first.len, 8);
    // MOb 15 is not there: nothing outside the six is touched
    b.w(reg::CANPAGE, 0xF0);
    b.w(reg::CANMSG, 0x55);
    b.w(reg::CANCDMOB, kTx);
    CHECK_EQ(b.r(reg::CANEN2), 0);
    CHECK_EQ(b.r(reg::CANMSG), 0);
    b.page(5);
    CHECK_EQ(b.r(reg::CANCDMOB), 0);
    // an FD frame, and one that claims more than eight bytes
    b.listen(1, 0, 0);
    CanFrame fd = frame(5, {1});
    fd.isFD = true;
    fd.len = 64;
    b.from_bus(fd);
    CanFrame lies = frame(6, {1, 2});
    lies.len = 200;
    b.from_bus(lies);
    b.run(3000);
    CHECK_EQ(b.soc.can->frames_missed(), 1u);
    b.page(1);
    CHECK_EQ(b.r(reg::CANCDMOB) & 0x0F, 8);
}

TEST(can_off_the_bus_misses_frames_and_finishes_its_own) {
    CanBench b;
    b.send(0, 0x55, {1, 2});
    b.run(100);
    b.w(reg::CANGCON, 0x00);
    CHECK_EQ(b.r(reg::CANGSTA) & 0x14, 0x14);
    b.run(2000);
    CHECK_EQ(b.r(reg::CANGSTA) & 0x14, 0);
    CHECK_EQ(b.tester.got.size(), 1u);
    b.listen(1, 0, 0);
    b.from_bus(frame(1, {}));
    b.run(2000);
    CHECK_EQ(b.soc.can->frames_received(), 0u);
    CHECK_EQ(b.soc.can->frames_missed(), 1u);
    b.w(reg::CANGCON, 0x01);
    CHECK_EQ(b.r(reg::CANEN2), 0);
}

TEST(can_abort_takes_back_what_is_not_on_the_wire) {
    CanBench b;
    b.send(1, 0x11, {});
    b.send(2, 0x22, {});
    b.w(reg::CANGCON, 0x82);
    b.w(reg::CANGCON, 0x02);
    b.run(3000);
    CHECK_EQ(b.tester.got.size(), 1u);
    CHECK_EQ(b.tester.got[0].first.id, 0x11u);
}

TEST(can_timer_counts_and_overruns) {
    CanBench b;
    b.w(reg::CANGIE, 0x01);
    const auto timer = [&b] {
        const uint8_t low = b.r(reg::CANTIML);
        return low | (b.r(reg::CANTIMH) << 8);
    };
    const int before = timer();
    b.run(8 * 5000);
    CHECK_EQ(timer() - before, 5000);
    CHECK_EQ(b.r(reg::CANGIT) & 0x20, 0);
    b.run(8 * 0x10000);
    CHECK_EQ(b.r(reg::CANGIT) & 0x20, 0x20);
    CHECK((b.soc.m.core().irq_lines >> vector::kCanTimerOverrun) & 1);
    b.w(reg::CANGIT, 0x20);
    CHECK(!((b.soc.m.core().irq_lines >> vector::kCanTimerOverrun) & 1));
}

TEST(can_snapshot_in_the_middle_of_a_frame) {
    CanBench b;
    b.listen(0, 0, 0);
    b.send(3, 0x18A, {7});
    b.from_bus(frame(0x20A, {5}));
    b.run(100);
    const auto snapshot = b.soc.m.snapshot();
    b.run(3000);
    const auto first = b.tester.got;
    b.tester.got.clear();
    b.page(5);
    const unsigned tag = b.r(reg::CANIDT1);
    b.w(reg::CANIDT1, uint8_t(~tag));
    b.soc.m.restore(snapshot);
    b.page(5);
    CHECK_EQ(b.r(reg::CANIDT1), tag);
    b.run(3000);
    CHECK_EQ(first.size(), 1u);
    CHECK_EQ(b.tester.got.size(), 1u);
    CHECK_EQ(b.tester.got[0].second, first[0].second);
    b.page(0);
    CHECK_EQ(b.r(reg::CANMSG), 5);
}
