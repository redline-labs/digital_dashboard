// The message buffers: matching and masks, the lock and the serial message buffer (SMB), overrun, own and remote
// frames, and when a transmit request moves out.
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <vector>

#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "rig.h"

using namespace flexcan_test;

namespace {

// Frames of id 0x0AA told apart by their first byte.
struct Receiver : Rig {
    double at = kRequestUs;
    Receiver() {
        at_us(at);
    }
    explicit Receiver(std::initializer_list<uint32_t> buffers) : Receiver() {
        for (const uint32_t mb : buffers) {
            arm(mb, 0x0AA);
        }
    }
    // to the end of its time on the bus
    void send(uint8_t tag) {
        CHECK(deliver(tagged(tag)));
        at += 300;
        at_us(at);
    }
    static Frame tagged(uint8_t tag) {
        return data_frame(0x0AA, {tag, 0, 0, 0, 0, 0, 0, 0});
    }
    uint32_t tag(uint32_t mb) {
        return word0(mb) >> 24;
    }
    const FlexCan::Statistics& counts() const {
        return can.statistics();
    }
};

}  // namespace

TEST(flexcan_sends_and_receives) {
    Rig r;
    r.load(1, 0x1A0, 0x12340000);
    r.write(Rig::cs(1), 2, 0x0C02);
    CHECK_EQ(r.sent.size(), 0u);  // on the bus
    CHECK_EQ(r.code(1), 0xCu);
    r.at_us(400);
    CHECK(r.sent == std::vector<Frame>{data_frame(0x1A0, {0x12, 0x34})});
    CHECK_EQ(r.code(1), 8u);
    CHECK_EQ(r.flags(), 2u);

    r.arm(5, 0x0AA);
    CHECK(r.deliver(data_frame(0x0AA, {1, 2, 3, 4, 5, 6, 7, 8})));
    r.at_us(800);
    CHECK_EQ(r.read(Rig::cs(5), 2), 0x0208u);  // FULL, eight bytes
    CHECK_EQ(r.read(Rig::cs(5) + 8, 4), 0x01020304u);
    CHECK_EQ(r.read(Rig::cs(5) + 15, 1), 8u);
    CHECK_EQ(r.flags() & 0x20, 0x20u);
}

// Bytes no CAN 2.0 frame can hold do not reach the CS word's other fields, and frames it cannot be are not received.
TEST(flexcan_malformed_frames_do_no_harm) {
    Rig r;
    r.arm(5, 0x0AA);
    r.arm(6, 0x000);
    r.at_us(kRequestUs);
    const auto send = [&](auto change) {
        sim::common::CanFrame f = to_bus(data_frame(0x0AA));
        change(f);
        return r.bus.send(r.tester, f, r.host.t);
    };
    CHECK(!send([](auto& f) { f.isFD = true; }));
    CHECK(!send([](auto& f) { f.isError = true; }));
    CHECK(!send([](auto& f) { f.id = 0x8AA; }));  // its low 11 bits match
    CHECK(!send([](auto& f) { f.id = 0xFFFFFFFF; f.isExtended = true; }));
    r.at_us(2000);
    CHECK_EQ(r.flags(), 0u);
    CHECK(send([](auto& f) { f.len = 0xC8; }));
    r.at_us(3000);
    CHECK_EQ(r.read(Rig::cs(5) + 1, 1), 8u);
}

// ---- the lock

// Manual, 22.4.4.3: a CS read locks the buffer; a matching frame waits in the SMB, the last one only, and moves in when
// TIMER or another buffer's CS is read.
TEST(flexcan_a_locked_buffer_holds_the_frame_until_the_release) {
    Receiver r{5};
    r.send(1);
    CHECK_EQ(r.take(5), 2u);
    r.send(2);
    CHECK_EQ(r.tag(5), 1u);
    CHECK_EQ(r.counts().received, 1u);
    r.release();
    CHECK_EQ(r.tag(5), 2u);
    CHECK_EQ(r.counts().received, 2u);
    CHECK_EQ(r.counts().overrun, 0u);

    r.take(5);
    r.send(3);
    r.send(4);
    CHECK_EQ(r.counts().dropped, 1u);
    r.release();
    CHECK_EQ(r.tag(5), 4u);
}

