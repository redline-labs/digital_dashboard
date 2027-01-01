// The interrupt controller and both timer modules on a machine, for the tests.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "mcore/machine.h"
#include "sc560002/intc.h"
#include "sc560002/map.h"
#include "sc560002/mios.h"

namespace sim::sc560002::test {

struct TimerBench {
    mcore::Machine machine;
    std::shared_ptr<Intc> intc = std::make_shared<Intc>();
    std::shared_ptr<Mios> d8 = std::make_shared<Mios>("miosD8", MiosUnit::D8);
    std::shared_ptr<Mios> f8 = std::make_shared<Mios>("miosF8", MiosUnit::F8);

    const uint64_t cycle = machine.ticks_per_core_cycle();
    const uint64_t us = machine.cfg.tick_hz / 1'000'000;

    TimerBench() {
        machine.add(intc, Intc::placement(map::kIntc));
        machine.set_interrupt_controller(intc.get());
        machine.add(d8, Mios::placement(map::kMiosD8));
        machine.add(f8, Mios::placement(map::kMiosF8));
        d8->connect_irq(*intc);
        f8->connect_irq(*intc);
    }

    uint32_t read(uint32_t address, unsigned size) {
        return machine.mem.read(address, size);
    }
    void write(uint32_t address, unsigned size, uint32_t value) {
        machine.mem.write(address, size, value);
    }
    void at(uint64_t t) {
        machine.set_time(t);
        d8->sync(t);
        f8->sync(t);
        intc->sync(t);
    }

    // Both counters of the unit at `base`, one count in `divide` cycles (1 to 256).
    void start_counters(uint32_t base, uint32_t divide) {
        write(base + 0x00F, 1, 0x100 - divide);
        write(base + 0x167, 1, 0x100 - divide);
        write(base + 0x217, 1, 1);     // PSL
        write(base + 0x216, 1, 0x80);  // PREN
        write(base + 0x00E, 1, 0x06);  // CLS: the prescaler
        write(base + 0x166, 1, 0x06);
    }
    static constexpr uint32_t kMicrosecond = 80;  // cycles

    uint64_t bad() const {
        return machine.mem.bad_accesses.count();
    }
    uint64_t bad(mcore::BadAccessKind kind) const {
        return machine.mem.bad_accesses.count(kind);
    }
};

}  // namespace sim::sc560002::test
