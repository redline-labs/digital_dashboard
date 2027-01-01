#include "sc560002/ports.h"

#include <string>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

using common::FaultPoint;
using common::get_value;
using common::put_value;
using common::StuckBits;

namespace {

constexpr uint32_t kPageSize = 0x10000;
constexpr uint32_t kLatch = 0x00;
constexpr uint32_t kDirection = 0x0C;
constexpr uint32_t kPins = 0x18;
constexpr uint32_t kClear = 0x24;

// The rest of the page keeps what is written.
constexpr size_t kGapKeys = 64;
model_gap::Once<kGapKeys> unknown_read;
model_gap::Once<kGapKeys> unknown_write;

// whether `offset` is one of the ports' four registers from `first` on
constexpr bool is_of(uint32_t offset, uint32_t first) {
    return within(offset, first, Ports::kPorts);
}

}  // namespace

Ports::Ports(const Levels& levels, const common::FaultSite& site)
    : mcore::Device("ports"),
      bytes_(kPageSize),
      inputs_(levels),
      pin_faults_{pin_fault(site, 0), pin_fault(site, 1), pin_fault(site, 2), pin_fault(site, 3)} {
}

FaultPoint<StuckBits> Ports::pin_fault(const common::FaultSite& site, size_t port) {
    return FaultPoint<StuckBits>(
        site, "in[" + std::to_string(port) + "]",
        std::string("pins of port ") + "ABCD"[port] +
            " held at a level (shorted to ground or to the supply): an input reads it, an output reads it back",
        "stuck", StuckBits{}, [this, port](int, const StuckBits& held) {
            held_[port] = held;
        });
}

void Ports::set_input(Port port, uint8_t mask, bool high) {
    uint8_t& levels = inputs_[size_t(port)];
    levels = uint8_t((levels & ~mask) | (high ? mask : 0));
}

uint8_t Ports::pins(Port port) const {
    const uint32_t n = uint32_t(port);
    const uint32_t outputs = bytes_.get(kDirection + n, 1);
    const uint32_t driven = (bytes_.get(kLatch + n, 1) & outputs) | (inputs_[n] & ~outputs);
    return uint8_t(held_[n].apply(driven));
}

Ports::Levels Ports::all_pins() const {
    return {pins(Port::A), pins(Port::B), pins(Port::C), pins(Port::D)};
}

void Ports::tell_changes(const Levels& before) const {
    if (!on_pins) {
        return;
    }
    const Levels after = all_pins();
    for (size_t n = 0; n < kPorts; n++) {
        if (after[n] != before[n]) {
            on_pins(Port(n), before[n], after[n]);
        }
    }
}

uint32_t Ports::read(uint32_t offset, unsigned size) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        const uint32_t at = (offset + i) % kPageSize;
        uint32_t byte = bytes_.get(at, 1);
        if (is_of(at, kPins)) {
            byte = pins(Port(at - kPins));
        } else if (!is_of(at, kLatch) && !is_of(at, kDirection)) {
            model_gap::warn(unknown_read, at,
                            "ports: read of +0x{:02x}, not a latch, direction or pin register; returns the stored byte "
                            "0x{:02x}",
                            at, byte);
        }
        value = (value << 8) | byte;
    }
    return value;
}

void Ports::write(uint32_t offset, unsigned size, uint32_t value) {
    const Levels before = all_pins();
    for (unsigned i = 0; i < size; i++) {
        const uint32_t at = (offset + i) % kPageSize;
        const uint32_t byte = (value >> (8 * (size - 1 - i))) & 0xFF;
        if (is_of(at, kPins)) {
            const uint32_t latch = kLatch + (at - kPins);
            bytes_.put(latch, 1, bytes_.get(latch, 1) | byte);
        } else if (is_of(at, kClear)) {
            const uint32_t latch = kLatch + (at - kClear);
            bytes_.put(latch, 1, bytes_.get(latch, 1) & byte);
        } else {
            if (!is_of(at, kLatch) && !is_of(at, kDirection) && byte != bytes_.get(at, 1)) {
                model_gap::warn(unknown_write, at,
                                "ports: write of 0x{:02x} to +0x{:02x}, not a latch, direction, pin or clear register; "
                                "stored only",
                                byte, at);
            }
            bytes_.put(at, 1, byte);
        }
    }
    tell_changes(before);
}

void Ports::reset() {
    const Levels before = all_pins();
    bytes_.fill(0);
    tell_changes(before);
}

void Ports::save(std::vector<uint8_t>& out) const {
    bytes_.save(out);
    put_value(out, inputs_);
    put_value(out, held_);
}

void Ports::load(const uint8_t*& in) {
    bytes_.load(in);
    get_value(in, inputs_);
    get_value(in, held_);
}

}  // namespace sim::sc560002
