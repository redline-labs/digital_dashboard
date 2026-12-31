// A peripheral: a timed device (common/timed.h) with a register window in the CPU's address space.
//
// Devices are lazy: a Timed device says when its next event is (in ticks) and catches up to a time when asked. The machine
// syncs a device before every register access and at its events, so a device never runs a clock of its own.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "common/timed.h"
#include "hcs12/memmap.h"

namespace sim::hcs12 {

class Machine;

// A named register, for the debugger's DEVICE.NAME reads and the agent's register dumps.
struct DeviceRegister {
    std::string_view name;
    uint16_t offset;
    uint8_t bytes = 1;
};

class Periph : public common::Timed, public Device {
   public:
    explicit Periph(std::string name, common::Timing timing = common::Timing::Passive)
        : common::Timed(std::move(name), timing) {
    }

    // The register's value without side effects: the debugger's view. The default is right for a device whose reads have
    // none.
    virtual uint8_t peek(uint16_t offset) {
        return read(offset);
    }
    // The bus clock changed: the device was synced to `now` at the old rate first.
    virtual void bus_clock_changed(uint64_t now) {
        (void)now;
    }
    virtual std::span<const DeviceRegister> registers() const {
        return {};
    }

    Machine* m = nullptr;
};

}  // namespace sim::hcs12
