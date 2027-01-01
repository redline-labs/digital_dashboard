// The SCI on its K-line: characters and their echo, the flags and how they clear, breaks, loop modes, and the sleeping
// receiver. Times are in bits from the machine's start; what follows TE is the preamble.
#include <cstdint>
#include <memory>
#include <vector>

#include "common/kline.h"
#include "sc560002/map.h"
#include "sc560002/sci.h"
#include "serial_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::sc560002::test;
using common::KLine;
using common::LineFault;
using common::LineFaultKind;
using common::LineFrame;
using common::Party;
using common::UartRx;

namespace {

constexpr uint32_t kBaudHigh = map::kSci + 0;
constexpr uint32_t kBaudLow = map::kSci + 1;
constexpr uint32_t kControl1 = map::kSci + 2;
constexpr uint32_t kControl2 = map::kSci + 3;
constexpr uint32_t kStatus1 = map::kSci + 4;
constexpr uint32_t kStatus2 = map::kSci + 5;
constexpr uint32_t kDataHigh = map::kSci + 6;
constexpr uint32_t kDataLow = map::kSci + 7;
constexpr uint32_t kPort = map::kSci + 9;
constexpr uint32_t kStoredByte = map::kSci + 0xA;

// SCICR2
constexpr uint8_t kRie = 0x20;
constexpr uint8_t kTe = 0x08;
constexpr uint8_t kRe = 0x04;
constexpr uint8_t kRwu = 0x02;
constexpr uint8_t kSbk = 0x01;
// SCISR1
constexpr uint8_t kTdre = 0x80;
constexpr uint8_t kTc = 0x40;
constexpr uint8_t kRdrf = 0x20;
constexpr uint8_t kIdle = 0x10;
constexpr uint8_t kOr = 0x08;
constexpr uint8_t kNf = 0x04;
constexpr uint8_t kFe = 0x02;
constexpr uint8_t kPf = 0x01;

constexpr uint32_t kDivisor = 521;  // 9597 baud at 80 MHz

struct SciBench : BareMachine {
    Requests irqs;
    std::shared_ptr<KLine> line = std::make_shared<KLine>();
    std::shared_ptr<Sci> sci = std::make_shared<Sci>(line);
    uint32_t bit = 0;

    SciBench() {
        sci->connect_irq(irqs);
        m.add(sci, Sci::placement(map::kSci));
        write(kBaudHigh, kDivisor >> 8);
        write(kBaudLow, kDivisor & 0xFF);
        bit = sci->bit_ticks();
    }

    uint8_t read(uint32_t address) {
        return uint8_t(m.mem.read(address, 1));
    }
    void write(uint32_t address, uint8_t value) {
        m.mem.write(address, 1, value);
    }
    uint8_t status() {
        return read(kStatus1);
    }
    uint8_t data() {
        return read(kDataLow);
    }
    void send(uint8_t value) {
        status();
        write(kDataLow, value);
    }
    void tester_sends(uint16_t value, double at, int data_bits = 8) {
        line->drive(Party::Tester, LineFrame::uart_character(uint64_t(at * bit), bit, value, data_bits));
    }
    void run_to(double bits) {
        sci->sync(uint64_t(bits * bit));
    }
    // in the middle of the bit from `bits` on
    int level(uint64_t bits, Party receiver = Party::Ecu) const {
        return line->level(bits * bit + bit / 2, receiver);
    }
    bool requests() const {
        return irqs.raised.contains(Sci::kSource);
    }
};

}  // namespace

// ---------------------------------------------------------------------- characters

TEST(sci_bit_time_follows_the_core_clock) {
    SciBench b;
    CHECK_EQ(b.sci->bit_ticks(), 16u * kDivisor * 3);
    b.m.set_core_clock(24'000'000);
    CHECK_EQ(b.sci->bit_ticks(), 16u * kDivisor * 10);
}

