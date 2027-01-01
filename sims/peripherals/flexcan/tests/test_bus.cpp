// The frames on the wire: how long they take, when they are served and stamped, arbitration, and the other nodes'
// transmitters.
#include <algorithm>
#include <cstdint>
#include <set>
#include <vector>

#include "rig.h"

using namespace flexcan_test;

// A request stays pending for the frame's time on the bus. It is valid for its transmitter at the end of the end of
// frame, three bits before the bus is free; TIME STAMP is TIMER at the start of the identifier. TIMER stands in freeze.
TEST(flexcan_a_frame_takes_bus_time_and_is_stamped) {
    Rig r;
    const double start = kRequestUs + kIdleStartUs;
    const double valid = start + bus_us(data_frame(0x1A0)) - 3 * kBitUs;
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    CHECK_EQ(r.code(1), 0xCu);
    r.at_us(valid - 1);
    CHECK_EQ(r.code(1), 0xCu);
    CHECK(r.sent.empty());
    CHECK_EQ(r.flags(), 0u);
    r.at_us(valid + 1);
    CHECK_EQ(r.code(1), 8u);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.flags(), 2u);
    CHECK_EQ(r.esr() & 0x40, 0x40u);  // still the transmitter: the intermission
    CHECK_EQ(r.stamp(1), uint32_t(start / kBitUs + 2));

    r.at_us(1000);
    r.set_mcr(kFreeze);
    r.at_us(2000);
    CHECK_EQ(r.timer(), 500u);
    r.set_mcr(kRun);
    r.at_us(2100);
    CHECK_EQ(r.timer(), 550u);
}

// For a receiver a frame is valid a bit earlier.
TEST(flexcan_a_received_frame_is_served_when_valid) {
    const Frame f = data_frame(0x0AA);
    Rig r;
    r.arm(5, 0x0AA);
    r.at_us(1000);
    r.deliver(f);
    r.at_us(1000 + bus_us(f) - 4 * kBitUs - 1);
    CHECK_EQ(r.flags(), 0u);
    r.at_us(1000 + bus_us(f) - 4 * kBitUs + 1);
    CHECK_EQ(r.flags(), 0x20u);
}

// An error-passive transmitter waits 8 more bits before its next frame.
TEST(flexcan_a_passive_transmitter_suspends) {
    Rig p;
    p.set_tec(130);
    CHECK_EQ(p.fault_confinement(), kPassive);
    p.at_us(kRequestUs);
    p.request(1, 0x1A0);
    p.request(2, 0x1A1);
    const double second_valid = kRequestUs + kIdleStartUs + bus_us(data_frame(0x1A0)) + 8 * kBitUs +
                                bus_us(data_frame(0x1A1)) - 3 * kBitUs;
    p.at_us(second_valid - 1);
    CHECK_EQ(p.code(2), 0xCu);
    p.at_us(second_valid + 1);
    CHECK_EQ(p.code(2), 8u);
    CHECK_EQ(p.tec(), 128u);  // one down for each
}

// Its suspend holds back only its own frame: another node's starts at the end of the intermission, and after that ours
// follows without one, as it was a receiver last.
TEST(flexcan_a_passive_transmitters_suspend_does_not_delay_the_other_nodes) {
    const Frame other = data_frame(0x300);
    Rig r;
    r.set_tec(130);
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    r.at_us(kRequestUs + 10);
    CHECK(r.deliver(other));
    r.request(2, 0x1A1);
    const double other_end = kRequestUs + kIdleStartUs + bus_us(data_frame(0x1A0)) + bus_us(other);
    const double second_valid = other_end + bus_us(data_frame(0x1A1)) - 3 * kBitUs;
    r.at_us(second_valid - 1);
    CHECK_EQ(r.sent.size(), 1u);
    r.at_us(second_valid + 1);
    CHECK_EQ(r.sent.size(), 2u);
}

