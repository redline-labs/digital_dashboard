// The K-line: the level both ends see, the edges a receiver looks for, and the wire's faults.
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "common/kline.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::common;

// The level is the wired-AND of both parties' characters, a receiver's edges are the falls of the line and not of one
// party under the other, and listeners run in the order they were added.
TEST(kline_wired_and) {
    KLine line;
    std::vector<int> told;
    line.listen([&] { told.push_back(1); });
    line.listen([&] { told.push_back(2); });
    const uint32_t bit = 100;
    CHECK_EQ(line.level(0), 1);
    CHECK_EQ(line.next_fall(0), kNever);
    line.drive(Party::Ecu, LineFrame::uart_character(1000, bit, 0x55, 8));
    line.drive(Party::Tester, LineFrame::uart_character(1050, bit, 0xFF, 8));
    CHECK_EQ(told.size(), size_t(4));
    CHECK_EQ(told[0], 1);
    CHECK_EQ(told[1], 2);
    CHECK_EQ(told[2], 1);
    CHECK_EQ(told[3], 2);
    CHECK_EQ(line.level(1050), 0);  // the ECU's start bit
    CHECK_EQ(line.level(1150), 1);  // data bit 0 of both: 1
    CHECK_EQ(line.level(1250), 0);  // data bit 1 of 0x55 is 0; the tester's 1 does not lift it
    CHECK(line.busy(Party::Ecu, 1500));
    CHECK(!line.busy(Party::Tester, 1000));
    CHECK_EQ(line.next_fall(0), uint64_t(1000));
    CHECK_EQ(line.next_fall(1001), uint64_t(1200));  // the tester's start bit at 1050 falls under the ECU's low
    line.tap = [](int seen, Party receiver, uint64_t) { return receiver == Party::Tester ? 1 : seen; };
    CHECK_EQ(line.level(1250, Party::Tester), 1);
    CHECK_EQ(line.level(1250, Party::Ecu), 0);
}

// What each fault does to each end, and where a receiver finds the edge.
TEST(faults_of_the_wire) {
    const uint32_t bit = 100;
    KLine line;
    line.inject(LineFault::window(LineFaultKind::ShortToGround, 5000, 6000));
    CHECK_EQ(line.level(4999), 1);
    CHECK_EQ(line.level(5000), 0);
    CHECK_EQ(line.level(5000, Party::Tester), 0);
    CHECK_EQ(line.level(6000), 1);
    CHECK_EQ(line.next_fall(0), uint64_t(5000));

    KLine high;
    high.inject(LineFault::window(LineFaultKind::ShortToBattery, 900, 1050));
    high.drive(Party::Ecu, LineFrame::uart_character(1000, bit, 0x00, 8));
    CHECK_EQ(high.level(1000), 1);
    CHECK_EQ(high.next_fall(0), uint64_t(1050));  // the start bit shows once the short is gone

    KLine open;
    open.inject(LineFault::window(LineFaultKind::ReceiveOpen, 900, 2100));
    open.drive(Party::Ecu, LineFrame::uart_character(1000, bit, 0x00, 8));
    CHECK_EQ(open.level(1000, Party::Ecu), 1);
    CHECK_EQ(open.level(1000, Party::Tester), 0);
}

// An anchored fault waits for the party's nth character: from its start for the ECU's, from its end for the tester's.
TEST(a_fault_anchored_to_a_character) {
    const uint32_t bit = 100;
    for (const Party party : {Party::Ecu, Party::Tester}) {
        KLine line;
        line.inject(LineFault::after_character(LineFaultKind::ShortToGround, party, 2, 500, 30, 40));
        line.drive(party, LineFrame::uart_character(100, bit, 0xFF, 8));   // before `from`
        line.drive(party, LineFrame::uart_character(2000, bit, 0xFF, 8));  // the first
        CHECK_EQ(line.faults()[0].t0, kNever);
        line.drive(party, LineFrame::uart_character(4000, bit, 0xFF, 8));
        const uint64_t begin = party == Party::Ecu ? 4030 : 5030;
        CHECK_EQ(line.faults()[0].t0, begin);
        CHECK_EQ(line.faults()[0].t1, begin + 40);
    }
}

// A receiver that looks behind what the line has dropped would miss a character: it is told.
TEST(a_receiver_too_far_behind_is_told) {
    KLine line;
    for (uint64_t k = 0; k < 70; k++) {
        line.drive(Party::Tester, LineFrame::uart_character(1000 * (k + 1), 100, 0x55, 8));
    }
    bool told = false;
    try {
        (void)line.next_fall(0);
    } catch (const std::logic_error&) {
        told = true;
    }
    CHECK(told);
    CHECK_EQ(line.next_fall(60'000), uint64_t(60'000));
}

// The characters, the noise and the framing error a receiver makes of the line, and the same after a snapshot.
TEST(a_receiver_samples_the_characters) {
    const uint32_t bit = 160;
    KLine line;
    line.inject(LineFault::window(LineFaultKind::ShortToGround, 5000 + 9 * bit, 5000 + 10 * bit));
    UartRx receiver;
    receiver.enabled = true;
    line.drive(Party::Tester, LineFrame::uart_character(1000, bit, 0xA6, 8));
    line.drive(Party::Tester, LineFrame::uart_character(5000, bit, 0x31, 8));
    receiver.plan(line, 0, bit, 10);
    CHECK_EQ(receiver.start, uint64_t(1000));
    CHECK_EQ(receiver.completion(), uint64_t(1000 + 9 * bit + 90));

    std::vector<uint8_t> saved;
    line.save(saved);
    KLine copy;
    copy.inject(LineFault::window(LineFaultKind::ShortToGround, 0, 0));
    const uint8_t* in = saved.data();
    copy.load(in);
    CHECK(in == saved.data() + saved.size());

    for (const KLine* wire : {&line, &copy}) {
        UartRx r = receiver;
        const UartRx::Char first = r.take(*wire);
        CHECK(first.valid && !first.fe && !first.nf);
        CHECK_EQ(first.data, uint16_t(0xA6));
        r.plan(*wire, r.hunt_from, bit, 10);
        const UartRx::Char second = r.take(*wire);
        CHECK(second.valid && second.fe);  // its stop bit is held low
        CHECK_EQ(second.data, uint16_t(0x31));
    }
}