TEST(flexcan_reading_another_buffers_cs_releases) {
    // any other: a transmit, an inactive, an empty and a full one
    for (const uint32_t cs_byte : {0x08u, 0x00u, 0x04u, 0x02u}) {
        Receiver r{5};
        r.write(Rig::cs(7) + 4, 4, 0x0ABu << 18);
        r.set_code(7, cs_byte);
        r.send(1);
        CHECK_EQ(r.take(5), 2u);
        for (uint8_t tag = 2; tag <= 9; tag++) {
            r.send(tag);
        }
        r.take(5);  // the same buffer keeps the lock
        CHECK_EQ(r.tag(5), 1u);
        CHECK_EQ(r.counts().dropped, 7u);
        r.take(7);
        CHECK_EQ(r.tag(5), 9u);
        CHECK_EQ(r.take(5), 2u);
        CHECK_EQ(r.counts().received, 2u);
    }
}

// Measured: a release while another matching frame is past the start of its CRC field moves the waiting frame in when
// that one is valid, and that one a bit time later, over it. Earlier in the frame the waiting one moves in at once, with
// the time stamp of the frame on the bus.
TEST(flexcan_a_release_late_in_a_matching_frame_waits_for_its_end) {
    const Frame third = Receiver::tagged(3);
    for (const bool late : {false, true}) {
        Receiver r{5};
        r.send(1);
        r.take(5);
        r.send(2);
        r.deliver(third);
        const double start = r.at;
        const double valid = start + double(frame_bits(third).valid_for_receiver()) * kBitUs;
        r.at_us(late ? valid - 3 * kBitUs : start + 40 * kBitUs);
        const uint32_t timer = r.read(0x08, 4);  // the release
        if (late) {
            CHECK_EQ(r.tag(5), 1u);
            r.at_us(valid + 0.5 * kBitUs);
            CHECK_EQ(r.tag(5), 2u);
            r.at_us(valid + 10 * kBitUs);
            CHECK_EQ(r.tag(5), 3u);
            CHECK_EQ(r.counts().dropped, 0u);
            CHECK_EQ(r.counts().overrun, 1u);
            CHECK_EQ(r.code(5), 6u);
        } else {
            CHECK_EQ(r.tag(5), 2u);
            CHECK_EQ(timer - r.stamp(5), 38u);  // its identifier starts two bits in
        }
    }
}

TEST(flexcan_a_cs_write_to_the_locked_buffer_drops_the_held_frame) {
    Receiver r{5};
    r.send(1);
    r.take(5);
    r.send(2);
    r.write(Rig::cs(5), 2, 0x0400);
    r.release();
    CHECK_EQ(r.tag(5), 1u);
    CHECK_EQ(r.counts().dropped, 1u);
    CHECK_EQ(r.counts().received, 1u);
}

// ---- overrun

// Manual, table 22-5: a frame over one the CPU has not read makes the buffer OVERRUN; after a read the next leaves it
// FULL, re-armed or not.
TEST(flexcan_overrun_follows_the_unread_frame) {
    Receiver r{5};
    r.send(1);
    r.send(2);
    r.send(3);
    CHECK_EQ(r.counts().overrun, 2u);
    CHECK_EQ(r.take(5), 6u);
    r.release();
    r.send(4);
    CHECK_EQ(r.take(5), 2u);
    r.release();
    r.send(5);
    CHECK_EQ(r.counts().overrun, 2u);
    r.send(6);
    CHECK_EQ(r.counts().overrun, 3u);
    CHECK_EQ(r.take(5), 6u);
    r.release();
    r.write(Rig::cs(5), 2, 0x0400);
    r.send(7);
    CHECK_EQ(r.take(5), 2u);
}

TEST(flexcan_overrun_ignores_a_cleared_flag) {
    Receiver r{5};
    r.send(1);
    r.clear_flags(1u << 5);
    r.send(2);
    CHECK_EQ(r.counts().overrun, 1u);
}

