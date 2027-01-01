// Error confinement: the counters, error passive, bus off and its recovery, under each fault of the wire, with the
// transceiver in standby, and alone on the bus with one sender.
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>

#include "rig.h"

using namespace flexcan_test;
using Mode = BusFault::Mode;

namespace {

constexpr uint32_t kRecovers = k500k | kLowestFirst;  // BOFFREC clear
constexpr double kSequenceUs = 11 * kBitUs;
constexpr double kForever = std::numeric_limits<double>::infinity();

bool refused(Rig& r, const std::vector<BusFault>& faults) {
    try {
        r.can.wire_faults_changed(faults);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

}  // namespace

// ---- faults as given

// A list is refused as a whole, and the faults in force stay.
TEST(flexcan_refused_faults_keep_the_old_ones) {
    constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
    Rig r({wire_fault(Mode::Open, 0, 0.010)});
    r.at_us(1);
    r.request(1, 0x0B6);
    r.at_us(2000);
    CHECK(refused(r, std::vector<BusFault>(9, wire_fault(Mode::Recessive, 0, 1))));
    CHECK(refused(r, {wire_fault(Mode::Recessive, kNan, 1)}));
    CHECK(refused(r, {wire_fault(Mode::Recessive, 0, kNan)}));
    CHECK(refused(r, {wire_fault(Mode::Recessive, 1, 0.5)}));
    CHECK(refused(r, {wire_fault(Mode::Recessive, -5, -1)}));
    BusFault slow = wire_fault(Mode::Alone, 0, 1);
    slow.bit_rate = 0;
    CHECK(refused(r, {slow}));
    r.at_us(4000);
    CHECK(r.sent.empty());  // still open
    CHECK(!refused(r, std::vector<BusFault>(8, wire_fault(Mode::Recessive, 1, 2))));
    r.at_us(6000);
    CHECK_EQ(r.sent.size(), 1u);
}

// Times outside the clock's range, empty windows and rates of nothing do no harm.
TEST(flexcan_odd_faults_do_no_harm) {
    Rig r({wire_fault(Mode::Open, 0.001, 0.001), wire_fault(Mode::Recessive, 1e18, kForever), error_flags(0, 1, 0),
           error_flags(0, 1, -3)});
    r.at_us(100);
    r.request(1, 0x1A0);
    r.at_us(10'000);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.ecr(), 0u);
}

// A list changed while the bus runs keeps the progress of the faults that stay, whatever their place in it.
TEST(flexcan_a_fault_list_changed_mid_run_keeps_the_faults_in_force) {
    const BusFault errors = error_flags(0, 0.1, 1000);
    const BusFault open = wire_fault(Mode::Open, 0.06, 0.07);
    Rig reference({errors, open});
    reference.at_us(100'000);
    Rig changed({errors});
    changed.at_us(50'000);
    changed.bus.set_faults({open, errors});
    changed.at_us(100'000);
    CHECK(reference.can.statistics().rx_errors > 60);
    CHECK_EQ(changed.can.statistics().rx_errors, reference.can.statistics().rx_errors);
    CHECK_EQ(changed.ecr(), reference.ecr());
}

// ---- the counters

// Without an acknowledge TEC climbs by 8 an attempt to error passive and no further: never bus off.
TEST(flexcan_no_acknowledge_ends_error_passive) {
    Rig r({wire_fault(Mode::Open, 0, 0.010)});
    r.at_us(1);
    r.request(1, 0x1A0);
    r.at_us(300);
    CHECK_EQ(r.tec(), 8u);
    CHECK_EQ(r.esr() & 0x2002, 0x2002u);  // ACKERR, ERRINT
    CHECK_EQ(r.esr() & 0x2002, 0x0002u);  // the read cleared ACKERR alone
    r.at_us(5000);
    CHECK_EQ(r.tec(), 128u);
    CHECK_EQ(r.fault_confinement(), kPassive);
    CHECK(r.can.fault_state() == FlexCan::FaultState::ErrorPassive);
    CHECK_EQ(r.code(1), 0xCu);
    r.at_us(12'000);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.tec(), 127u);
    CHECK_EQ(r.fault_confinement(), 0u);
}

// A destroyed frame costs a receiver 1 and a transmitter 8, and is sent again; each good one takes 1 off.
TEST(flexcan_destroyed_frames_count_and_are_sent_again) {
    Rig r({disturbed(0.001, 0.0011, BusErrorKind::Form), disturbed(0.002, 0.00201, BusErrorKind::Bit)});
    r.arm(5, 0x0AA);
    r.at_us(1001);
    CHECK(r.deliver(data_frame(0x0AA)));  // destroyed three times
    r.at_us(1500);
    CHECK_EQ(r.esr() & 0x0800, 0x0800u);
    CHECK_EQ(r.code(5), 2u);
    CHECK_EQ(r.rec(), 2u);
    r.at_us(2001);
    r.request(1, 0x1A0);
    r.at_us(2400);
    CHECK_EQ(r.esr() & 0x8000, 0x8000u);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.tec(), 7u);
}

// A faulty node's flags on an idle bus are stuff errors, at about their rate.
TEST(flexcan_error_flags_on_an_idle_bus_count_for_a_receiver) {
    Rig r({error_flags(0, 0.1, 1000)});
    r.at_us(100'000);
    CHECK(r.rec() >= 60 && r.rec() <= 140);
    CHECK_EQ(r.tec(), 0u);
    CHECK_EQ(r.esr() & 0x0400, 0x0400u);
}

// The times of the flags are random, and the same in every run: from the controller's name, or from a seed.
TEST(flexcan_error_flags_come_from_a_seed) {
    const auto times = [](const char* name, std::optional<uint64_t> seed) {
        Host host;
        FlexCan can(name, k64Buffers, kClocks);
        can.host = &host;
        if (seed) {
            can.seed_error_flags(*seed);
        }
        CanBus bus;
        can.attach(bus);
        bus.set_faults({error_flags(0, 1, 1000)});
        can.write(0x00, 2, kRun);
        std::vector<uint64_t> events;
        while (events.size() < 20 && can.next_event() < kClocks.tick_hz) {
            host.t = can.next_event();
            events.push_back(host.t);
            can.sync(host.t);
        }
        return events;
    };
    const std::vector<uint64_t> first = times("one", {});
    CHECK_EQ(first.size(), 20u);
    CHECK(first == times("one", {}));
    CHECK(first != times("two", {}));
    const std::vector<uint64_t> seeded = times("one", 7);
    CHECK(seeded == times("two", 7));
    // (as gaps of whole ticks, rounded down: a recorded run goes on giving the same)
    for (const uint64_t flag : std::initializer_list<uint64_t>{426'130, 435'224, 631'776, 1'433'514, 1'899'764}) {
        CHECK(std::ranges::find(seeded, flag) != seeded.end());
    }
    CHECK(times("one", 7) != times("one", 8));
}

// Stuck dominant in our frame: bus off, and no recessive bits to recover by. Beginning while we listen: error passive,
// never bus off, and nothing starts until it ends.
TEST(flexcan_stuck_dominant) {
    Rig sending({wire_fault(Mode::Dominant, 0.001, 0.010)});
    sending.at_us(1100);
    sending.request(0, 0x19E);
    sending.at_us(2000);
    CHECK_EQ(sending.fault_confinement(), kBusOff);
    sending.at_us(9000);
    CHECK_EQ(sending.tec(), 0u);
    CHECK(!sending.deliver(data_frame(0x0A8)));
    sending.at_us(11'000);
    CHECK(sending.tec() > 0);

    Rig listening({wire_fault(Mode::DominantRx, 0.001, 0.010)});
    listening.at_us(1500);
    CHECK_EQ(listening.esr() & 0x0430, 0x0410u);
    CHECK(listening.rec() >= 128);
    listening.request(0, 0x19E);
    listening.at_us(5000);
    CHECK_EQ(listening.code(0), 0xCu);
    listening.at_us(11'000);
    CHECK_EQ(listening.sent.size(), 1u);
}

// ---- bus off

// With BOFFREC the module stays bus off while TXECTR counts the 11-bit recessive runs, until a soft reset; without it,
// it is back after 128 and sends.
TEST(flexcan_bus_off_and_recovery) {
    Rig r({wire_fault(Mode::Recessive, 0, 0.002)}, kControl | 0x8000);
    r.at_us(1);
    r.request(2, 0x0B6);
    r.at_us(1500);
    CHECK_EQ(r.esr() & 0x34, 0x34u);
    CHECK(r.lines.bus_off());
    r.write(0x20, 4, 0x4);
    CHECK(!r.lines.bus_off());
    const uint32_t counted = r.tec();
    r.at_us(2500);
    CHECK(r.tec() > counted);
    r.at_us(10'000);
    CHECK_EQ(r.tec(), 0u);  // reads 0 from the 128th on (measured)
    CHECK_EQ(r.fault_confinement(), kBusOff);
    CHECK(r.sent.empty());
    r.set_mcr(0x1000 | kRun | kSoftReset);
    CHECK_EQ(r.fault_confinement(), 0u);
    CHECK_EQ(r.ecr(), 0u);

    Rig a({wire_fault(Mode::Recessive, 0, 0.002)}, kRecovers);
    a.at_us(1);
    a.request(2, 0x0B6);
    a.at_us(1500);
    CHECK_EQ(a.fault_confinement(), kBusOff);
    a.at_us(6000);
    CHECK_EQ(a.fault_confinement(), 0u);
    CHECK_EQ(a.sent.size(), 1u);
}

// The recovery counts the recessive runs of a running module only: it stops in freeze, and another node's frame ends a
// run, so traffic holds the module off for longer.
TEST(flexcan_recovery_counts_only_recessive_runs_of_a_running_module) {
    Rig a({wire_fault(Mode::Recessive, 0, 0.002)}, kRecovers);
    a.at_us(1);
    a.request(2, 0x0B6);
    a.at_us(1500);
    a.set_mcr(kFreeze);
    a.at_us(1503);
    const uint32_t counted = a.tec();
    CHECK(counted < 128);
    a.at_us(10'000);
    CHECK_EQ(a.tec(), counted);
    CHECK_EQ(a.fault_confinement(), kBusOff);
    a.set_mcr(kRun);
    const double left_us = (128 - counted) * kSequenceUs;
    a.at_us(10'000 + left_us - 30);
    CHECK_EQ(a.fault_confinement(), kBusOff);
    a.at_us(10'000 + left_us + 30);
    CHECK_EQ(a.fault_confinement(), 0u);
    a.at_us(10'000 + left_us + 400);
    CHECK_EQ(a.sent.size(), 1u);

    Rig b({wire_fault(Mode::Recessive, 0, 0.002)}, kRecovers);
    b.at_us(1);
    b.request(2, 0x0B6);
    b.at_us(2000);
    const uint32_t before = b.tec();
    CHECK(before < 100);
    const uint32_t frames = 120 - before;
    for (uint32_t k = 0; k < frames; k++) {  // faster than they fit
        b.at_us(2000 + 200.0 * k);
        CHECK(!b.deliver(data_frame(0x0AA)));
    }
    b.at_us(2000 + 200.0 * frames);
    CHECK_EQ(b.fault_confinement(), kBusOff);
    CHECK(b.tec() <= before + frames + 1);
    b.at_us(3000 + 260.0 * frames);
    CHECK_EQ(b.fault_confinement(), 0u);
}

namespace {

// Bus off from 5 ms on, with the bus dominant as given; the time it is error active again, or 0 within `until_us`.
double recovered_at(std::vector<BusFault> dominant, double until_us) {
    dominant.push_back(wire_fault(Mode::Recessive, 0, 0.005));
    Rig r(dominant, kRecovers);
    r.at_us(4000);
    r.request(2, 0x0B6);
    r.at_us(5000);
    CHECK_EQ(r.fault_confinement(), kBusOff);
    while (r.can.next_event() < uint64_t(until_us) * kTicksPerUs) {
        r.at_ticks(r.can.next_event());
        if (r.can.fault_state() != FlexCan::FaultState::BusOff) {
            return r.now_us();
        }
    }
    r.at_us(until_us);
    CHECK_EQ(r.fault_confinement(), kBusOff);
    return 0;
}

}  // namespace

// However long the bus is held dominant, no recovery comes out of it: what is left of the 128 runs is counted after it.
TEST(flexcan_no_recovery_while_the_bus_is_dominant) {
    const double free_bus = recovered_at({}, 20'000);
    CHECK(free_bus > 5000 && free_bus < 8000);
    for (const double held_ms : {1.0, 44.0, 46.0, 1000.0, 30'000.0}) {
        // from 5.1 ms, inside the count
        const double at =
            recovered_at({wire_fault(Mode::DominantRx, 0.0051, 0.0051 + held_ms * 1e-3)}, held_ms * 1000 + 20'000);
        CHECK(at >= free_bus + held_ms * 1000 - 1);
        CHECK(at <= free_bus + held_ms * 1000 + 2 * kSequenceUs);
    }
    CHECK_EQ(recovered_at({wire_fault(Mode::DominantRx, 0.0051, kForever)}, 1e7), 0.0);
}

// Overlapping faults hold it dominant once, not twice.
TEST(flexcan_overlapping_dominant_faults_count_once) {
    const double one = recovered_at({wire_fault(Mode::DominantRx, 0.0051, 0.0251)}, 60'000);
    CHECK(one > 25'000);
    CHECK_EQ(recovered_at({wire_fault(Mode::DominantRx, 0.0051, 0.0200), wire_fault(Mode::DominantRx, 0.0060, 0.0251),
                           wire_fault(Mode::DominantRx, 0.0070, 0.0100)},
                          60'000),
             one);
    // and two with a gap too short for all the runs count in it
    const double two = recovered_at(
        {wire_fault(Mode::DominantRx, 0.0051, 0.0151), wire_fault(Mode::DominantRx, 0.0161, 0.0261)}, 60'000);
    CHECK(two > 26'100 && two < one + 1000);
}

// ---- the transceiver in standby

// Measured, one transmission with the transceiver in standby: TEC + 8 for the start of frame and each bit of the active
// error flag, passive at 128 after 32 us, then a try every 52 us, bus off 814 us after the start. ESR reads error active
// with TEC 0 for a bit on the way in. TXECTR then counts one run each 22 us; without BOFFREC the module is active again
// 2,816 us later, and the cycle repeats.
TEST(flexcan_transceiver_standby_climbs_to_bus_off) {
    constexpr double kStart = kRequestUs + kIdleStartUs;
    constexpr double kBusOffAt = kStart + 814;
    Rig r;
    r.can.set_transceiver(false, 0);
    r.at_us(kRequestUs);
    r.request(10, 0x7A0);
    for (uint32_t bit = 1; bit <= 17; bit++) {
        r.at_us(kStart + bit * kBitUs - 0.5);
        CHECK_EQ(r.tec(), 8 * (bit - 1));
        r.at_us(kStart + bit * kBitUs + 0.5);
        CHECK_EQ(r.tec(), 8 * bit);
        CHECK_EQ(r.fault_confinement(), bit >= 16 ? kPassive : 0u);
    }
    CHECK_EQ(r.esr() & 0x4242, 0x4242u);  // BIT0ERR, TXWRN, TXRX, ERRINT

    // the passive tries: 17 bits of error frame, 8 of suspend, then a start of frame every 26 bits
    for (uint32_t k = 1; k <= 14; k++) {
        const double start = kStart + (42 + (k - 1) * 26) * kBitUs;
        r.at_us(start + 0.5);
        CHECK_EQ(r.tec(), 136 + 8 * (k - 1));
        r.at_us(start + kBitUs + 0.5);
        CHECK_EQ(r.tec(), 136 + 8 * k);
    }
    r.at_us(kBusOffAt - 0.5);
    CHECK_EQ(r.fault_confinement(), kPassive);
    r.at_us(kBusOffAt + 0.5);
    CHECK_EQ(r.esr() & 0x4272, 0x4242u);
    CHECK_EQ(r.tec(), 0u);
    r.at_us(kBusOffAt + kBitUs + 0.5);
    CHECK_EQ(r.esr() & 0x02F2, 0x0032u);
    for (uint32_t n = 1; n <= 5; n++) {
        r.at_us(kBusOffAt + kSequenceUs * n - 0.5);
        CHECK_EQ(r.tec(), n - 1);
        r.at_us(kBusOffAt + kSequenceUs * n + 0.5);
        CHECK_EQ(r.tec(), n);
    }
    r.at_us(kBusOffAt + 128 * kSequenceUs - 0.5);
    CHECK_EQ(r.tec(), 127u);
    r.at_us(kBusOffAt + 128 * kSequenceUs + 0.5);
    CHECK_EQ(r.tec(), 0u);
    r.at_us(kBusOffAt + 5000);
    CHECK_EQ(r.fault_confinement(), kBusOff);
    CHECK_EQ(r.tec(), 0u);
    CHECK_EQ(r.code(10), 0xCu);

    Rig a({}, kRecovers);
    a.can.set_transceiver(false, 0);
    a.at_us(kRequestUs);
    a.request(10, 0x7A0);
    const double recovered = kBusOffAt + 128 * kSequenceUs;
    a.at_us(recovered - 0.5);
    CHECK_EQ(a.fault_confinement(), kBusOff);
    a.at_us(recovered + 0.5);
    CHECK_EQ(a.fault_confinement(), 0u);
    a.at_us(recovered + 814 + 0.5);
    CHECK_EQ(a.fault_confinement(), 0u);
    a.at_us(recovered + 814 + kBitUs + 0.5);
    CHECK_EQ(a.fault_confinement(), kBusOff);
    CHECK(a.sent.empty());
}

// In standby nothing passes either way, and RX reads idle; a frame of ours under way fails at its next dominant bit.
TEST(flexcan_transceiver_standby_cuts_both_directions) {
    const Frame other = data_frame(0x0AA);
    Rig r;
    r.arm(5, 0x0AA);
    r.at_us(10);
    r.can.set_transceiver(false, r.host.t);
    CHECK(!r.deliver(other));
    r.at_us(1000);
    CHECK_EQ(r.code(5), 4u);
    CHECK_EQ(r.esr() & 0x80, 0x80u);

    r.can.set_transceiver(true, r.host.t);
    CHECK(r.deliver(other));
    r.at_us(2000);
    CHECK_EQ(r.code(5), 2u);
    r.request(1, 0x1A0);
    r.at_us(3000);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.ecr(), 0u);

    r.request(1, 0x1A0);
    r.at_us(3050);
    r.can.set_transceiver(false, r.host.t);
    r.at_us(3060);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK(r.tec() > 0);
    CHECK_EQ(r.code(1), 0xCu);
}

// ---- alone with one sender

namespace {

const Frame kLoneFrame = data_frame(0x7A1, {0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA});

struct LoneRun {
    double passive_us = 0;
    double bus_off_us = 0;
    uint32_t rec_when_passive = 0;
};

// The sender's frame back to back, from 20 us on.
LoneRun run_alone(Rig& r, double until_us) {
    LoneRun run;
    for (double us = 20; us < until_us; us += 232) {
        r.at_us(us);
        r.deliver(kLoneFrame);
        if (run.passive_us == 0 && r.fault_confinement() == kPassive) {
            run.passive_us = us;
            run.rec_when_passive = r.rec();
        }
        if (run.bus_off_us == 0 && r.fault_confinement() == kBusOff) {
            run.bus_off_us = us;
        }
    }
    return run;
}

}  // namespace

// Measured with the transceiver in standby: REC climbs with the sender's frames that nobody acknowledges, to 135 and
// error passive at 3.8..3.9 ms. With a request of its own the module is bus off at 5.3..5.4 ms.
TEST(flexcan_alone_in_standby_counts_the_other_nodes_frames) {
    Rig listening({wire_fault(Mode::Alone, 0, 1)});
    listening.at_us(10);
    listening.can.set_transceiver(false, listening.host.t);
    const LoneRun heard = run_alone(listening, 8000);
    CHECK(heard.passive_us > 3500 && heard.passive_us < 4200);
    CHECK_EQ(heard.rec_when_passive, 135u);
    CHECK_EQ(heard.bus_off_us, 0.0);

    Rig sending({wire_fault(Mode::Alone, 0, 1)});
    sending.at_us(10);
    sending.can.set_transceiver(false, sending.host.t);
    sending.request(1, 0x7A0);
    const LoneRun sent = run_alone(sending, 8000);
    CHECK(sent.passive_us < 800);
    CHECK(sent.bus_off_us > 4900 && sent.bus_off_us < 6300);  // (this sender starts with the module: 3 frames late)
    CHECK_EQ(sending.code(1), 0xCu);
    CHECK(sending.sent.empty());
}

// Measured at another rate than the sender's: error passive at 7.7..7.9 ms at 1 Mbit/s, at 11.9..12.2 ms at 250 kbit/s,
// with REC held at 128.
TEST(flexcan_alone_at_another_rate_counts_errors) {
    for (const bool faster : {true, false}) {
        Rig r({wire_fault(Mode::Alone, 0, 1)});
        r.set_mcr(kFreeze);
        r.at_us(5);
        r.set_control((faster ? 0x04000000u : 0x13000000u) | (kControl & 0x00FFFFFF));
        r.set_mcr(kRun);
        CHECK_EQ(r.can.bit_rate(), faster ? 1'000'000u : 250'000u);
        const LoneRun run = run_alone(r, 15'000);
        CHECK(run.passive_us > (faster ? 7300 : 11'400) && run.passive_us < (faster ? 8300 : 12'700));
        CHECK_EQ(r.rec(), 128u);
        CHECK(r.sent.empty());
    }
}

// Counted in whole steps of the frame's time: 50 us each at a slower rate. A frame of 75 bits is 3, though 150 us over
// 50 us comes out below it in floating point.
TEST(flexcan_alone_counts_every_step_of_a_frame) {
    Rig r({wire_fault(Mode::Alone, 0, 1)});
    r.set_mcr(kFreeze);
    r.at_us(5);
    r.set_control(0x13000000u | (kControl & 0x00FFFFFF));
    r.set_mcr(kRun);
    std::optional<Frame> frame;  // 75 bits up to where its sender is done with the error flag
    for (uint32_t id = 0; id < 0x800 && !frame; id++) {
        const Frame candidate = data_frame(id, {0x00, 0x0F});
        if (frame_bits(candidate).to_ack_delimiter - 1 + 17 == 75) {
            frame = candidate;
        }
    }
    CHECK(frame.has_value());
    r.at_us(1000);
    r.request(1, 0x7A0);  // (too late to start before the frame)
    r.deliver(frame.value_or(Frame{}));
    r.at_us(1000 + 75 * kBitUs + 1);
    CHECK_EQ(r.tec(), 3 * 8u);
}

// At the sender's rate the module acknowledges, and nothing is counted.
TEST(flexcan_alone_at_the_senders_rate_works) {
    Rig r({wire_fault(Mode::Alone, 0, 1)});
    r.arm(5, 0x7A1);
    const LoneRun run = run_alone(r, 5000);
    CHECK_EQ(run.passive_us, 0.0);
    CHECK_EQ(r.ecr(), 0u);
    CHECK_EQ(r.can.statistics().rx_errors, 0u);
    CHECK(r.can.frames_received() > 15);
}