// Measured at varied phases of the bit clock: the time stamp is TIMER at the request plus 3..4 bits; the flag comes 45
// bits after it for an empty frame, 115..118 for eight bytes.
TEST(flexcan_time_stamp_and_flag_offsets) {
    for (const uint32_t length : {0u, 8u}) {
        std::set<uint32_t> request_to_stamp;
        std::set<uint32_t> stamp_to_flag;
        Rig r;
        for (int run = 0; run < 50; run++) {
            double t = 1000 + 400.13 * run;
            r.at_us(t);
            const uint32_t timer = r.timer();
            r.load(16, 0x7A8, uint32_t(run), 0x5A5A0000);
            r.write(Rig::cs(16), 2, 0x0C00 | length);
            while (r.flags() == 0 && t < 100'000) {
                t += 0.5;
                r.at_us(t);
            }
            request_to_stamp.insert((r.stamp(16) - timer) & 0xFFFF);
            stamp_to_flag.insert((r.timer() - r.stamp(16)) & 0xFFFF);
            r.clear_flags(1u << 16);
        }
        CHECK(request_to_stamp == (std::set<uint32_t>{3, 4}));
        CHECK(*stamp_to_flag.begin() >= (length == 0 ? 45 : 115));
        CHECK(*stamp_to_flag.rbegin() <= (length == 0 ? 45 : 118));
    }
}

// Measured: IDLE clears about a bit after TXRX sets, and does not show between frames sent back to back.
TEST(flexcan_idle_clears_a_bit_after_txrx) {
    constexpr uint32_t kIdle = 0x80;
    constexpr uint32_t kTransmitting = 0x40;
    Rig r;
    r.at_us(1000);
    CHECK_EQ(r.esr() & (kIdle | kTransmitting), kIdle);
    r.request(16, 0x7A8, 0);
    r.request(17, 0x7A9, 0);
    double transmitting_at = 0;
    double idle_until = 0;
    bool idle_between = false;
    for (double t = 1000; t < 1250; t += 0.025) {
        r.at_us(t);
        const uint32_t esr = r.esr();
        if (transmitting_at == 0 && (esr & kTransmitting)) {
            transmitting_at = t;
        }
        if (idle_until == 0 && !(esr & kIdle)) {
            idle_until = t;
        }
        idle_between |= idle_until != 0 && (esr & kIdle) && r.sent.size() < 2;
    }
    CHECK(transmitting_at > 1000 + 1.06 * kBitUs && transmitting_at < 1000 + 1.52 * kBitUs);
    CHECK(idle_until - transmitting_at > 0.82 * kBitUs && idle_until - transmitting_at < 1.23 * kBitUs);
    CHECK(!idle_between);
    CHECK_EQ(r.sent.size(), 2u);
}

// ---- arbitration

// Manual, 22.4.2.1: without LBUF a data frame goes before the remote frame of its id, and both before an extended one of
// the same base id; with it the lowest buffer. A remote frame's buffer then waits for the answer.
TEST(flexcan_arbitration_takes_rtr_and_ide) {
    for (const bool lowest_first : {false, true}) {
        Rig r({}, k500k | (lowest_first ? kLowestFirst : 0));
        r.at_us(10);
        r.deliver(data_frame(0x050));  // takes the bus while the requests are made
        r.write(Rig::cs(1) + 4, 4, (0x100u << 18) | 5);
        r.write(Rig::cs(1), 2, 0x0C68);  // extended
        r.write(Rig::cs(2) + 4, 4, 0x100u << 18);
        r.write(Rig::cs(2), 2, 0x0C10);  // remote
        r.request(3, 0x100);
        r.at_us(2000);
        std::vector<int> order;
        for (const Frame& f : r.sent) {
            order.push_back(f.extended ? 1 : f.remote ? 2 : 3);
        }
        CHECK(order == (lowest_first ? std::vector<int>{1, 2, 3} : std::vector<int>{3, 2, 1}));
        CHECK_EQ(r.code(2), lowest_first ? 2u : 4u);  // (our own data frame is the answer)
    }
}

// Of the frames waiting for the bus the lowest id goes first, whoever's it is.
TEST(flexcan_the_lowest_id_takes_the_bus) {
    Rig r;
    r.arm(5, 0x100);
    r.arm(6, 0x300);
    r.at_us(10);
    r.deliver(data_frame(0x050));
    r.request(1, 0x200);
    r.deliver(data_frame(0x300));
    r.deliver(data_frame(0x100));
    r.at_us(5000);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK(r.stamp(5) < r.stamp(1));
    CHECK(r.stamp(1) < r.stamp(6));
}

