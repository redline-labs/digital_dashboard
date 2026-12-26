// A FlexCAN on a bus with one other node, driven through its registers on a clock the test moves.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/can_bus.h"
#include "common/irq_line.h"
#include "common/mmio.h"
#include "flexcan/flexcan.h"
#include "mctest/test.h"

namespace flexcan_test {

using sim::common::BusErrorKind;
using sim::common::BusFault;
using sim::common::CanBus;
using sim::common::CanNode;
using sim::common::CanTransmitter;
using sim::peripherals::FlexCan;
using sim::peripherals::flexcan::BufferGroup;
using sim::peripherals::flexcan::Clocks;
using sim::peripherals::flexcan::Frame;
using sim::peripherals::flexcan::frame_bits;
using sim::peripherals::flexcan::Variant;

// ---- the parts: one with the later extensions (individual masks, wake-up), which is what the measurements were made
// on, in its two sizes, and the MPC5554's

inline constexpr BufferGroup kOneGroupOf64[] = {{0, 64}};
inline constexpr BufferGroup kOneGroupOf32[] = {{0, 32}};
inline constexpr uint32_t kExtendedMcrBits = 0xFFFF & ~0x2022u;
inline constexpr Variant k64Buffers{
    .buffers = 64, .mcr_out_of_reset = 0xD890, .mcr_bits = kExtendedMcrBits, .groups = kOneGroupOf64};
inline constexpr Variant k32Buffers{
    .buffers = 32, .mcr_out_of_reset = 0xD890, .mcr_bits = kExtendedMcrBits, .groups = kOneGroupOf32};
static_assert(is_sound(k64Buffers) && is_sound(k32Buffers));

inline constexpr uint64_t kTicksPerUs = 240;
inline constexpr Clocks kClocks{
    .tick_hz = kTicksPerUs * 1'000'000, .system_hz = 80'000'000, .oscillator_hz = 8'000'000};

// ---- what the tests write

// MCR's high half
inline constexpr uint32_t kRun = 0x0001;  // with individual masks
inline constexpr uint32_t kFreeze = 0x5001;
inline constexpr uint32_t kDisable = 0x8001;
inline constexpr uint32_t kSoftReset = 0x0200;
inline constexpr uint32_t kDisableAck = 0x0010;
inline constexpr uint32_t kFreezeAck = 0x0100;
inline constexpr uint32_t kNotReady = 0x0800;

inline constexpr uint32_t k500k = 0x091B2006;  // CR: 500 kbit/s from the 80 MHz system clock
inline constexpr uint32_t kHoldBusOff = 0x40;
inline constexpr uint32_t kLowestFirst = 0x10;
inline constexpr uint32_t kControl = k500k | kHoldBusOff | kLowestFirst;
inline constexpr double kBitUs = 2.0;

inline constexpr uint32_t kExactStandardId = 0x1FFC0000;

// On an idle bus a frame starts 1.5 bit times after its request, and not before 11 bit times after the module left
// freeze (measured). A Rig leaves it at 0 us, so what depends on that is requested from kRequestUs on.
inline constexpr double kIdleStartUs = 3.0;
inline constexpr double kRequestUs = 30.0;

// ESR
inline constexpr uint32_t kFaultConfinement = 0x30;
inline constexpr uint32_t kPassive = 0x10;
inline constexpr uint32_t kBusOff = 0x30;

struct Host final : sim::common::BusHost {
    uint64_t t = 0;
    uint64_t now() const override {
        return t;
    }
    uint64_t hz() const override {
        return kClocks.tick_hz;
    }
    void reschedule(uint64_t) override {
    }
};

// Records what the controller sends, and puts frames on the bus.
struct Tester final : CanNode {
    std::vector<Frame> heard;
    bool receive(const sim::common::CanFrame& frame, const CanNode&, uint64_t) override {
        const std::optional<Frame> f = sim::peripherals::flexcan::from_bus(frame);
        CHECK(f.has_value());
        heard.push_back(f.value_or(Frame{}));
        return false;
    }
};

struct Lines final : sim::common::IrqSink {
    static constexpr int kError = 64;
    static constexpr int kBusOffLine = 65;
    static constexpr int kWake = 66;
    std::array<bool, 67> level{};  // the buffer groups', then those above
    void set_line(int source, bool on) override {
        level.at(size_t(source)) = on;
    }
    bool error() const {
        return level[kError];
    }
    bool bus_off() const {
        return level[kBusOffLine];
    }
    bool wake() const {
        return level[kWake];
    }
};

inline Frame data_frame(uint32_t id, std::vector<uint8_t> bytes = std::vector<uint8_t>(8)) {
    Frame f;
    f.id = id;
    f.dlc = uint8_t(bytes.size());
    std::copy(bytes.begin(), bytes.end(), f.data.begin());
    return f;
}

inline double bus_us(const Frame& frame) {
    return double(frame_bits(frame).total()) * kBitUs;
}

inline BusFault wire_fault(BusFault::Mode mode, double from_s, double until_s) {
    BusFault f;
    f.mode = mode;
    f.start_s = from_s;
    f.end_s = until_s;
    return f;
}
inline BusFault disturbed(double from_s, double until_s, BusErrorKind error) {
    BusFault f = wire_fault(BusFault::Mode::Disturb, from_s, until_s);
    f.error = error;
    return f;
}
inline BusFault error_flags(double from_s, double until_s, double per_s) {
    BusFault f = wire_fault(BusFault::Mode::Errors, from_s, until_s);
    f.error_flags_per_s = per_s;
    return f;
}

// The controller as it comes out of reset.
struct Bare {
    Host host;
    FlexCan can;
    CanBus bus;
    Tester tester;
    Lines lines;
    std::vector<Frame>& sent = tester.heard;

