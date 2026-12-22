// The chip with a program that only loops: the tests write its registers as a program would.
#pragma once

#include "atmega32c1/registers.h"
#include "atmega32c1/soc.h"
#include "avr/assembler.h"

namespace sim::atmega32c1 {

struct Bench {
    Atmega32c1 soc;

    explicit Bench(const Config& config = {.fuses = {.boot_start = 0x3800, .reset_to_boot = false}}) : soc(config) {
        avr::Assembler a;
        const auto loop = a.here();
        a.to(avr::Op::Rjmp, loop);
        load(a);
    }
    void load(avr::Assembler& a) {
        soc.m.load_flash(a.image());
        soc.m.reset();
    }
    void w(uint16_t address, uint8_t value) {
        soc.m.write(address, value);
    }
    uint8_t r(uint16_t address) {
        return soc.m.read(address);
    }
    void run(uint64_t cycles) {
        soc.m.run_until(soc.m.now() + cycles);
    }
};

}  // namespace sim::atmega32c1
