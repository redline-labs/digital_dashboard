// A bare CPU environment for the core's tests: RAM from $0000 to $7FFF, flash above it (written by the test, not by the
// CPU), a few registers at $0400, an interrupt line set by hand.
#pragma once

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <vector>

#include "hcs12/block_engine.h"
#include "hcs12/cpu.h"

namespace sim::hcs12::test {

struct FlatEnv {
    static constexpr uint16_t kFlash = 0x8000;
    static constexpr uint16_t kRegisters = 0x0400;  // 256 of them

    std::unique_ptr<FlatMemory> flat = std::make_unique<FlatMemory>();
    uint64_t limit = ~uint64_t{0};
    uint64_t irq = 0;  // the vector's address; 0: none
    uint8_t ppage = 0;
    unsigned backgrounds = 0;
    struct Access {
        uint16_t address;
        uint8_t value;
        bool write;
        uint64_t cycles;
        bool operator==(const Access&) const = default;
    };
    std::vector<Access> accesses;  // to the registers
    CpuState* cpu = nullptr;       // for the time of an access

    FlatEnv() {
        flat->set_tags(0, kFlash, Region::Ram);
        flat->set_tags(kFlash, 0x8000, Region::Flash);
        flat->set_tags(kRegisters, 0x100, Region::Device);
    }

    uint8_t fetch(uint16_t a) const { return flat->bytes[a]; }
    uint8_t read(uint16_t a) {
        const uint8_t v = flat->bytes[a];
        if (flat->tag(a) == Region::Device) {
            log(a, v, false);
            flat->bytes[a]++;  // a read that is seen
        }
        return v;
    }
    void write(uint16_t a, uint8_t v) {
        if (flat->tag(a) == Region::Device) {
            log(a, v, true);
            if (a == kRegisters) {  // raises an interrupt
                irq = v == 0 ? 0 : 0xFFF2;
            } else if (a == kRegisters + 1) {  // an event is due sooner
                limit = cpu != nullptr ? std::min(limit, cpu->cycles + v) : limit;  // (never later: a loop here would not end)
            }
        } else if (flat->tag(a) != Region::Ram) {
            return;
        }
        flat->bytes[a] = v;
    }
    uint8_t* ram(uint16_t a, unsigned size) { return flat->is_ram(a, size) ? &flat->bytes[a] : nullptr; }
    uint64_t cycle_limit() const { return limit; }
    bool irq_pending() const { return irq != 0; }
    const uint64_t* irq_lines_at() const { return &irq; }
    uint16_t irq_vector() const { return uint16_t(irq); }
    uint16_t vector_base() const { return 0xFF00; }
    uint8_t page() const { return ppage; }
    void set_page(uint8_t p) { ppage = p; }
    void background(uint16_t) { backgrounds++; }
    bool watching() const { return false; }
    bool pc_watched(uint16_t) const { return false; }
    FlatMemory& memory() { return *flat; }

    void load(uint16_t at, std::initializer_list<uint8_t> bytes) {
        for (const uint8_t b : bytes) {
            flat->bytes[at++] = b;
        }
    }
    void word(uint16_t at, uint16_t v) { load(at, {uint8_t(v >> 8), uint8_t(v)}); }
    uint16_t word(uint16_t at) const { return uint16_t((flat->bytes[at] << 8) | flat->bytes[uint16_t(at + 1)]); }

   private:
    void log(uint16_t a, uint8_t v, bool write) { accesses.push_back({a, v, write, cpu != nullptr ? cpu->cycles : 0}); }
};

// Executes exactly one instruction at s.pc (no interrupt check).
inline Stop step(CpuState& s, FlatEnv& env) {
    return execute_insn(s, env, decode(s.pc, [&env](uint16_t a) { return env.fetch(a); }));
}

}  // namespace sim::hcs12::test
