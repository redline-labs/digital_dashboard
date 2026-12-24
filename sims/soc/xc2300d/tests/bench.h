// A chip whose CPU waits in place while a test drives the registers as firmware would.
#pragma once

#include <array>

#include "mctest/test.h"
#include "xc2300d/registers.h"
#include "xc2300d/soc.h"

struct Bench {
    sim::xc2300d::Xc2300d soc{{}};

    Bench() {
        soc.m.load_flash(sim::c166::kFlashBase, std::array<uint8_t, 2>{0x0D, 0xFF});  // JMPR cc_UC, $
        soc.m.reset();
    }
    void w(uint32_t address, unsigned value) {
        soc.m.write16(address, uint16_t(value));
    }
    uint16_t r(uint32_t address) {
        return soc.m.read16(address);
    }
    void run(uint64_t cycles) {
        soc.m.run_until(soc.m.now() + cycles);
    }
    uint64_t now() const {
        return soc.m.now();
    }
};