TEST(flexcan_reports_each_frame_the_cpu_takes_once) {
    Receiver r{5};
    std::vector<FlexCan::Taken> taken;
    r.can.on_taken = [&](const FlexCan::Taken& t) { taken.push_back(t); };
    const uint64_t first_sent = r.host.t;
    r.send(1);
    r.take(5);
    r.take(5);
    r.release();
    CHECK_EQ(taken.size(), 1u);
    CHECK(taken.at(0).frame == Receiver::tagged(1));
    CHECK_EQ(taken.at(0).buffer, 5u);
    CHECK_EQ(taken.at(0).sent, first_sent);
    CHECK(taken.at(0).time > first_sent);

    r.send(2);  // overwritten before it was read
    r.send(3);
    CHECK_EQ(r.take(5), 6u);
    CHECK_EQ(taken.size(), 2u);
    CHECK_EQ(taken.at(1).frame.data[0], 3);

    const uint64_t held_sent = r.host.t;
    r.send(4);  // waits in the SMB
    CHECK_EQ(taken.size(), 2u);
    r.release();
    r.take(5);
    CHECK_EQ(taken.size(), 3u);
    CHECK_EQ(taken.at(2).frame.data[0], 4);
    CHECK_EQ(taken.at(2).sent, held_sent);
    r.release();
    r.take(7);  // holds none
    CHECK_EQ(taken.size(), 3u);
}

// ---- matching

// Measured: a frame goes to the lowest matching buffer that is free, empty or read since its frame; only when none is,
// over the highest. Clearing a flag frees nothing.
TEST(flexcan_a_frame_goes_to_the_lowest_free_matching_buffer) {
    const auto tags = [](Receiver& r) { return std::vector<uint32_t>{r.tag(16), r.tag(17), r.tag(18)}; };
    {
        Receiver r{16, 17, 18};
        for (uint8_t tag = 1; tag <= 4; tag++) {
            r.send(tag);
        }
        CHECK(tags(r) == (std::vector<uint32_t>{1, 2, 4}));
        CHECK_EQ(r.code(17), 2u);
        CHECK_EQ(r.code(18), 6u);
        CHECK_EQ(r.counts().overrun, 1u);
    }
    enum class Freed { ByRead, ByArming, Not };
    for (const Freed freed : {Freed::ByRead, Freed::ByArming, Freed::Not}) {
        Receiver r{16, 17, 18};
        r.send(1);
        switch (freed) {
            case Freed::ByRead:
                r.take(16);
                r.release();
                break;
            case Freed::ByArming:
                r.write(Rig::cs(16), 2, 0x0400);
                break;
            case Freed::Not:
                r.clear_flags(1u << 16);
                break;
        }
        r.send(2);
        r.send(3);
        CHECK(tags(r) == (freed == Freed::Not ? std::vector<uint32_t>{1, 2, 3} : std::vector<uint32_t>{2, 3, 0}));
        CHECK_EQ(r.counts().overrun, 0u);
    }
}

// Measured: the buffers are matched at the start of the frame's CRC field. One armed later misses the frame, unless it
// was receiving already.
TEST(flexcan_a_buffer_armed_after_the_crc_field_started_misses_the_frame) {
    const Frame frame = data_frame(0x0AA, std::vector<uint8_t>(8, 0x55));
    const auto code_when_armed = [&](double bits_after_crc_start, uint32_t code_before) {
        Rig r;
        r.write(Rig::cs(5) + 4, 4, 0x0AAu << 18);
        r.set_code(5, code_before);
        r.at_us(1000);
        r.deliver(frame);
        r.at_us(1000 + (double(frame_bits(frame).to_crc_field) + bits_after_crc_start) * kBitUs);
        r.write(Rig::cs(5), 2, 0x0400);
        r.at_us(2000);
        return r.code(5);
    };
    CHECK_EQ(code_when_armed(-0.5, 0x0), 2u);
    CHECK_EQ(code_when_armed(0.5, 0x0), 4u);
    CHECK_EQ(code_when_armed(10, 0x0), 4u);
    CHECK_EQ(code_when_armed(0.5, 0x8), 4u);  // from a transmit buffer
    CHECK_EQ(code_when_armed(0.5, 0x4), 2u);
}

