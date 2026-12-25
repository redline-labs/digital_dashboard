// A device with a register window on a machine's physical bus, whatever the CPU.
//
// A register is read and written as a value of 1, 2 or 4 bytes at an offset in the window. Byte order is the bus's
// business, not the device's: the same IP on a big-endian and a little-endian SoC has the same registers, and each
// machine converts between its memory's bytes and these values. What a device needs of the machine it is mapped on
// is the time, the rate it runs at, and a way to say that its next event moved earlier -- the BusHost.
#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "common/timed.h"

namespace sim::common {

// The machine as a mapped device sees it.
class BusHost {
   public:
    // The machine's tick now (the accessing core's, during an access).
    virtual uint64_t now() const = 0;
    // Ticks per second.
    virtual uint64_t hz() const = 0;
    // The device's next event moved earlier: the running quantum ends there.
    virtual void reschedule(uint64_t event) = 0;
    // Which bus master is making the access now: the core's index on a multi-core machine, for the registers an
    // MPCore banks per core. 0 outside an access.
    virtual unsigned requester() const {
        return 0;
    }

   protected:
    ~BusHost() = default;
};

// A 32-bit register that is a counter running with time, which firmware spins on: for a tick in [base, until) it reads
// as the low word of value + ((tick - base) >> shift), and reading it does nothing else. A machine may then read it
// without asking the device, which keeps this up to date.
struct FreeRunningCounter {
    uint32_t offset = 0;  // of the register in the device's window
    uint32_t shift = 0;
    uint64_t value = 0;
    uint64_t base = 0;
    uint64_t until = 0;  // the device's next event at the latest; 0: ask the device
};

class MmioDevice : public Timed {
   public:
    explicit MmioDevice(std::string name, Timing timing = Timing::Passive) : Timed(std::move(name), timing) {
    }

    virtual uint32_t read(uint32_t offset, unsigned size) = 0;
    virtual void write(uint32_t offset, unsigned size, uint32_t value) = 0;
    // The value without side effects: the debugger's view. Defaults to read().
    virtual uint32_t peek(uint32_t offset, unsigned size) {
        return read(offset, size);
    }

    // The same one for as long as the device lives, or null.
    virtual const FreeRunningCounter* free_running() const {
        return nullptr;
    }

    // Set when the device is mapped or added to a machine.
    BusHost* host = nullptr;
};

}  // namespace sim::common