// TE sends an idle character first. The echo of a character comes at its stop bit, and raises source 18.
TEST(sci_sends_and_hears_its_echo) {
    SciBench b;
    b.write(kControl2, kRie | kTe | kRe);
    CHECK_EQ(b.status(), kTdre);
    b.run_to(9.9);
    CHECK_EQ(b.status(), kTdre);
    b.run_to(10);
    CHECK_EQ(b.status(), kTdre | kTc);
    b.send(0x5A);
    CHECK_EQ(b.level(10), 0);
    CHECK_EQ(b.level(11), 0);
    CHECK_EQ(b.level(12), 1);
    CHECK(!b.requests());
    b.run_to(19.5);
    CHECK_EQ(b.status() & kRdrf, 0);
    b.run_to(19.57);  // 9/16 into the stop bit
    CHECK(b.requests());
    CHECK_EQ(b.status() & 0x2F, kRdrf);
    CHECK_EQ(b.data(), 0x5A);
    CHECK(!b.requests());
    b.run_to(21);
    CHECK_EQ(b.status() & (kTdre | kTc), kTdre | kTc);
    CHECK_EQ(b.sci->tx_chars, 1u);
    CHECK_EQ(b.sci->rx_chars, 1u);
    CHECK_EQ(b.sci->rx_errors, 0u);
}

// A second character waits in the data register, and follows the first without a gap.
TEST(sci_queues_one_character) {
    SciBench b;
    b.write(kControl2, kTe);
    b.run_to(11);
    b.send(0x00);
    CHECK_EQ(b.status() & kTdre, kTdre);
    b.write(kDataLow, 0x01);
    CHECK_EQ(b.status() & kTdre, 0);
    b.run_to(21);
    CHECK_EQ(b.status() & (kTdre | kTc), kTdre);
    CHECK_EQ(b.level(20), 1);  // the first one's stop bit
    CHECK_EQ(b.level(21), 0);
    CHECK_EQ(b.level(22), 1);
}

// A character that has not started yet is taken at the bit time of the new clock; one that has keeps the old.
TEST(sci_core_clock_changes_around_a_character) {
    for (const bool started : {false, true}) {
        SciBench b;
        b.write(kControl2, kRe);
        b.tester_sends(0x5A, 2);
        b.run_to(started ? 3 : 1);
        b.m.set_core_clock(40'000'000);
        const uint64_t bit = started ? b.bit : 2 * uint64_t(b.bit);
        CHECK_EQ(b.sci->next_event(), 2 * uint64_t(b.bit) + 9 * bit + 9 * bit / 16);
    }
}

// The line forgets characters a quarter of a second old.
TEST(sci_line_history) {
    SciBench b;
    b.tester_sends(0x55, 1);
    const auto snapshot_size = [&] {
        std::vector<uint8_t> out;
        b.line->save(out);
        return out.size();
    };
    const uint64_t end = 11 * uint64_t(b.bit);
    const size_t with_it = snapshot_size();
    b.sci->sync(end + b.m.hz() / 4);
    CHECK_EQ(snapshot_size(), with_it);
    b.sci->sync(end + b.m.hz() / 4 + 1);
    CHECK_EQ(snapshot_size(), with_it - sizeof(LineFrame));
}

// The other end's character, and two that are not read in time: the first is kept.
TEST(sci_receives_and_overruns) {
    SciBench b;
    b.write(kControl2, kRie | kRe);
    b.tester_sends(0xC3, 1);
    b.run_to(11);
    CHECK_EQ(b.status() & 0x2F, kRdrf);
    CHECK_EQ(b.data(), 0xC3);
    b.tester_sends(0x11, 13);
    b.tester_sends(0x12, 24);
    b.run_to(35);
    CHECK_EQ(b.status() & (kRdrf | kOr), kRdrf | kOr);
    CHECK_EQ(b.data(), 0x11);
    CHECK_EQ(b.status() & (kRdrf | kOr), 0);
    CHECK_EQ(b.sci->rx_errors, 1u);
}

// What the last status read did not show stays: an overrun after it, which goes on to request, and a character after
// the data read.
TEST(sci_flags_clear_only_once_they_are_seen) {
    SciBench b;
    b.write(kControl2, kRie | kRe);
    b.tester_sends(0x11, 1);
    b.tester_sends(0x12, 12);
    b.run_to(11);
    CHECK_EQ(b.status() & (kRdrf | kOr), kRdrf);
    b.run_to(23);
    b.data();
    CHECK(b.requests());
    CHECK_EQ(b.status() & (kRdrf | kOr), kOr);
    b.data();
    CHECK(!b.requests());
    b.tester_sends(0x13, 25);
    b.run_to(36);
    CHECK_EQ(b.data(), 0x13);  // the status read before it came did not show it
    CHECK_EQ(b.status() & kRdrf, kRdrf);
    b.data();
    b.tester_sends(0x14, 38);
    b.run_to(49);
    CHECK_EQ(b.data(), 0x14);
    CHECK_EQ(b.status() & kRdrf, kRdrf);
}