// Measured: MAXMB above the buffer count works as the last buffer, where the manual says the module stops.
TEST(flexcan_maxmb_above_the_buffer_count_works_as_the_last_buffer) {
    const auto flags_with = [](uint32_t maxmb, uint32_t tx_mb) {
        Rig r({}, kControl | 0x1000, k32Buffers);  // loop back
        r.set_maxmb(maxmb);
        r.arm(17, 0x7C0);
        r.request(tx_mb, 0x7C0, 4);
        r.at_us(1000);
        CHECK_EQ(r.read(0x02, 2), maxmb);
        return r.flags();
    };
    for (const uint32_t maxmb : {31u, 32u, 33u, 40u, 63u}) {
        CHECK_EQ(flags_with(maxmb, 16), (1u << 16) | (1u << 17));
    }
    CHECK_EQ(flags_with(63, 31), (1u << 31) | (1u << 17));
    CHECK_EQ(flags_with(16, 16), 1u << 16);  // and 17 is out of use below it
}

// Manual, 22.3.3.4: without individual masks the global one serves all buffers but 14 and 15, which have their own.
TEST(flexcan_buffers_14_and_15_use_their_own_masks) {
    Rig r;
    r.set_mcr(0x5000);
    r.at_us(10);
    r.write(0x10, 4, kExactStandardId);
    r.write(0x14, 4, 0);           // any id
    r.write(0x18, 4, 0x1C000000);  // the id's top three bits
    r.set_mcr(0x0000);
    r.arm(13, 0x100);
    r.arm(14, 0x200);
    r.arm(15, 0x300);
    double t = 100;
    const auto deliver = [&](uint32_t id) {
        r.at_us(t);
        r.deliver(data_frame(id));
        t += 300;
        r.at_us(t);
    };
    const auto id_in = [&](uint32_t mb) { return r.read(Rig::cs(mb) + 4, 4) >> 18; };
    deliver(0x100);
    CHECK_EQ(r.code(13), 2u);
    deliver(0x123);
    CHECK_EQ(r.code(14), 2u);
    CHECK_EQ(id_in(14), 0x123u);
    r.set_code(14, 0);
    deliver(0x3FF);
    CHECK_EQ(id_in(15), 0x3FFu);
    CHECK_EQ(r.can.statistics().dropped, 0u);
    deliver(0x7FF);
    CHECK_EQ(r.can.statistics().dropped, 1u);
}

// Measured: the individual masks read 0 and ignore writes except in freeze.
TEST(flexcan_individual_masks_answer_only_in_freeze) {
    constexpr uint32_t kMask20 = 0x880 + 4 * 20;
    Rig r;
    r.write(kMask20, 4, 0x0A5A5A54);
    CHECK_EQ(r.read(kMask20, 4), 0u);
    r.set_mcr(kFreeze);
    r.at_us(10);
    CHECK_EQ(r.read(kMask20, 4), 0x1FFFFFFFu);
    r.write(kMask20, 4, 0x0B6B6B64);
    CHECK_EQ(r.read(kMask20, 4), 0x0B6B6B64u);
    r.set_mcr(kDisable);
    CHECK(r.mcr() & kDisableAck);
    CHECK_EQ(r.read(kMask20, 4), 0u);
    r.write(kMask20, 4, 0x0A5A5A54);
    r.set_mcr(kFreeze);
    r.at_us(20);
    CHECK_EQ(r.read(kMask20, 4), 0x0B6B6B64u);
}

// Manual, 22.3.2: a buffer with IDE takes extended frames only, on all 29 bits, one without standard ones.
TEST(flexcan_extended_frames) {
    constexpr uint32_t kId = 0x12345678;
    Rig r;
    r.write(Rig::cs(5) + 4, 4, kId);
    r.write(Rig::cs(5), 2, 0x0420);
    r.deliver(data_frame(kId >> 18));
    r.at_us(1000);
    CHECK_EQ(r.code(5), 4u);
    Frame f = data_frame(kId, {0x5A, 0, 0, 0, 0, 0, 0, 0});
    f.extended = true;
    r.deliver(f);
    r.at_us(2000);
    CHECK_EQ(r.read(Rig::cs(5), 2), 0x0268u);  // FULL, SRR, IDE, no RTR
    CHECK_EQ(r.read(Rig::cs(5) + 4, 4), kId);
    CHECK_EQ(r.word0(5), 0x5A000000u);

    r.write(Rig::cs(1) + 4, 4, 0x01ABCDEF);
    r.write(Rig::cs(1), 2, 0x0C68);
    r.at_us(3000);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK(r.sent.at(0).extended);
    CHECK_EQ(r.sent.at(0).id, 0x01ABCDEFu);
}