// A node that answers inside its receive() finds the request served: the same buffer is not sent again, and the answer
// follows at once.
TEST(flexcan_an_immediate_answer_finds_the_request_served) {
    struct Answerer final : CanNode {
        CanBus* bus = nullptr;
        int answers = 0;
        bool receive(const sim::common::CanFrame& frame, const CanNode&, uint64_t now) override {
            if (frame.id == 0x1A0) {
                answers++;
                bus->send(*this, to_bus(data_frame(0x0AA)), now);
            }
            return false;
        }
    };
    Rig r;
    Answerer answerer;
    answerer.bus = &r.bus;
    r.bus.attach(answerer);
    r.arm(5, 0x0AA);
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    const double end = kRequestUs + kIdleStartUs + bus_us(data_frame(0x1A0));
    r.at_us(end + 1);
    CHECK_EQ(answerer.answers, 1);
    CHECK_EQ(r.code(1), 8u);
    CHECK_EQ(r.esr() & 0x40, 0u);
    r.at_us(end + bus_us(data_frame(0x0AA)) + 3);
    CHECK_EQ(r.code(5), 2u);
    CHECK_EQ(r.can.frames_sent(), 1u);
    CHECK(std::ranges::count(r.sent, 0x1A0u, &Frame::id) == 1);
}

// A frame put on the bus at a time the controller has already run past, in the instruction that crossed it, is taken
// as at its own time, stamp included.
TEST(flexcan_takes_a_frame_at_its_time_when_brought_past_it) {
    const auto buffer_when_brought_to = [](double us) {
        Rig r;
        r.arm(5, 0x123);
        r.at_us(us);
        r.can.receive(to_bus(data_frame(0x123, {1, 2, 3, 4})), r.tester, 1000 * kTicksPerUs);
        r.at_us(2000);
        CHECK_EQ(r.code(5), 2u);
        return std::vector<uint32_t>{r.read(Rig::cs(5), 4), r.word0(5)};
    };
    const std::vector<uint32_t> exact = buffer_when_brought_to(1000);
    CHECK(buffer_when_brought_to(1000.03) == exact);
    CHECK(buffer_when_brought_to(1003) == exact);
}