// The same for TDRE: a second write after one read of the status is not taken.
TEST(sci_data_write_needs_its_own_status_read) {
    SciBench b;
    b.write(kControl2, kTe);
    b.run_to(11);
    b.send(0x01);
    b.write(kDataLow, 0x02);
    CHECK_EQ(b.status() & kTdre, kTdre);
    b.run_to(40);
    CHECK_EQ(b.sci->tx_chars, 1u);
}

// Half the rate: 0x00 is low for 18 of the receiver's bits, over its stop bit.
TEST(sci_framing_error_from_a_wrong_rate) {
    SciBench b;
    b.write(kControl2, kRe);
    b.line->drive(Party::Tester, LineFrame::uart_character(2 * uint64_t(b.bit), 2 * b.bit, 0x00, 8));
    b.run_to(15);
    CHECK_EQ(b.status() & (kRdrf | kFe), kRdrf | kFe);
    CHECK_EQ(b.data(), 0);
}

// FE clears with RDRF, by the status read and then the data.
TEST(sci_framing_error_clears) {
    SciBench b;
    b.write(kControl2, kRe);
    LineFrame broken = LineFrame::uart_character(b.bit, b.bit, 0x41, 8);
    broken.pattern = uint16_t(broken.pattern & 0x1FF);  // the stop bit low
    b.line->drive(Party::Tester, broken);
    b.run_to(10.7);
    CHECK_EQ(b.data(), 0x41);  // the status not read: nothing is cleared
    CHECK_EQ(b.status() & (kRdrf | kFe), kRdrf | kFe);
    b.data();
    b.tester_sends(0x42, 13);
    b.run_to(24);
    CHECK_EQ(b.status() & (kRdrf | kFe), kRdrf);
    CHECK_EQ(b.data(), 0x42);
}

// A bit that changes at its middle is noise: the majority counts.
TEST(sci_noise) {
    SciBench b;
    b.write(kControl2, kRe);
    b.tester_sends(0xFF, 1);
    const uint64_t cell = 4 * uint64_t(b.bit);
    b.line->inject(LineFault::window(LineFaultKind::ShortToGround, cell + b.bit * 15 / 32, cell + b.bit * 17 / 32));
    b.run_to(11);
    CHECK_EQ(b.status() & 0x2F, kRdrf | kNf);
    CHECK_EQ(b.data(), 0xFF);
    CHECK_EQ(b.status() & 0x2F, 0);
}

// The parity takes the place of the last data bit, out and in.
TEST(sci_parity) {
    for (const bool odd : {false, true}) {
        SciBench b;
        b.write(kControl1, odd ? 0x03 : 0x02);
        b.write(kControl2, kTe | kRe);
        b.run_to(11);
        b.send(0x83);  // two ones, and a bit 7 that is not sent
        CHECK_EQ(b.level(11 + 8), odd ? 1 : 0);
        b.run_to(22);
        CHECK_EQ(b.status() & (kRdrf | kPf), kRdrf);
        CHECK_EQ(b.data(), odd ? 0x83 : 0x03);
        b.tester_sends(odd ? 0x03 : 0x83, 24);
        b.run_to(35);
        CHECK_EQ(b.status() & (kRdrf | kPf), kRdrf | kPf);
        b.data();
        CHECK_EQ(b.status() & (kRdrf | kPf), 0);
    }
}