    explicit Bare(const Variant& variant = k64Buffers, Clocks clocks = kClocks) : can("can", variant, clocks) {
        can.host = &host;
        for (size_t g = 0; g < can.buffer_irq.size(); g++) {
            can.buffer_irq[g] = {&lines, int(g)};
        }
        can.error_irq = {&lines, Lines::kError};
        can.bus_off_irq = {&lines, Lines::kBusOffLine};
        can.wake_irq = {&lines, Lines::kWake};
        can.attach(bus);
        bus.attach(tester);
    }

    void at_ticks(uint64_t t) {
        host.t = t;
        can.sync(t);
    }
    void at_us(double us) {
        at_ticks(uint64_t(std::llround(us * double(kTicksPerUs))));
    }
    double now_us() const {
        return double(host.t) / double(kTicksPerUs);
    }

    uint32_t read(uint32_t offset, unsigned size) {
        return can.read(offset, size);
    }
    void write(uint32_t offset, unsigned size, uint32_t value) {
        can.write(offset, size, value);
    }

    void set_mcr(uint32_t value) {
        write(0x00, 2, value);
    }
    uint32_t mcr() {
        return read(0x00, 2);
    }
    void set_maxmb(uint32_t last) {
        write(0x02, 2, last);
    }
    void set_control(uint32_t value) {
        write(0x04, 4, value);
    }
    uint32_t timer() {
        return read(0x0A, 2);
    }
    uint32_t ecr() {
        return read(0x1C, 4);
    }
    uint32_t tec() {
        return ecr() & 0xFF;
    }
    uint32_t rec() {
        return ecr() >> 8;
    }
    uint32_t esr() {
        return read(0x22, 2);
    }
    uint32_t fault_confinement() {
        return can.peek(0x22, 2) & kFaultConfinement;
    }
    uint32_t flags() {  // IFRL
        return read(0x30, 4);
    }
    void clear_flags(uint32_t flags) {
        write(0x30, 4, flags);
    }

    static uint32_t cs(uint32_t mb) {
        return 0x80 + 16 * mb;
    }
    void set_mask(uint32_t mb, uint32_t mask) {
        write(0x880 + 4 * mb, 4, mask);
    }
    // The CODE without the lock a CPU's read takes.
    uint32_t code(uint32_t mb) {
        return can.peek(cs(mb), 1) & 0xF;
    }
    void set_code(uint32_t mb, uint32_t code) {
        write(cs(mb), 1, code);
    }
    uint32_t stamp(uint32_t mb) {
        return can.peek(cs(mb) + 2, 2);
    }
    uint32_t word0(uint32_t mb) {
        return read(cs(mb) + 8, 4);
    }
    void load(uint32_t mb, uint32_t id, uint32_t word0 = 0, uint32_t word1 = 0) {
        write(cs(mb) + 4, 4, id << 18);
        write(cs(mb) + 8, 4, word0);
        write(cs(mb) + 12, 4, word1);
    }
    // A transmit request.
    void request(uint32_t mb, uint32_t id, uint32_t length = 8) {
        write(cs(mb) + 4, 4, id << 18);
        write(cs(mb), 2, 0x0C00 | length);
    }
    void arm(uint32_t mb, uint32_t id) {
        write(cs(mb) + 4, 4, id << 18);
        write(cs(mb), 2, 0x0400);
    }
    // The CS read of the receive protocol: returns the CODE and locks the buffer.
    uint32_t take(uint32_t mb) {
        return read(cs(mb), 1) & 0xF;
    }
    void release() {
        read(0x08, 4);
    }

    // A frame from the other node.
    bool deliver(const Frame& frame) {
        return bus.send(tester, to_bus(frame), host.t);
    }
};

// The controller as a driver sets it up: running at 500 kbit/s with all its buffers, every individual mask exact.
struct Rig : Bare {
    explicit Rig(const std::vector<BusFault>& faults = {}, uint32_t control = kControl,
                 const Variant& variant = k64Buffers)
        : Bare(variant) {
        bus.set_faults(faults);
        set_mcr(kFreeze);
        set_control(control);
        for (uint32_t mb = 0; variant.has_individual_masks() && mb < variant.buffers; mb++) {
            set_mask(mb, 0x1FFFFFFF);
        }
        set_mcr(kRun);
        set_maxmb(uint32_t(variant.buffers) - 1);
    }

    // CR as it can only be written in freeze.
    void change_control(uint32_t control) {
        set_mcr(kFreeze);
        set_control(control);
        set_mcr(kRun);
    }
    // As set by software in freeze: the freeze is granted at the next bit boundary.
    void set_tec(uint32_t value) {
        set_mcr(kFreeze);
        at_us(now_us() + 2 * kBitUs);
        write(0x1C, 4, value);
        set_mcr(kRun);
    }
};

}  // namespace flexcan_test