// ---- own and remote frames

// Manual, 22.4.3.2: the module receives its own acknowledged frame into a matching buffer. Measured: a bit before the
// transmit flag, with the same time stamp.
TEST(flexcan_own_frames_reach_a_matching_receive_buffer) {
    Rig r;
    r.arm(5, 0x1A0);
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    std::optional<double> received;
    std::optional<double> flagged;
    for (double t = kRequestUs; t < 1000 && !flagged; t += 0.1) {
        r.at_us(t);
        if (!received && (r.flags() & 0x20)) {
            received = t;
        }
        if (r.flags() & 0x02) {
            flagged = t;
        }
    }
    CHECK(received && flagged);
    const double apart = flagged.value_or(0) - received.value_or(0);
    CHECK(apart >= 1.8 && apart <= 2.2);
    CHECK_EQ(r.stamp(5), r.stamp(1));
    CHECK_EQ(r.sent.size(), 1u);

    Rig open({wire_fault(BusFault::Mode::Open, 0, 1)});
    open.arm(5, 0x1A0);
    open.at_us(10);
    open.request(1, 0x1A0);
    open.at_us(1000);
    CHECK_EQ(open.code(1), 0xCu);
    CHECK_EQ(open.code(5), 4u);
}

// Manual, 22.4.5.1: a remote frame matches a CODE 0xA buffer by its whole id, which sends its data and waits again. One
// no buffer answers is stored nowhere.
TEST(flexcan_a_remote_frame_is_answered) {
    Rig r;
    r.arm(5, 0x123);
    r.load(4, 0x123, 0xCAFE0000);
    r.write(Rig::cs(4), 2, 0x0A02);
    r.at_us(10);
    Frame request = data_frame(0x124, {});
    request.remote = true;
    r.deliver(request);
    r.at_us(500);
    CHECK(r.sent.empty());
    request.id = 0x123;
    r.deliver(request);
    r.at_us(650);
    CHECK_EQ(r.code(5), 4u);
    CHECK_EQ(r.code(4), 0xEu);
    r.at_us(1500);
    CHECK(r.sent == std::vector<Frame>{data_frame(0x123, {0xCA, 0xFE})});
    CHECK_EQ(r.code(4), 0xAu);
    CHECK_EQ(r.flags() & 0x10, 0x10u);
    CHECK_EQ(r.code(5), 2u);  // its own answer
}

// The answer is requested at the remote frame's end, however late the module is looked at.
TEST(flexcan_an_answer_takes_part_from_the_remote_frames_end) {
    std::array<uint32_t, 2> stamps{};
    for (const bool watched : {false, true}) {
        Rig r;
        r.load(4, 0x123);
        r.write(Rig::cs(4), 2, 0x0A08);
        r.at_us(100);
        Frame request = data_frame(0x123, {});
        request.remote = true;
        r.deliver(request);
        r.at_us(110);
        r.request(10, 0x050);
        r.deliver(data_frame(0x200));
        for (double t = 111; watched && t < 3000; t++) {
            r.at_us(t);
        }
        r.at_us(3000);
        CHECK_EQ(r.sent.size(), 2u);
        stamps[watched] = r.stamp(4);
    }
    CHECK_EQ(stamps[0], stamps[1]);
}

// ---- moving out

// A pending request written again after the next frame was chosen is still the one made before it.
TEST(flexcan_a_request_written_again_keeps_its_place) {
    Rig r({}, k500k);
    r.at_us(1000);
    r.request(18, 0x740);
    r.request(17, 0x760);
    r.request(19, 0x770);
    r.at_us(1000 + 205);
    r.set_code(17, 0xC);
    r.at_us(3000);
    CHECK_EQ(r.sent.size(), 3u);
    CHECK_EQ(r.sent.at(1).id, 0x760u);
}