// Nine data bits: the ninth is T8 on its way out and R8 on its way in.
TEST(sci_nine_bit_characters) {
    SciBench b;
    b.write(kControl1, 0x10);
    CHECK_EQ(b.sci->frame_bits(), 11);
    b.write(kControl2, kTe | kRe);
    b.run_to(12);
    b.write(kDataHigh, 0xFF);
    CHECK_EQ(b.read(kDataHigh), 0x40);
    b.send(0x01);
    CHECK_EQ(b.level(12 + 2), 0);
    CHECK_EQ(b.level(12 + 9), 1);
    b.run_to(24);
    CHECK_EQ(b.status() & 0x2F, kRdrf);
    CHECK_EQ(b.read(kDataHigh), 0xC0);
    CHECK_EQ(b.data(), 0x01);
    b.write(kDataHigh, 0);
    b.tester_sends(0x0FE, 26, 9);
    b.run_to(38);
    CHECK_EQ(b.read(kDataHigh), 0x00);
    CHECK_EQ(b.data(), 0xFE);
}

// ---------------------------------------------------------------------- flags, interrupts

// With the transmitter off too, reading the status and writing the data clears TDRE and TC.
TEST(sci_data_write_with_transmitter_off_clears_tc) {
    SciBench b;
    b.write(kDataLow, 0x55);  // the status not read
    CHECK_EQ(b.status() & (kTdre | kTc), kTdre | kTc);
    b.write(kDataLow, 0x55);
    CHECK_EQ(b.status() & (kTdre | kTc), 0);
}

// TC stays clear while something is shifted out, the preamble too, and a write then does not clear it early.
TEST(sci_tc_while_shifting) {
    SciBench b;
    b.write(kControl2, kTe);
    CHECK_EQ(b.status() & kTc, 0);
    b.run_to(11);
    CHECK_EQ(b.status() & kTc, kTc);
    b.write(kControl2, 0);
    b.write(kControl2, kTe);  // the preamble again
    CHECK_EQ(b.status() & kTc, 0);
}

// TIE, TCIE and ILIE raise nothing, and each says so.
TEST(sci_interrupt_enables_without_a_known_source_raise_nothing) {
    LogCapture log;
    SciBench b;
    b.write(kControl2, 0xD0 | kTe | kRe);
    b.tester_sends(0x33, 12);
    b.run_to(40);
    CHECK_EQ(b.status() & 0xD0, kTdre | kTc | kIdle);
    CHECK(!b.requests());
    CHECK(log.contains("bit 7 set"));
    CHECK(log.contains("bit 6 set"));
    CHECK(log.contains("bit 4 set"));
    CHECK(!log.contains("bit 5 set"));
    b.write(kControl2, kRie | kTe | kRe);
    CHECK(b.requests());  // the character that is still there
}

// ---------------------------------------------------------------------- the wire's faults

// Held high the SCI does not hear itself; held low it receives a break.
TEST(sci_kline_faults) {
    SciBench b;
    const uint64_t bit = b.bit;
    b.line->inject(LineFault::window(LineFaultKind::ShortToBattery, 20 * bit, 40 * bit));
    b.line->inject(LineFault::window(LineFaultKind::ShortToGround, 60 * bit, 90 * bit));
    b.write(kControl2, kRie | kTe | kRe);
    b.run_to(21);
    b.send(0x00);
    CHECK_EQ(b.level(21), 1);
    b.run_to(35);
    CHECK_EQ(b.status() & (kRdrf | kFe), 0);
    CHECK(!b.requests());
    b.run_to(41);
    b.send(0x00);
    b.run_to(55);
    CHECK_EQ(b.status() & (kRdrf | kFe), kRdrf);
    b.data();
    b.run_to(72);
    CHECK_EQ(b.status() & (kRdrf | kFe), kRdrf | kFe);
    CHECK_EQ(b.data(), 0x00);
}

// A receive path open from the second character on: no echo of that one, while the tester hears it. Which character
// has been met is in a snapshot.
TEST(sci_echo_lost_on_an_open_receive_path) {
    SciBench b;
    b.line->inject(
        LineFault::after_character(LineFaultKind::ReceiveOpen, Party::Ecu, 2, 0, 0, 12 * uint64_t(b.bit)));
    b.write(kControl2, kRie | kTe | kRe);
    const auto echoed = [&](uint64_t at, uint8_t value) {
        b.run_to(double(at));
        b.send(value);
        b.run_to(double(at + 13));
        const bool got = (b.status() & kRdrf) != 0;
        b.data();
        return got;
    };
    CHECK(echoed(12, 0x55));
    CHECK(!echoed(30, 0x00));
    CHECK_EQ(b.line->faults()[0].t0, 30 * uint64_t(b.bit));
    CHECK_EQ(b.level(30, Party::Tester), 0);
    CHECK_EQ(b.level(30, Party::Ecu), 1);
    std::vector<uint8_t> snapshot;
    b.sci->save(snapshot);
    CHECK(echoed(50, 0x33));
    const uint8_t* in = snapshot.data();
    b.sci->load(in);
    CHECK_EQ(in - snapshot.data(), ptrdiff_t(snapshot.size()));
    CHECK_EQ(b.line->faults()[0].seen, 2);
}

