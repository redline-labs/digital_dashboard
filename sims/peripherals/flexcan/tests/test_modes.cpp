// The registers and the module's modes: reset, freeze, disable, soft reset, TIMER, the wake-up and the other
// interrupts, and the controller's own faults in them.
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <vector>

#include "rig.h"

using namespace flexcan_test;

namespace {

constexpr double kForever = std::numeric_limits<double>::infinity();

// The MPC5554's: a line for each of the first 16 buffers, no individual masks, enabled out of reset.
constexpr auto kManyGroups = [] {
    std::array<BufferGroup, 18> groups{};
    for (uint8_t k = 0; k < 16; k++) {
        groups[k] = {k, 1};
    }
    groups[16] = {16, 16};
    groups[17] = {32, 32};
    return groups;
}();
constexpr Variant kManyLines{.buffers = 64,
                             .mcr_out_of_reset = 0x5980,
                             .mcr_bits = sim::peripherals::flexcan::Mcr::kBase,
                             .mcr_fixed = 0x0080,
                             .groups = kManyGroups};
static_assert(is_sound(kManyLines) && !kManyLines.has_individual_masks());

constexpr Variant with(Variant v, auto change) {
    change(v);
    return v;
}
constexpr BufferGroup kGap[] = {{0, 16}, {17, 47}};
constexpr BufferGroup kOverlap[] = {{0, 32}, {31, 33}};
constexpr BufferGroup kEmptyGroup[] = {{0, 64}, {64, 0}};
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.groups = kGap; })));
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.groups = kOverlap; })));
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.groups = kEmptyGroup; })));
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.groups = kOneGroupOf32; })));
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.mcr_out_of_reset = 0x5890; })));  // acknowledges no request
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.mcr_out_of_reset = 0x0001; })));  // running
static_assert(!is_sound(with(k64Buffers, [](Variant& v) { v.mcr_bits &= ~0x0200u; })));       // no soft reset
static_assert(!is_sound(with(kManyLines, [](Variant& v) { v.mcr_out_of_reset = 0x5900; })));  // a fixed bit clear