// A controller stepped by next_event() and one brought there in one go do the same.
TEST(flexcan_events_are_where_next_event_says) {
    const auto run = [](bool by_events) {
        Rig r({error_flags(0, 1, 500)});
        r.arm(5, 0x0AA);
        r.at_us(100);
        for (int k = 0; k < 20; k++) {
            r.deliver(data_frame(0x0AA + uint32_t(k)));
        }
        r.request(1, 0x0B0);
        r.request(2, 0x050);
        while (by_events && r.can.next_event() < 50'000 * kTicksPerUs) {
            CHECK(r.can.next_event() >= r.host.t);
            r.at_ticks(r.can.next_event());
        }
        r.at_us(50'000);
        std::vector<uint8_t> state;
        r.can.save(state);
        return state;
    };
    CHECK(run(true) == run(false));
}

// ---- the modes on the bus

// Manual, 22.1.4.4: in loop back a frame needs no acknowledge, comes back to a matching buffer and never reaches the
// bus, nor do the other nodes' frames the module.
TEST(flexcan_loop_back_hears_only_itself) {
    Rig r({wire_fault(BusFault::Mode::Open, 0, 1)}, kControl | 0x1000);
    r.arm(5, 0x1A0);
    r.at_us(10);
    r.request(1, 0x1A0);
    r.at_us(1000);
    CHECK_EQ(r.code(1), 8u);
    CHECK_EQ(r.code(5), 2u);
    CHECK(r.sent.empty());
    CHECK_EQ(r.ecr(), 0u);

    Rig clean({}, kControl | 0x1000);
    clean.arm(5, 0x0AA);
    CHECK(!clean.deliver(data_frame(0x0AA)));
    clean.at_us(1000);
    CHECK_EQ(clean.code(5), 4u);
}

// Manual, 22.1.4.3: listen-only receives, holds its requests, and leaves the counters; FLTCONF reads error passive.
TEST(flexcan_listen_only_receives_and_counts_nothing) {
    Rig r({disturbed(0.002, 0.003, BusErrorKind::Form)}, kControl | 0x0008);
    r.arm(5, 0x0AA);
    CHECK_EQ(r.fault_confinement(), kPassive);
    r.at_us(10);
    r.request(1, 0x1A0);
    CHECK(r.deliver(data_frame(0x0AA)));
    r.at_us(1000);
    CHECK_EQ(r.code(1), 0xCu);
    CHECK(r.sent.empty());
    CHECK_EQ(r.code(5), 2u);
    r.at_us(2100);
    r.deliver(data_frame(0x0AA));
    r.at_us(2900);
    CHECK(r.can.statistics().rx_errors > 0);
    CHECK_EQ(r.ecr(), 0u);
    r.change_control(kControl);
    r.at_us(4000);
    CHECK_EQ(r.sent.size(), 1u);

    // counters that are not 0 stand still too, on a good frame
    r.set_mcr(kFreeze);
    r.at_us(4010);
    r.write(0x1C, 4, 5 << 8);
    r.set_control(kControl | 0x0008);
    r.set_mcr(kRun);
    r.at_us(4100);
    r.deliver(data_frame(0x0AA));
    r.at_us(4500);
    CHECK_EQ(r.rec(), 5u);
}

// Manual, 22.3.3.2: with TSYN a frame received in buffer 0 restarts TIMER; one in another does not.
TEST(flexcan_timer_sync_restarts_the_timer_at_a_frame_in_buffer_0) {
    const Frame sync = data_frame(0x0AA);
    Rig r({}, kControl | 0x0020);
    r.arm(0, 0x0AA);
    r.arm(5, 0x0AB);
    r.at_us(1000);
    r.deliver(data_frame(0x0AB));
    r.at_us(2000);
    CHECK_EQ(r.code(5), 2u);
    CHECK_EQ(r.timer(), 1000u);
    r.deliver(sync);
    r.at_us(2000 + double(frame_bits(sync).valid_for_receiver()) * kBitUs + 100);
    CHECK_EQ(r.code(0), 2u);
    CHECK_EQ(r.timer(), 50u);
}

// ---- the other transmitters

namespace {

struct Adapter final : CanNode {
    CanTransmitter transmitter;
    sim::common::CanSenderQueue queue = sim::common::CanSenderQueue::InOrder;
    explicit Adapter(CanTransmitter t) : transmitter(t) {
    }
    bool receive(const sim::common::CanFrame&, const CanNode&, uint64_t) override {
        return false;
    }
    CanTransmitter transmitter_of(const sim::common::CanFrame&) const override {
        return transmitter;
    }
    sim::common::CanSenderQueue sender_queue() const override {
        return queue;
    }
};

}  // namespace

// One error counter per id for a node that stands in for several, one for a node that is a single controller, and one
// per ECU it names. A transmitter whose frames are destroyed 32 times goes bus off, and they stop.
TEST(flexcan_other_transmitters_count_their_errors) {
    const BusFault fault = disturbed(0.020, 0.040, BusErrorKind::Form);
    const auto errors = [&](std::vector<std::pair<CanTransmitter, uint32_t>> frames) {
        Rig r({fault});
        Adapter node({});
        r.bus.attach(node);
        r.at_us(1000);
        for (uint32_t id = 0x100; id < 0x128; id++) {  // 40 other ids before, all received
            r.deliver(data_frame(id));
        }
        r.at_us(20'100);
        for (const auto& [transmitter, id] : frames) {
            node.transmitter = transmitter;
            r.bus.send(node, to_bus(data_frame(id)), r.host.t);
        }
        r.at_us(40'000);
        return r.can.statistics().rx_errors;
    };
    using Kind = CanTransmitter::Kind;
    CHECK_EQ(errors({{{Kind::PerId, 0}, 0x300}}), 32u);
    CHECK_EQ(errors({{{Kind::PerId, 0}, 0x300}, {{Kind::PerId, 0}, 0x301}}), 64u);
    CHECK_EQ(errors({{{Kind::Ecu, 1}, 0x300}, {{Kind::Ecu, 1}, 0x301}}), 32u);
    CHECK_EQ(errors({{{Kind::Ecu, 1}, 0x300}, {{Kind::Ecu, 2}, 0x301}}), 64u);
    CHECK_EQ(errors({{{Kind::Node, 0}, 0x300}, {{Kind::Node, 0}, 0x301}}), 32u);
}

// Bus off, it is not heard until it has recovered.
TEST(flexcan_a_transmitter_that_is_bus_off_is_silent) {
    Rig r({disturbed(0.020, 0.022, BusErrorKind::Form)});
    r.at_us(20'000);
    CHECK(r.deliver(data_frame(0x300)));
    r.at_us(22'100);
    CHECK_EQ(r.can.statistics().rx_errors, 32u);
    CHECK(!r.deliver(data_frame(0x300)));
    CHECK(r.deliver(data_frame(0x301)));  // another
    r.at_us(26'000);
    CHECK(r.deliver(data_frame(0x300)));
}

// A node with a buffer per id replaces its waiting frame; one with a queue, as a real adapter, loses none.
TEST(flexcan_the_senders_queue_decides_what_waits) {
    using sim::common::CanSenderQueue;
    for (const CanSenderQueue queue : {CanSenderQueue::OneFramePerId, CanSenderQueue::InOrder}) {
        Rig r;
        Adapter node({CanTransmitter::Kind::Node, 0});
        node.queue = queue;
        r.bus.attach(node);
        for (const uint32_t mb : {5u, 6u, 7u}) {
            r.arm(mb, 0x0AA);
        }
        r.at_us(100);
        for (const uint8_t tag : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
            r.bus.send(node, to_bus(data_frame(0x0AA, {tag})), r.host.t);
        }
        r.at_us(2000);
        const std::vector<uint32_t> tags{r.word0(5) >> 24, r.word0(6) >> 24, r.word0(7) >> 24};
        CHECK(tags == (queue == CanSenderQueue::InOrder ? std::vector<uint32_t>{1, 2, 3}
                                                        : std::vector<uint32_t>{1, 3, 0}));
    }
}

// In order across ids too: a queue's later frame does not pass the one before it, though its id would win.
TEST(flexcan_a_queue_keeps_its_order_across_ids) {
    Rig r;
    Adapter node({CanTransmitter::Kind::Node, 0});
    r.bus.attach(node);
    r.arm(5, 0x050);
    r.arm(6, 0x300);
    r.arm(7, 0x100);
    r.arm(8, 0x200);
    r.at_us(100);
    r.deliver(data_frame(0x7F0));  // holds the bus
    r.bus.send(node, to_bus(data_frame(0x300)), r.host.t);
    r.bus.send(node, to_bus(data_frame(0x100)), r.host.t);
    r.deliver(data_frame(0x200));  // another node's, which wins against 0x300 but not against 0x100
    r.deliver(data_frame(0x050));
    r.at_us(5000);
    CHECK(r.stamp(5) < r.stamp(8) && r.stamp(8) < r.stamp(6) && r.stamp(6) < r.stamp(7));
}

// A host that sends faster than the bus carries loses frames; it does not fill the memory.
// What the bus itself does: a frame for every node but its sender, in the order they were attached, after the tap.
TEST(flexcan_the_bus_delivers_through_its_tap) {
    struct Node final : CanNode {
        std::vector<uint32_t> heard;
        bool takes = false;
        bool receive(const sim::common::CanFrame& frame, const CanNode&, uint64_t) override {
            heard.push_back(frame.id);
            return takes;
        }
    };
    Node a;
    Node b;
    Node c;
    CanBus bus;
    for (Node* node : {&a, &b, &c}) {
        bus.attach(*node);
    }
    CHECK(!bus.send(a, to_bus(data_frame(0x123)), 0));  // nobody takes it
    c.takes = true;
    CHECK(bus.send(b, to_bus(data_frame(0x123)), 0));
    CHECK_EQ(a.heard.size(), 1u);
    CHECK_EQ(b.heard.size(), 1u);
    CHECK_EQ(c.heard.size(), 2u);

    uint64_t tapped_at = 0;
    bus.tap = [&](sim::common::CanFrame& frame, uint64_t now) {
        tapped_at = now;
        frame.id ^= 1;
        return frame.id != 0x1FF;
    };
    CHECK(bus.send(a, to_bus(data_frame(0x123)), 9));
    CHECK_EQ(tapped_at, 9u);
    CHECK_EQ(c.heard.back(), 0x122u);
    CHECK(!bus.send(a, to_bus(data_frame(0x1FE)), 10));  // dropped
    CHECK_EQ(c.heard.size(), 3u);
}

TEST(flexcan_the_queue_has_an_end) {
    Rig r;
    Adapter node({CanTransmitter::Kind::Node, 0});
    r.bus.attach(node);
    r.at_us(100);
    size_t accepted = 0;
    for (int k = 0; k < 3000; k++) {
        if (r.bus.send(node, to_bus(data_frame(0x0AA)), r.host.t)) {
            accepted++;
        }
    }
    CHECK_EQ(accepted, FlexCan::kMaxQueuedFrames + 1);  // and the one on the bus
    CHECK_EQ(r.can.statistics().dropped, 3000 - accepted);
    r.at_us(1'000'000);
    CHECK(r.deliver(data_frame(0x0AA)));
}
