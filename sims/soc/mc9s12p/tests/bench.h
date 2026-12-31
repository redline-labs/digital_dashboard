// The part with a program that does nothing, for driving its registers from outside.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <vector>

#include "mc9s12p/soc.h"

namespace sim::mc9s12p {

struct Bench {
    Mc9s12p soc;
    std::vector<uint8_t> image = std::vector<uint8_t>(kPFlashSize, 0xFF);

    explicit Bench(hcs12::CpuEngine engine = hcs12::kDefaultCpuEngine) : soc(config(engine)) {
        at(0xC000, {0x20, 0xFE});  // BRA *
        at(0xFFFE, {0xC0, 0x00});
        start();
    }
    static hcs12::MachineConfig config(hcs12::CpuEngine engine) {
        hcs12::MachineConfig c;
        c.engine = engine;
        return c;
    }
    void at(uint16_t address, std::initializer_list<uint8_t> bytes) {
        size_t k = address - 0x8000u;
        for (const uint8_t b : bytes) {
            image[k++] = b;
        }
    }
    void start() {
        soc.flash->load_pflash(image);
        soc.power_on();
    }

    void w(uint16_t a, uint8_t v) {
        soc.m.write(a, v);
    }
    void w16(uint16_t a, uint16_t v) {
        w(a, uint8_t(v >> 8));
        w(uint16_t(a + 1), uint8_t(v & 0xFF));
    }
    uint8_t r(uint16_t a) {
        return soc.m.read(a);
    }
    uint16_t r16(uint16_t a) {
        const uint8_t high = r(a);
        return uint16_t(high << 8 | r(uint16_t(a + 1)));
    }
    void run_us(double us) {
        soc.m.run_until(soc.m.now() + uint64_t(us * 64));
    }
    // The PLL as reset has it (64 MHz) without its post-divider: a 32 MHz bus.
    void fast() {
        w(0x0036, 0);
        run_us(500);
    }
};

}  // namespace sim::mc9s12p