bool throws(auto action) {
    try {
        action();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

bool frozen(Bare& r) {
    return (r.mcr() & (kFreezeAck | kNotReady)) == (kFreezeAck | kNotReady);
}
bool disabled(Bare& r) {
    return (r.mcr() & kDisableAck) != 0;
}

}  // namespace

// ---- out of reset

TEST(flexcan_out_of_reset_is_the_variants) {
    Bare off;
    CHECK_EQ(off.mcr(), 0xD890u);  // disabled, FRZ and HALT set
    off.set_mcr(0x5000);           // enabled: frozen, which FRZACK only shows now
    CHECK_EQ(off.mcr() & (kDisableAck | kFreezeAck), kFreezeAck);

    Bare on(kManyLines);
    CHECK_EQ(on.read(0x00, 4), 0x5980000Fu);
}

// As a boot loader before the simulated program left it.
TEST(flexcan_out_of_reset_as_the_board_says) {
    Bare r;
    r.can.set_mcr_out_of_reset(0x5980);
    CHECK_EQ(r.mcr(), 0x5980u);
    r.set_mcr(kRun);
    r.can.reset();
    CHECK_EQ(r.mcr(), 0x5980u);
    CHECK(throws([&] { r.can.set_mcr_out_of_reset(0x0001); }));  // running
    r.can.reset();
    CHECK_EQ(r.mcr(), 0x5980u);
}

TEST(flexcan_mcr_bits_a_part_does_not_have_read_as_built) {
    Bare r(kManyLines);
    r.set_mcr(0xFFFF & ~kSoftReset);
    CHECK_EQ(r.mcr() & 0x04EF, 0x0080u);  // the fixed bit alone: no BCC, no wake-up, no doze
    r.set_mcr(0);
    CHECK_EQ(r.mcr(), 0x0080u);
}

// Manual, 22.3.3.4: the global masks come out of reset with every bit checked and keep their value through a soft reset.
TEST(flexcan_masks_reset_to_every_bit_checked) {
    Bare r;
    for (const uint32_t mask : {0x10u, 0x14u, 0x18u}) {
        CHECK_EQ(r.read(mask, 4), 0x1FFFFFFFu);
    }
    CHECK_EQ(r.read(0x880, 4), 0u);
    r.set_mcr(0x5000);
    r.write(0x14, 4, kExactStandardId);
    r.set_mcr(0x5000 | kSoftReset);
    CHECK_EQ(r.mcr() & kSoftReset, 0u);
    CHECK_EQ(r.read(0x10, 4), 0x1FFFFFFFu);
    CHECK_EQ(r.read(0x14, 4), kExactStandardId);
}

TEST(flexcan_refuses_a_clock_of_zero) {
    CHECK(throws([] { FlexCan("can", k64Buffers, {.tick_hz = 0, .system_hz = 1, .oscillator_hz = 1}); }));
    CHECK(throws([] { FlexCan("can", k64Buffers, {.tick_hz = 1, .system_hz = 0, .oscillator_hz = 1}); }));
    CHECK(throws([] { FlexCan("can", k64Buffers, {.tick_hz = 1, .system_hz = 1, .oscillator_hz = 0}); }));
}

// ---- accesses

// What a stray pointer does: no crash, nothing kept outside the map, and an access across two words is two.
TEST(flexcan_accesses_outside_the_map_are_harmless) {
    Rig r;
    for (const uint32_t offset : {0x0Cu, 0x34u, 0x7Cu, 0x480u, 0x87Cu, 0x980u, 0x3FFCu, 0xFFFFFFFCu, 0xFFFFFFFFu}) {
        for (const unsigned size : {1u, 2u, 4u}) {
            r.write(offset, size, 0xFFFFFFFF);
            r.read(offset, size);
            r.can.peek(offset, size);
        }
    }
    CHECK_EQ(r.read(0x0C, 4), 0u);
    CHECK_EQ(r.read(0x480, 4), 0u);
    r.write(Rig::cs(3) + 10, 4, 0x11223344);  // across the data's two words
    CHECK_EQ(r.read(Rig::cs(3) + 8, 4), 0x1122u);
    CHECK_EQ(r.read(Rig::cs(3) + 12, 4), 0x33440000u);
    CHECK_EQ(r.read(Rig::cs(3) + 10, 4), 0x11223344u);
}

// A debugger looking at the module must not change it: reads that clear, lock or release do so for the CPU only.
TEST(flexcan_peek_has_no_side_effects) {
    Rig r({wire_fault(BusFault::Mode::Open, 0, 1)});
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    r.at_us(400);
    CHECK(r.can.peek(0x22, 2) & 0x2000);
    CHECK(r.can.peek(0x22, 2) & 0x2000);
    CHECK(r.esr() & 0x2000);
    CHECK_EQ(r.can.peek(0x22, 2) & 0x2000, 0u);  // the CPU's read cleared ACKERR

    Rig locked;
    locked.arm(5, 0x0AA);
    locked.at_us(kRequestUs);
    locked.deliver(data_frame(0x0AA, {1}));
    locked.at_us(500);
    locked.can.peek(Rig::cs(5), 4);  // takes no lock
    locked.deliver(data_frame(0x0AA, {2}));
    locked.at_us(1000);
    CHECK_EQ(locked.word0(5) >> 24, 2u);
    locked.take(5);
    locked.deliver(data_frame(0x0AA, {3}));
    locked.at_us(1500);
    locked.can.peek(0x08, 4);  // and releases none
    CHECK_EQ(locked.word0(5) >> 24, 2u);
}

// ---- freeze and disable

TEST(flexcan_not_ready_follows_disable_and_freeze) {
    Bare r;
    const auto not_ready = [&] { return (r.mcr() & kNotReady) != 0; };
    CHECK(not_ready());
    r.set_mcr(kRun);
    CHECK(!not_ready());
    r.set_mcr(kRun | kNotReady);  // read-only
    CHECK(!not_ready());
    r.set_mcr(kFreeze);
    r.at_us(3);
    CHECK(not_ready());
    r.set_mcr(kRun);
    CHECK(!not_ready());
    r.set_mcr(kDisable);
    CHECK(not_ready());
    r.set_mcr(kRun);
    CHECK(!not_ready());

    r.can.delay_disable_ack(0, kForever, {.polls = 2});  // it comes with a late acknowledge
    r.set_mcr(kDisable);
    CHECK(!not_ready());
    CHECK(!not_ready());
    CHECK(not_ready());
}

// Measured: from freeze and on an idle bus a disable is acknowledged by a driver's first poll, whatever the bit clock's
// phase, and enabling again too. From freeze FRZACK gives way to MDISACK and comes back once MDIS is cleared.
TEST(flexcan_a_disable_is_acknowledged_at_once_on_an_idle_bus_or_from_freeze) {
    constexpr uint32_t kAcks = kDisableAck | kFreezeAck | kNotReady;
    Rig r;
    double t = 0;
    for (const double phase_us : {0.0, 0.46, 1.26, 1.88}) {
        t += 25 + phase_us;
        r.at_us(t);
        r.set_mcr(kDisable);
        CHECK_EQ(r.mcr() & kAcks, kDisableAck | kNotReady);
        r.set_mcr(kRun);
        CHECK_EQ(r.mcr() & kAcks, 0u);
    }
    r.set_mcr(kFreeze);
    r.at_us(t + 25);
    CHECK_EQ(r.mcr() & kAcks, kFreezeAck | kNotReady);
    r.set_mcr(r.mcr() | 0x8000);
    CHECK_EQ(r.mcr() & kAcks, kDisableAck | kNotReady);
    r.set_mcr(r.mcr() & ~0x8000u);
    CHECK_EQ(r.mcr() & kAcks, kFreezeAck | kNotReady);
    r.set_mcr(kRun);
    CHECK_EQ(r.mcr() & kAcks, 0u);
}

// Measured: on a busy bus a disable waits for the frame, to the end of its intermission: later than a freeze. The
// module serves the frame meanwhile and TIMER counts on; the next frame does not start.
TEST(flexcan_a_disable_waits_for_the_frame_on_the_bus) {
    const Frame other = data_frame(0x0AA);
    Rig r;
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    r.at_us(40);
    r.set_mcr(kDisable);
    const uint32_t timer = r.timer();
    const double end = kRequestUs + kIdleStartUs + bus_us(data_frame(0x1A0));
    r.at_us(end - 12 * kBitUs);
    CHECK(!disabled(r));
    CHECK_EQ(r.code(1), 0xCu);
    r.at_us(end - 1);  // in the intermission: served, still running
    CHECK(!disabled(r));
    CHECK(r.timer() > timer);
    CHECK_EQ(r.code(1), 8u);
    r.at_us(end + 1);
    CHECK(disabled(r));
    CHECK_EQ(r.sent.size(), 1u);

    // another node's frame: it moves in, then the acknowledge
    r.set_mcr(kRun);
    r.arm(5, 0x0AA);
    r.at_us(1000);
    CHECK(r.deliver(other));
    r.at_us(1100);
    r.set_mcr(kDisable);
    r.at_us(1000 + bus_us(other) - 1);
    CHECK(!disabled(r));
    r.at_us(1000 + bus_us(other) + 1);
    CHECK(disabled(r));
    CHECK_EQ(r.code(5), 2u);

    // two back to back: at the end of the first
    r.set_mcr(kRun);
    r.at_us(2000);
    CHECK(r.deliver(other));
    CHECK(r.deliver(data_frame(0x0AB)));
    r.at_us(2100);
    r.set_mcr(kDisable);
    r.at_us(2000 + bus_us(other) - 1);
    CHECK(!disabled(r));
    r.at_us(2000 + bus_us(other) + 1);
    CHECK(disabled(r));
}

// Manual, table 22-7: HALT freezes only with FRZ, and FRZ alone does not.
TEST(flexcan_halt_without_frz_does_not_freeze) {
    Rig r;
    r.set_mcr(0x1001);
    CHECK_EQ(r.mcr() & (kFreezeAck | kNotReady), 0u);
    r.write(0x1C, 4, 50);  // ECR is read-only outside freeze
    CHECK_EQ(r.tec(), 0u);
    r.at_us(10);
    r.request(1, 0x1A0);
    r.at_us(1000);
    CHECK_EQ(r.sent.size(), 1u);
    r.set_mcr(0x4001);
    r.at_us(1003);
    CHECK_EQ(r.mcr() & (kFreezeAck | kNotReady), 0u);
    r.set_mcr(kFreeze);
    r.at_us(1006);
    CHECK(frozen(r));
}

TEST(flexcan_ecr_is_written_once_the_freeze_is_granted) {
    Rig r;
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    r.at_us(100);  // in the data field
    r.set_mcr(kFreeze);
    r.write(0x1C, 4, 50);
    CHECK_EQ(r.tec(), 0u);
    r.at_us(kRequestUs + kIdleStartUs + bus_us(data_frame(0x1A0)) + 1);
    CHECK(frozen(r));
    r.write(0x1C, 4, 50);
    CHECK_EQ(r.tec(), 50u);
}

// Manual, 22.4.6.1: a freeze is not granted until the frame has finished; measured: at its intermission. On an idle
// bus at the bit clock's next boundary, 0.2 us after it, or 0.875 us after the request within a bit time of leaving
// freeze.
TEST(flexcan_freeze_waits_for_the_frame_on_the_bus) {
    const Frame other = data_frame(0x0AA);
    Rig r;
    r.at_us(kRequestUs);
    r.request(1, 0x1A0);
    r.at_us(100);
    r.set_mcr(kFreeze);
    CHECK_EQ(r.mcr() & (kFreezeAck | kNotReady), 0u);
    const double intermission = kRequestUs + kIdleStartUs + bus_us(data_frame(0x1A0)) - 3 * kBitUs;
    r.at_us(intermission - 1);
    CHECK(!frozen(r));
    CHECK_EQ(r.code(1), 0xCu);
    r.at_us(intermission + 1);
    CHECK(frozen(r));
    CHECK_EQ(r.code(1), 8u);
    CHECK_EQ(r.sent.size(), 1u);

    r.set_mcr(kRun);
    r.arm(5, 0x0AA);
    r.at_us(1000);
    CHECK(r.deliver(other));
    r.at_us(1100);
    r.set_mcr(kFreeze);
    CHECK(!frozen(r));
    r.at_us(1000 + bus_us(other));
    CHECK(frozen(r));
    CHECK_EQ(r.code(5), 2u);

    const auto granted_between = [&](double from_us, double until_us) {
        r.at_us(from_us);
        CHECK(!frozen(r));
        r.at_us(until_us);
        CHECK(frozen(r));
        r.set_mcr(kRun);
    };
    r.set_mcr(kRun);
    r.at_us(2000);  // on a boundary
    r.set_mcr(kFreeze);
    granted_between(2000.1, 2000.3);
    r.at_us(2100.2);
    r.set_mcr(kFreeze);
    granted_between(2102.1, 2102.3);
    for (const double phase_us : {0.1, 0.7, 1.3, 1.9}) {
        const double request_us = 2200 + 1000 * phase_us + phase_us;
        r.at_us(request_us - 5);
        r.set_mcr(kFreeze);
        r.at_us(request_us - 0.7);
        r.set_mcr(kRun);
        r.at_us(request_us);
        r.set_mcr(kFreeze);
        granted_between(request_us + 0.85, request_us + 0.9);
    }
}

// Manual, 22.4.6: a stopped module ignores the bus. Errors count nothing, and a frame that began while it was frozen is
// not received though it runs again before the end: it waits for 11 recessive bits first.
TEST(flexcan_a_stopped_module_takes_no_part_in_the_traffic) {
    const Frame f = data_frame(0x0AA);
    Rig r({disturbed(0.001, 0.0011, BusErrorKind::Form)});
    r.arm(5, 0x0AA);
    r.set_mcr(kFreeze);
    r.at_us(1001);
    r.deliver(f);  // destroyed three times, then sent
    r.at_us(1500);
    CHECK_EQ(r.ecr(), 0u);
    CHECK_EQ(r.esr() & 0xFC02, 0u);
    CHECK_EQ(r.code(5), 4u);

    r.at_us(2000);
    r.deliver(f);
    r.at_us(2050);
    r.set_mcr(kRun);
    r.at_us(2500);
    CHECK_EQ(r.code(5), 4u);
    CHECK(r.deliver(f));
    r.at_us(3000);
    CHECK_EQ(r.code(5), 2u);
}

// ---- TIMER

// The low half of the 32-bit register at 0x08; the high one reads 0.
TEST(flexcan_timer_lanes) {
    Bare r;
    r.set_mcr(0x5000);
    r.set_control(k500k);
    r.set_mcr(0x0000);
    r.at_us(0x1234 * kBitUs);
    CHECK_EQ(r.read(0x0A, 2), 0x1234u);
    CHECK_EQ(r.read(0x08, 2), 0u);
    CHECK_EQ(r.read(0x0B, 1), 0x34u);
    CHECK_EQ(r.read(0x08, 4), 0x1234u);
    r.write(0x0B, 1, 0x00);  // merges with the running count
    CHECK_EQ(r.read(0x0A, 2), 0x1200u);
    r.write(0x08, 4, 0xFFFFFFFF);
    CHECK_EQ(r.read(0x08, 4), 0xFFFFu);
    r.at_us(0x1234 * kBitUs + kBitUs);
    CHECK_EQ(r.read(0x08, 4), 0u);  // it wraps
}

// TIMER counts the bit time the bus runs at, also where the tick is no multiple of the bit rate.
// A store of one byte that no read came before: the other holds the running count.
TEST(flexcan_a_timer_byte_store_keeps_the_other_byte) {
    Bare r;
    r.set_mcr(0x5000);
    r.set_control(k500k);
    r.set_mcr(0x0000);
    r.at_us(0x1234 * kBitUs);
    r.write(0x0B, 1, 0x00);
    CHECK_EQ(r.timer(), 0x1200u);
}

TEST(flexcan_bit_time_is_one_value) {
    using sim::peripherals::flexcan::Control;
    static_assert(kClocks.bit_ticks(Control(k500k)) == 480);
    constexpr Clocks kOdd{.tick_hz = 80'250'000, .system_hz = 80'250'000, .oscillator_hz = 8'000'000};
    Bare r(k64Buffers, kOdd);
    r.set_mcr(0x5000);
    r.set_control(0x001B0006);  // 16 clocks of the 8 MHz oscillator: 160.5 ticks
    r.set_mcr(0x0000);
    CHECK_EQ(r.can.bit_ticks(), 161u);
    r.at_ticks(1000 * 161 + 5);
    CHECK_EQ(r.timer(), 1000u);
    // a tick slower than the bus does not divide by zero
    static_assert(Clocks{.tick_hz = 1000, .system_hz = 80'000'000, .oscillator_hz = 1}.bit_ticks(Control(k500k)) == 1);
}

TEST(flexcan_a_new_system_clock_changes_the_bit_rate) {
    Rig r;
    CHECK_EQ(r.can.bit_rate(), 500'000u);
    r.at_us(1000);
    r.can.set_system_clock(40'000'000, r.host.t);
    CHECK_EQ(r.can.bit_rate(), 250'000u);
    CHECK_EQ(r.timer(), 500u);  // the count goes on, at the new rate
    r.at_us(1400);
    CHECK_EQ(r.timer(), 600u);
    CHECK(throws([&] { r.can.set_system_clock(0, r.host.t); }));
    CHECK_EQ(r.can.bit_rate(), 250'000u);

    Rig oscillator({}, 0x001B0006);  // from the oscillator: unmoved
    oscillator.can.set_system_clock(40'000'000, 0);
    CHECK_EQ(oscillator.can.bit_rate(), 500'000u);
    for (const double us : {1000.8, 1001.6, 1002.4, 1003.2}) {  // within its bits: TIMER loses none of them
        oscillator.at_us(us);
        oscillator.can.set_system_clock(us > 1002 ? 80'000'000 : 20'000'000, oscillator.host.t);
    }
    oscillator.at_us(1010.2);
    CHECK_EQ(oscillator.timer(), 505u);
}

// ---- soft reset, and the MCU's

TEST(flexcan_soft_reset_restarts_the_timer) {
    Rig r;
    r.at_us(1000);
    CHECK_EQ(r.timer(), 500u);
    r.set_mcr(kRun | kSoftReset);  // done at once, and the module frozen
    CHECK_EQ(r.timer(), 0u);
    r.at_us(1100);
    CHECK_EQ(r.timer(), 0u);
    r.set_mcr(kRun);
    r.at_us(3150);
    CHECK_EQ(r.timer(), 1025u);
}

// Another node's frame goes on to its end, unseen, and is not sent again: the next one is received on a free bus.
TEST(flexcan_soft_reset_leaves_the_other_nodes_frame_on_the_wire) {
    const Frame f = data_frame(0x0AA);
    Rig r;
    r.arm(5, 0x0AA);
    r.at_us(1000);
    r.deliver(f);
    r.at_us(1100);
    r.set_mcr(kRun | kSoftReset);
    r.set_mcr(kRun);
    const double next_at = 1000 + bus_us(f) + 10;
    r.at_us(next_at);
    CHECK_EQ(r.code(5), 4u);
    CHECK_EQ(r.can.statistics().dropped, 1u);
    r.deliver(f);
    r.at_us(next_at + bus_us(f) + 10);
    CHECK_EQ(r.code(5), 2u);
    CHECK_EQ(r.can.statistics().dropped, 1u);
}

// Our own frame ends with the reset, and the one waiting behind it starts at once: granted by a write, by a read of
// MCR, by time, and by a reset of the MCU.
TEST(flexcan_reset_lets_the_frame_behind_ours_start) {
    const Frame f = data_frame(0x0AA);
    const auto check = [&](std::optional<FlexCan::Delay> delay, const auto& reset) {
        Rig r;
        if (delay) {
            r.can.delay_soft_reset(0, kForever, *delay);
        }
        r.at_us(1000);
        r.request(3, 0x100);
        r.at_us(1100);  // (ours is on the bus)
        r.deliver(f);
        reset(r);
        CHECK_EQ(r.can.statistics().dropped, 0u);
        const uint64_t next = r.can.next_event();
        CHECK(next <= r.host.t + uint64_t((bus_us(f) + 10) * double(kTicksPerUs)));
        r.at_us(r.now_us() + bus_us(f) + 10);
        CHECK_EQ(r.can.statistics().dropped, 1u);
        CHECK(r.sent.empty());
    };
    check({}, [](Rig& r) { r.set_mcr(kRun | kSoftReset); });
    check(FlexCan::Delay{.polls = 0}, [](Rig& r) {
        r.set_mcr(kRun | kSoftReset);
        r.mcr();
    });
    check(FlexCan::Delay{.delay_us = 5}, [](Rig& r) {
        r.set_mcr(kRun | kSoftReset);
        r.at_us(1105);
    });
    check({}, [](Rig& r) { r.can.reset(); });
}

// Across a reset of the MCU too, and the frame waiting behind it is not lost.
TEST(flexcan_mcu_reset_keeps_the_other_nodes_frames) {
    Rig r;
    r.at_us(1000);
    r.deliver(data_frame(0x0AA));
    r.deliver(data_frame(0x0AA, {0x5A, 0, 0, 0, 0, 0, 0, 0}));
    r.at_us(1100);
    r.can.reset();
    CHECK_EQ(r.mcr(), 0xD890u);
    r.set_mcr(kFreeze);
    r.set_control(kControl);
    r.set_mask(5, kExactStandardId);
    r.arm(5, 0x0AA);
    r.set_mcr(kRun);
    r.set_maxmb(63);
    r.at_us(2000);
    CHECK_EQ(r.code(5), 2u);
    CHECK_EQ(r.word0(5) >> 24, 0x5Au);
}

// ---- interrupts

// Each group's flags raise its own line, an error and bus off theirs; a flag alone, or a mask alone, raises none.
TEST(flexcan_flags_raise_the_lines_of_their_groups) {
    for (const Variant& variant : {k64Buffers, k32Buffers, kManyLines}) {
        Rig r({}, k500k, variant);
        const auto raised = [&] {
            std::vector<int> on;
            for (size_t k = 0; k < r.lines.level.size(); k++) {
                if (r.lines.level[k]) {
                    on.push_back(int(k));
                }
            }
            return on;
        };
        double t = 100;
        for (uint32_t mb = 0; mb < variant.buffers; mb++) {
            const uint32_t imr = mb < 32 ? 0x28 : 0x24;
            const uint32_t ifr = mb < 32 ? 0x30 : 0x2C;
            const uint32_t bit = 1u << (mb % 32);
            r.at_us(t);
            r.request(mb, 0x760);
            t += 300;
            r.at_us(t);
            CHECK_EQ(r.read(ifr, 4), bit);
            CHECK(raised().empty());
            r.write(imr, 4, bit);
            size_t group = 0;
            while (mb >= size_t{variant.groups[group].first} + variant.groups[group].count) {
                group++;
            }
            CHECK(raised() == std::vector<int>{int(group)});
            r.write(ifr, 4, ~bit);  // another's flag
            CHECK(!raised().empty());
            r.write(ifr, 4, bit);
            CHECK(raised().empty());
            r.write(imr, 4, 0);
        }

        r.set_control(k500k | 0x4000);  // ERRMSK, a good frame
        r.request(1, 0x760);
        t += 1000;
        r.at_us(t);
        CHECK(raised().empty());
        r.bus.set_faults({wire_fault(BusFault::Mode::Open, t * 1e-6, 1)});
        r.request(1, 0x760);
        r.at_us(t + 400);
        CHECK(raised() == std::vector<int>{Lines::kError});
        r.write(0x20, 4, 0x2);
        CHECK(!r.lines.error());

        r.set_control(k500k | 0x8000 | kHoldBusOff);  // BOFFMSK
        r.can.set_transceiver(false, r.host.t);
        r.at_us(t + 4000);
        CHECK(raised() == std::vector<int>{Lines::kBusOffLine});
        r.write(0x20, 4, 0x4);
        CHECK(raised().empty());
    }
}

// Measured: another node's frame sets WAKINT only while the module is disabled with the detection on, and leaves it
// disabled. WAKMSK gates the request, not the flag, and the request reaches the controller once MDIS is cleared.
TEST(flexcan_a_frame_in_disable_mode_sets_the_wake_up_interrupt) {
    constexpr uint32_t kDetect = 0x0040;
    constexpr uint32_t kMask = 0x0400;
    Rig r;
    const auto wakes = [&](double us) {
        r.at_us(us);
        r.deliver(data_frame(0x0AA));
        r.at_us(us + 300);
        return (r.esr() & 1) != 0;
    };
    r.set_mcr(kRun | kDetect | kMask);
    CHECK(!wakes(100));
    r.set_mcr(kDisable | kMask);
    CHECK(disabled(r));
    CHECK(!wakes(500));

    r.set_mcr(kDisable | kDetect | kMask);
    r.at_us(1000);
    CHECK_EQ(r.esr() & 1, 0u);
    CHECK(wakes(1000));
    CHECK(disabled(r));
    CHECK(!r.lines.wake());
    r.set_mcr(kRun | kDetect | kMask);
    CHECK(r.lines.wake());
    r.write(0x20, 4, 1);
    CHECK_EQ(r.esr() & 1, 0u);
    CHECK(!r.lines.wake());

    r.set_mcr(kDisable | kDetect);
    CHECK(wakes(2000));
    r.set_mcr(kRun | kDetect);
    CHECK(!r.lines.wake());
    r.set_mcr(kRun | kDetect | kMask);
    CHECK(r.lines.wake());

    // the request goes as disable mode starts, here after the frame on the bus
    r.at_us(3000);
    r.deliver(data_frame(0x0AA));
    r.at_us(3050);
    r.set_mcr(kDisable | kDetect | kMask);
    CHECK(!disabled(r));
    CHECK(r.lines.wake());
    r.at_us(3400);
    CHECK(disabled(r));
    CHECK(!r.lines.wake());
}

// ---- the controller's own faults

TEST(flexcan_soft_reset_can_hang) {
    Bare r;
    r.can.hang_soft_reset(0, 0.001);
    r.set_mcr(kRun);
    r.set_mcr(kRun | kSoftReset);
    CHECK(r.mcr() & kSoftReset);
    r.at_us(1500);
    CHECK(r.mcr() & kSoftReset);
    r.set_mcr(r.mcr() | kSoftReset);  // the first write after the fault completes it
    CHECK(!(r.mcr() & kSoftReset));
}

TEST(flexcan_buffer_bits_can_stick) {
    Bare r;
    r.can.stick_buffer_bits(0, kForever, 0x3F0, 0x100, 0);
    r.write(0x3F0, 4, 0xAAAAAAAA);
    CHECK_EQ(r.read(0x3F0, 4), 0xAAAAAAAA & ~0x100u);
    r.write(0x3F0, 4, 0x55555555);
    CHECK_EQ(r.read(0x3F0, 4), 0x55555555 & ~0x100u);
    r.write(0x3F4, 4, 0xAAAAAAAA);
    CHECK_EQ(r.read(0x3F4, 4), 0xAAAAAAAAu);

    // under a frame received while they stuck, though the access that shows it comes later
    Rig receiving;
    receiving.can.stick_buffer_bits(0, 0.001, Rig::cs(5) + 8, 0xFF, 0);
    receiving.arm(5, 0x123);
    receiving.at_us(100);
    receiving.deliver(data_frame(0x123, {1, 2, 3, 4}));
    receiving.at_us(2000);
    CHECK_EQ(receiving.word0(5), 0x01020300u);
}

// A cell that sticks while the module runs is what the matching reads from then on, though no access follows.
TEST(flexcan_a_stuck_cell_holds_for_the_matching_too) {
    Rig r;
    r.can.stick_buffer_bits(0.001, kForever, Rig::cs(5) + 4, 1u << 18, 0);  // the id's bit 0
    r.arm(5, 0x123);
    r.at_us(1100);
    r.deliver(data_frame(0x122));
    r.at_us(1500);
    CHECK_EQ(r.code(5), 2u);
}

TEST(flexcan_a_disable_can_be_acknowledged_late_or_never) {
    Bare r;
    r.can.delay_disable_ack(0.002, kForever, {.delay_us = 5});
    r.set_mcr(kRun);
    r.set_mcr(kDisable);
    CHECK(disabled(r));  // before the fault: at once
    r.set_mcr(kRun);
    r.at_us(3000);
    r.set_mcr(kDisable);
    r.at_us(3004);
    CHECK(!disabled(r));
    r.at_us(3006);
    CHECK(disabled(r));

    r.can.clear_controller_faults();
    r.can.delay_disable_ack(0, kForever, {});
    r.set_mcr(kRun);
    r.set_mcr(kDisable);
    r.at_us(500'000);
    CHECK(!disabled(r));

    r.can.clear_controller_faults();
    r.can.delay_disable_ack(0, kForever, {.delay_us = 5, .polls = 19});
    for (int round = 0; round < 2; round++) {  // a new request counts afresh
        r.set_mcr(kRun);
        r.set_mcr(kDisable);
        for (int k = 0; k < 19; k++) {
            CHECK(!disabled(r));
        }
        CHECK(disabled(r));
        CHECK(disabled(r));
    }
}

TEST(flexcan_a_freeze_and_a_soft_reset_can_be_late) {
    Bare r;
    const auto is_frozen = [&] { return (r.mcr() & kFreezeAck) != 0; };
    r.can.delay_freeze_ack(0, 0.001, {.delay_us = 5});
    r.set_mcr(kRun);
    r.at_us(10);
    r.set_mcr(kFreeze);
    r.at_us(14);
    CHECK(!is_frozen());
    r.at_us(16);
    CHECK(is_frozen());

    r.can.clear_controller_faults();
    r.can.delay_freeze_ack(0, kForever, {});
    r.set_mcr(kRun);
    r.set_mcr(kFreeze);
    r.at_us(500);
    CHECK(!is_frozen());

    r.can.clear_controller_faults();
    r.can.delay_freeze_ack(0, kForever, {.polls = 2});
    r.set_mcr(kRun);
    r.set_mcr(kFreeze);
    CHECK(!is_frozen());
    CHECK(!is_frozen());
    CHECK(is_frozen());

    r.can.clear_controller_faults();
    r.can.delay_soft_reset(0, kForever, {.delay_us = 5});
    r.set_mcr(kRun);
    r.write(0x28, 4, 0xFF);
    r.at_us(1000);
    r.set_mcr(kRun | kSoftReset);
    CHECK(r.mcr() & kSoftReset);
    r.set_mcr(kRun);  // does not withdraw it
    CHECK(r.mcr() & kSoftReset);
    CHECK_EQ(r.read(0x28, 4), 0xFFu);
    r.at_us(1006);
    CHECK_EQ(r.mcr() & 0x5300, 0x5100u);  // FRZ, HALT, FRZACK; SOFTRST done
    CHECK_EQ(r.read(0x28, 4), 0u);

    r.can.clear_controller_faults();
    r.can.delay_soft_reset(0, kForever, {.polls = 2});
    r.set_mcr(kRun | kSoftReset);
    CHECK(r.mcr() & kSoftReset);
    CHECK(r.mcr() & kSoftReset);
    CHECK(!(r.mcr() & kSoftReset));
}

TEST(flexcan_refuses_stuck_bits_where_there_is_no_cell) {
    Bare r;
    for (const uint32_t offset : {0x00u, 0x7Cu, 0x480u, 0x980u, 0xFFFFFFFFu}) {
        CHECK(throws([&] { r.can.stick_buffer_bits(0, 1, offset, 1, 1); }));
    }
    r.can.stick_buffer_bits(0, 1, 0x47C, 1, 1);
    r.can.stick_buffer_bits(0, 1, 0x97C, 1, 1);
    Bare small(k32Buffers);
    CHECK(throws([&] { small.can.stick_buffer_bits(0, 1, 0x280, 1, 1); }));
    Bare no_masks(kManyLines);
    CHECK(throws([&] { no_masks.can.stick_buffer_bits(0, 1, 0x880, 1, 1); }));
}

// ---- snapshots

// The same bytes for the same state, whatever the memory held before: no padding goes out.
TEST(flexcan_snapshot_is_deterministic) {
    const auto snapshot_over = [](uint8_t poison) {
        alignas(FlexCan) static std::array<uint8_t, sizeof(FlexCan)> storage;
        std::memset(storage.data(), poison, storage.size());
        Host host;
        CanBus bus;
        Tester tester;
        FlexCan* const can = new (storage.data()) FlexCan("can", k64Buffers, kClocks);
        can->host = &host;
        can->attach(bus);
        bus.attach(tester);
        bus.set_faults({error_flags(0, 1, 100)});
        can->write(0x00, 2, kRun);
        can->write(0x02, 2, 63);
        bus.send(tester, to_bus(data_frame(0x0AA, {1, 2, 3})), 0);
        bus.send(tester, to_bus(data_frame(0x0AB, {1, 2, 3})), 0);
        std::vector<uint8_t> out;
        can->save(out);
        can->~FlexCan();
        return out;
    };
    CHECK(snapshot_over(0x00) == snapshot_over(0xFF));
}

// Loaded in the middle of a frame, with more frames waiting, one in the SMB and a fault in force, a controller goes on
// as the one that was saved.
TEST(flexcan_goes_on_from_a_snapshot) {
    const std::vector<BusFault> faults{error_flags(0, 1, 2000)};
    const auto setup = [](Rig& r) {
        r.arm(5, 0x0AA);
        r.at_us(100);
        r.deliver(data_frame(0x0AA, {1}));
        r.at_us(1000);
        r.take(5);
        r.deliver(data_frame(0x0AA, {2}));
        r.at_us(2000);
        r.request(1, 0x1A0);
        r.request(2, 0x1A1);
        r.at_us(2100);
        r.deliver(data_frame(0x0AB));
        r.deliver(data_frame(0x0AC));
    };
    const auto finish = [](Rig& r) {
        r.release();
        r.at_us(50'000);
        std::vector<uint8_t> out;
        r.can.save(out);
        return out;
    };
    Rig saved(faults);
    setup(saved);
    std::vector<uint8_t> image;
    saved.can.save(image);
    Rig loaded(faults);
    loaded.host.t = saved.host.t;
    const uint8_t* in = image.data();
    loaded.can.load(in);
    CHECK(in == image.data() + image.size());
    std::vector<uint8_t> again;
    loaded.can.save(again);
    CHECK(again == image);
    CHECK(finish(loaded) == finish(saved));
    CHECK_EQ(loaded.sent.size(), 2u);
}