TEST(flexcan_the_lower_buffer_of_equal_frames_goes_first) {
    Rig r({}, k500k);
    r.load(9, 0x1A0, 0x99000000);
    r.load(3, 0x1A0, 0x33000000);
    r.at_us(100);
    r.deliver(data_frame(0x050));
    r.request(9, 0x1A0);
    r.request(3, 0x1A0);
    r.at_us(2000);
    CHECK_EQ(r.sent.size(), 2u);
    CHECK_EQ(r.sent.at(0).data[0], 0x33);
}

// Manual, 22.4.2.1: once a frame has moved out, a write of its CS word no longer stops it, and only keeps it from
// setting the CODE and the flag. A buffer armed again meanwhile is a new request.
TEST(flexcan_a_frame_on_the_bus_is_sent_as_it_moved_out) {
    const double frame_us = bus_us(data_frame(0x1A0));
    for (const bool again : {true, false}) {
        Rig r;
        r.load(1, 0x1A0, 0x11000000);
        r.at_us(10);
        r.request(1, 0x1A0);
        r.at_us(10 + frame_us / 2);
        r.write(Rig::cs(1), 2, 0x0808);
        if (again) {
            r.write(Rig::cs(1) + 8, 4, 0x22000000);
            r.write(Rig::cs(1), 2, 0x0C08);
        }
        r.at_us(10 + frame_us + 25);
        CHECK_EQ(r.sent.size(), 1u);
        CHECK_EQ(r.sent.at(0).data[0], 0x11);
        CHECK_EQ(r.code(1), again ? 0xCu : 8u);
        CHECK_EQ(r.flags(), 0u);
        r.at_us(10 + 3 * frame_us);
        CHECK_EQ(r.sent.size(), again ? 2u : 1u);
        CHECK_EQ(r.sent.back().data[0], again ? 0x22 : 0x11);
        CHECK_EQ(r.flags(), again ? 2u : 0u);
    }
}

// Measured on an idle bus: a request moves out within about 70 cycles of 80 MHz with 32 buffers in use and 70..125 with
// 64. CODE 8 before that cancels it.
TEST(flexcan_an_idle_request_moves_out_after_the_scan_of_the_buffers) {
    const auto frames_sent = [](const Variant& variant, double cancelled_after_cycles) {
        Rig r({}, k500k, variant);
        r.set_maxmb(63);  // (no more than there are is scanned)
        r.at_us(100);
        r.request(16, 0x750);
        r.at_us(100 + cancelled_after_cycles / 80);
        r.set_code(16, 0x08);
        r.at_us(1000);
        CHECK_EQ(r.code(16), 8u);
        CHECK_EQ(r.flags(), 0u);
        return r.sent.size();
    };
    CHECK_EQ(frames_sent(k32Buffers, 40), 0u);
    CHECK_EQ(frames_sent(k32Buffers, 70), 1u);
    CHECK_EQ(frames_sent(k64Buffers, 70), 0u);
    CHECK_EQ(frames_sent(k64Buffers, 125), 1u);
}