// ---------------------------------------------------------------------- loop modes, breaks

// A new input is listened to from then on: not to the rest of a character that is on its way there.
TEST(sci_leaving_a_loop_mode_in_the_middle_of_a_character) {
    SciBench b;
    b.write(kControl1, 0x80);
    b.write(kControl2, kRe);
    b.tester_sends(0x00, 1);
    b.tester_sends(0x44, 12);
    b.run_to(5);
    b.write(kControl1, 0x00);
    b.run_to(11.5);
    CHECK_EQ(b.status() & kRdrf, 0);
    b.run_to(22);
    CHECK_EQ(b.data(), 0x44);
}

// In both loop modes the receiver hears the transmitter and not the line, which is driven as ever.
TEST(sci_loop_modes) {
    for (const uint8_t mode : {uint8_t{0x80}, uint8_t{0xA0}}) {
        LogCapture log;
        SciBench b;
        b.write(kControl1, mode);
        CHECK(log.contains(mode == 0x80 ? "error sci: loop mode" : "error sci: single-wire mode"));
        b.write(kControl2, kTe | kRe);
        b.run_to(11);
        b.send(0x5A);
        CHECK_EQ(b.level(11), 0);
        b.tester_sends(0x33, 12);
        b.run_to(25);
        CHECK_EQ(b.status() & kRdrf, kRdrf);
        CHECK_EQ(b.data(), 0x5A);
        b.run_to(40);
        CHECK_EQ(b.status() & kRdrf, 0);

        b.write(kStoredByte, 0xFF);  // no direction bits: all eight are stored and change nothing
        CHECK_EQ(b.read(kStoredByte), 0xFF);
        b.send(0xA5);
        CHECK_EQ(b.level(40), 0);
        b.run_to(55);
        CHECK_EQ(b.data(), 0xA5);
    }
}

// Breaks while SBK is set, before data that waits, and a 1 bit after the last. Its echo is a framing error.
TEST(sci_send_break) {
    SciBench b;
    b.write(kControl2, kTe | kRe);
    b.run_to(11);
    b.write(kControl2, kTe | kRe | kSbk);
    for (uint64_t cell = 11; cell < 21; cell++) {
        CHECK_EQ(b.level(cell), 0);
    }
    b.send(0x55);
    b.run_to(21);
    CHECK_EQ(b.level(21), 0);
    CHECK_EQ(b.status() & (kRdrf | kFe), kRdrf | kFe);
    CHECK_EQ(b.data(), 0);
    b.write(kControl2, kTe | kRe);  // in the second break

    b.run_to(33);
    CHECK_EQ(b.level(31), 1);
    CHECK_EQ(b.level(32), 0);
    b.run_to(43);
    CHECK_EQ(b.status() & kRdrf, kRdrf);
    CHECK_EQ(b.data(), 0x55);
}

// ---------------------------------------------------------------------- idle line, wake-up