// Measured, by id and by number (LBUF): the frame after the one on the bus is chosen two bits before that one's CRC
// field. A better one armed 200 us after the first's request still goes second, one armed at 202 us third.
TEST(flexcan_the_next_frame_is_chosen_before_the_crc_field) {
    const auto order = [](bool lowest_first, double c_armed_at) {
        Rig r({}, k500k | (lowest_first ? kLowestFirst : 0));
        r.at_us(996);
        r.set_mcr(kFreeze);
        r.at_us(997);
        r.set_mcr(kRun);  // 3 us before the first request: it waits for 11 bit times
        const uint32_t a = 18;
        const uint32_t b = lowest_first ? 19 : 17;
        const uint32_t c = lowest_first ? 17 : 19;
        const auto prepare = [&](uint32_t mb, uint32_t id, uint32_t entry) {
            r.load(mb, id, 0xA0000000 | (entry << 24), 0x5A5A0000 | entry);
            r.write(Rig::cs(mb), 2, 0x0008);
        };
        prepare(a, 0x740, 0);
        prepare(b, 0x760, 1);
        prepare(c, lowest_first ? 0x770 : 0x720, 2);
        r.at_us(1000);
        r.set_code(a, 0xC);
        r.at_us(1020);
        r.set_code(b, 0xC);
        r.at_us(1000 + c_armed_at);
        r.set_code(c, 0xC);
        r.at_us(1254);
        CHECK_EQ(r.sent.size(), 0u);
        r.at_us(1256);
        CHECK_EQ(r.sent.size(), 1u);
        r.at_us(3000);
        std::vector<uint32_t> ids;
        for (const Frame& f : r.sent) {
            ids.push_back(f.id);
        }
        return ids;
    };
    for (const bool lowest_first : {false, true}) {
        const uint32_t c = lowest_first ? 0x770 : 0x720;
        CHECK(order(lowest_first, 200) == (std::vector<uint32_t>{0x740, c, 0x760}));
        CHECK(order(lowest_first, 202) == (std::vector<uint32_t>{0x740, 0x760, c}));
    }
}

// Measured: a frame waiting behind another can be cancelled or replaced up to 210 us after its request; from 230 us on
// it has moved out.
TEST(flexcan_a_waiting_frame_moves_out_at_the_end_of_the_frame_before_it) {
    const auto first_bytes = [](double written_after, bool again) {
        Rig r({}, k500k);
        r.load(17, 0x700, 0x33333333);
        r.load(16, 0x750, 0x11111111);
        r.at_us(1000);
        r.write(Rig::cs(17), 2, 0x0C08);
        r.at_us(1010);
        r.write(Rig::cs(16), 2, 0x0C08);
        r.at_us(1010 + written_after);
        if (again) {
            r.write(Rig::cs(16) + 8, 4, 0x22222222);
        }
        r.set_code(16, again ? 0xC : 0x8);
        r.at_us(3000);
        std::vector<uint32_t> bytes;
        for (const Frame& f : r.sent) {
            bytes.push_back(f.data[0]);
        }
        return bytes;
    };
    CHECK(first_bytes(210, false) == (std::vector<uint32_t>{0x33}));
    CHECK(first_bytes(230, false) == (std::vector<uint32_t>{0x33, 0x11}));
    CHECK(first_bytes(210, true) == (std::vector<uint32_t>{0x33, 0x22}));
    CHECK(first_bytes(230, true) == (std::vector<uint32_t>{0x33, 0x11, 0x22}));
}

// The DLC goes out as written, with eight bytes.
TEST(flexcan_a_dlc_above_8_sends_eight_bytes) {
    Rig r;
    std::vector<FlexCan::Sent> sent;
    r.can.on_sent = [&](const FlexCan::Sent& s) { sent.push_back(s); };
    r.load(1, 0x1A0, 0x01020304, 0x05060708);
    r.write(Rig::cs(1), 2, 0x0C0C);
    r.at_us(1000);
    CHECK_EQ(sent.size(), 1u);
    CHECK_EQ(sent.at(0).frame.dlc, 12);
    CHECK_EQ(sent.at(0).buffer, 1u);
    CHECK_EQ(r.sent.at(0).dlc, 8);
    CHECK_EQ(r.sent.at(0).data[7], 0x08);
}

// Only the module sets the odd, BUSY codes: written by software they are reported and inactive.
TEST(flexcan_a_busy_code_written_by_the_cpu_is_reported) {
    std::ostringstream text;
    const std::shared_ptr<spdlog::logger> previous = spdlog::default_logger();
    spdlog::set_default_logger(
        std::make_shared<spdlog::logger>("capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(text)));
    Rig r;
    r.write(Rig::cs(1), 4, 0x5555'5555);  // (a RAM test's words are not)
    r.write(Rig::cs(1), 4, 0xAAAA'AAAA);
    CHECK(text.str().find("BUSY") == std::string::npos);
    r.set_code(1, 0x03);
    CHECK(text.str().find("BUSY") != std::string::npos);
    r.at_us(1000);
    CHECK(r.sent.empty());
    spdlog::set_default_logger(previous);
}