// Asleep the receiver sets no flag. With WAKE clear an idle character wakes it, with WAKE set a character whose last
// data bit is 1, which it receives.
TEST(sci_receiver_wakeup) {
    SciBench idle;
    idle.write(kControl2, kRe);
    idle.tester_sends(0x11, 1);
    idle.run_to(12);
    CHECK_EQ(idle.status() & kRdrf, kRdrf);
    CHECK_EQ(idle.data(), 0x11);
    idle.write(kControl2, kRe | kRwu);
    idle.tester_sends(0x22, 13);  // before the line was idle for a character
    idle.run_to(25);
    CHECK_EQ(idle.status() & (kRdrf | kIdle), 0);
    CHECK_EQ(idle.read(kControl2), kRe | kRwu);
    idle.run_to(40);
    CHECK_EQ(idle.read(kControl2), kRe);
    CHECK_EQ(idle.status() & (kRdrf | kIdle), 0);
    idle.tester_sends(0x33, 41);
    idle.run_to(52);
    CHECK_EQ(idle.data(), 0x33);  // the status not read: it stays
    idle.write(kControl2, kRe | kRwu);
    idle.run_to(62);
    CHECK_EQ(idle.read(kControl2), kRe);
    idle.tester_sends(0x44, 63);  // lost, and so no reason for IDLE
    idle.run_to(90);
    CHECK_EQ(idle.status() & (kRdrf | kOr | kIdle), kRdrf | kOr);

    SciBench mark;
    mark.write(kControl1, 0x08);
    mark.write(kControl2, kRe | kRwu);
    mark.tester_sends(0x12, 1);
    mark.tester_sends(0x81, 12);
    mark.run_to(11);
    CHECK_EQ(mark.status() & kRdrf, 0);
    mark.run_to(23);
    CHECK_EQ(mark.read(kControl2), kRe);
    CHECK_EQ(mark.status() & kRdrf, kRdrf);
    CHECK_EQ(mark.data(), 0x81);

    SciBench no_mark;  // WAKE clear: that character is ignored
    no_mark.write(kControl2, kRe | kRwu);
    no_mark.tester_sends(0x81, 1);
    no_mark.run_to(12);
    CHECK_EQ(no_mark.status() & kRdrf, 0);
    CHECK_EQ(no_mark.read(kControl2), kRe | kRwu);
}

// The idle time counts from when the receiver is turned on.
TEST(sci_receiver_turned_on_asleep) {
    SciBench b;
    b.run_to(30);
    b.write(kControl2, kRe | kRwu);
    b.run_to(39.9);
    CHECK_EQ(b.read(kControl2), kRe | kRwu);
    b.run_to(40);
    CHECK_EQ(b.read(kControl2), kRe);
}

// Put to sleep on a line that is idle, it wakes 7/8 of a bit later, without IDLE.
TEST(sci_receiver_wakeup_on_an_idle_line) {
    for (const uint8_t control1 : {uint8_t{0x00}, uint8_t{0x04}}) {
        SciBench b;
        b.write(kControl1, control1);
        b.write(kControl2, kRe);
        b.run_to(30);
        b.write(kControl2, kRe | kRwu);
        b.run_to(30.87);
        CHECK_EQ(b.read(kControl2), kRe | kRwu);
        b.run_to(30.88);
        CHECK_EQ(b.read(kControl2), kRe);
        CHECK_EQ(b.status() & (kRdrf | kIdle), 0);
        b.tester_sends(0x33, 32);
        b.run_to(43);
        CHECK_EQ(b.data(), 0x33);
    }
}

// RAF is set from the start bit until IDLE, a character after the character.
TEST(sci_receiver_active_until_the_line_is_idle) {
    SciBench b;
    b.write(kControl1, 0x04);
    b.write(kControl2, kRe);
    CHECK_EQ(b.read(kStatus2), 0);
    b.tester_sends(0x33, 1);
    b.run_to(5);
    CHECK_EQ(b.read(kStatus2), 1);
    b.run_to(19);
    CHECK_EQ(b.read(kStatus2), 1);
    CHECK_EQ(b.status() & kIdle, 0);
    b.run_to(22);
    CHECK_EQ(b.read(kStatus2), 0);
    CHECK_EQ(b.status() & kIdle, kIdle);
}

// The idle character counts from the stop bit with ILT, else from the end of the last 0 bit: 0xF0 ends in four 1 bits,
// so that IDLE comes at 16 instead of 20.56.
TEST(sci_idle_line_type) {
    for (const bool after_stop : {false, true}) {
        SciBench b;
        b.write(kControl1, after_stop ? 0x04 : 0x00);
        b.write(kControl2, kRe);
        b.tester_sends(0xF0, 1);
        b.run_to(12);
        b.status();
        b.data();
        const double idle_at = after_stop ? 20.57 : 16.0;
        b.run_to(idle_at - 0.05);
        CHECK_EQ(b.status() & kIdle, 0);
        b.run_to(idle_at);
        CHECK_EQ(b.status() & kIdle, kIdle);
        b.data();
        b.run_to(60);
        CHECK_EQ(b.status() & kIdle, 0);  // not again before another character
    }
}

// A stop bit that is low is the last 0, whatever ILT: the count starts at its sample point.
TEST(sci_idle_after_a_framing_error) {
    SciBench b;
    b.write(kControl2, kRe);
    LineFrame broken = LineFrame::uart_character(b.bit, b.bit, 0xFF, 8);
    broken.pattern = uint16_t(broken.pattern & 0x1FF);
    b.line->drive(Party::Tester, broken);
    b.run_to(20.5);
    CHECK_EQ(b.status() & (kFe | kIdle), kFe);
    b.run_to(20.57);
    CHECK_EQ(b.status() & (kFe | kIdle), kFe | kIdle);
}

// ---------------------------------------------------------------------- registers, snapshots

// Bit 0 of the port is the pin. +0xA is storage; the others are too, and say so.
TEST(sci_port_and_stored_bytes) {
    LogCapture log;
    SciBench b;
    b.tester_sends(0x00, 1);
    CHECK_EQ(b.read(kPort), 0x01);
    b.write(kStoredByte, 0x7F);
    CHECK(!log.contains("model gap"));
    b.write(kPort, 0xFE);
    CHECK(log.contains("to register +0x9, known, not modelled"));
    CHECK_EQ(b.read(kPort), 0xFF);
    b.run_to(2);
    CHECK_EQ(b.read(kPort), 0xFE);
    CHECK_EQ(b.read(kStoredByte), 0x7F);

    b.write(kStatus1, 0xFF);
    CHECK_EQ(b.m.mem.bad_accesses.count(), 0u);
    b.write(map::kSci + 0x10, 1);
    CHECK_EQ(b.read(map::kSci + 0x10), 0);
    CHECK_EQ(b.m.mem.bad_accesses.count(BadAccessKind::BeyondRegisters), 2u);
}

// A reset in the middle of a character: the registers start again, and the receiver looks on from there.
TEST(sci_reset) {
    SciBench b;
    b.write(kControl2, kRie | kRe);
    b.tester_sends(0x00, 1);
    b.run_to(12);
    CHECK(b.requests());
    b.m.reset(0);
    CHECK_EQ(b.status(), kTdre | kTc);
    CHECK_EQ(b.read(kControl2), 0);
    CHECK_EQ(b.read(kBaudHigh), 0);
    CHECK_EQ(b.read(kBaudLow), 4);
    CHECK_EQ(b.sci->next_event(), kNever);
}

// After a reset the receiver does not ask the line for characters that it has forgotten.
TEST(sci_reset_after_many_characters) {
    SciBench b;
    for (unsigned i = 0; i < 80; i++) {
        b.tester_sends(uint16_t(i), 1 + 10 * i);
        b.run_to(11 + 10 * i);
    }
    b.m.reset(0);
    b.write(kBaudHigh, kDivisor >> 8);
    b.write(kBaudLow, kDivisor & 0xFF);
    b.write(kControl2, kTe | kRe | kSbk);
    b.run_to(812);
    CHECK_EQ(b.sci->rx_chars, 1u);  // the break
}

// From a snapshot in the middle of a character both ways go on as they did.
TEST(sci_snapshot) {
    SciBench b;
    b.write(kControl2, kRie | kTe | kRe);
    b.run_to(11);
    b.send(0xA7);
    b.send(0x18);
    b.run_to(15);
    std::vector<uint8_t> snapshot;
    b.sci->save(snapshot);
    const auto rest = [&] {
        b.run_to(20.6);
        std::vector<uint8_t> seen = {b.status(), b.data()};
        b.run_to(33);
        seen.insert(seen.end(), {b.status(), b.data()});
        b.sci->save(seen);
        return seen;
    };
    const std::vector<uint8_t> once = rest();
    CHECK_EQ(once[1], 0xA7);
    CHECK_EQ(once[3], 0x18);
    const uint8_t* in = snapshot.data();
    b.sci->load(in);
    CHECK_EQ(in - snapshot.data(), ptrdiff_t(snapshot.size()));
    CHECK(rest() == once);
}
