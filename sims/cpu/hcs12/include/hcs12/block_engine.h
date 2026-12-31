// The Block engine's decode cache: an instruction in flash is decoded once, the first time it runs, and run through the
// same run_core and execute_insn as the interpreter's.
//
// Flash changes seldom (a page turned, a sector programmed), and then everything goes: finding what a change touched would
// have to know of instructions that straddle it and of what the JIT folded into its code.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "hcs12/cpu.h"
#include "hcs12/isa.h"
#include "hcs12/memmap.h"

namespace sim::hcs12 {

class DecodeCache {
   public:
    template <class Fetch>
    [[gnu::always_inline]] const Insn& get(uint16_t pc, Fetch&& fetch) {
        if (insns_.empty()) {
            insns_.resize(65536, kNone);
        }
        Insn& in = insns_[pc];
        if (in.length == 0) {
            in = decode(pc, fetch);
            use(pc, kMaxLength);
        }
        return in;
    }

    // Something was made of these bytes: a change there must clear.
    void use(uint16_t addr, unsigned size) {
        used_[addr >> 8] = true;
        used_[uint16_t(addr + size - 1) >> 8] = true;
    }
    bool uses(uint16_t addr, uint32_t size) const {
        for (uint32_t page = addr >> 8; page <= (addr + size - 1) >> 8; page++) {
            if (used_[page & 0xFF]) {
                return true;
            }
        }
        return false;
    }

    // Told of every clear (the JIT's code goes with it).
    std::function<void()> on_clear;

    void clear() {
        insns_.assign(insns_.size(), kNone);
        used_.fill(false);
        clears_++;
        if (on_clear) {
            on_clear();
        }
    }
    uint64_t clears() const {
        return clears_;
    }

   private:
    static constexpr Insn kNone = [] {
        Insn in;
        in.length = 0;
        return in;
    }();
    std::vector<Insn> insns_;
    std::array<bool, 256> used_{};
    uint64_t clears_ = 0;
};

// An instruction at `pc` is in flash whole, however long it is: one that runs on into RAM must be decoded as it is now.
[[gnu::always_inline]] inline bool is_in_flash(const FlatMemory& memory, uint16_t pc) {
    return memory.tag(pc) == Region::Flash && memory.tag(uint32_t{pc} + kMaxLength - 1) == Region::Flash;
}

template <class Env>
inline Stop run_blocks(CpuState& s, Env& env, DecodeCache& cache) {
    const auto fetch = [&env](uint16_t addr) { return env.fetch(addr); };
    Insn in_ram;
    return run_core(s, env, [&](uint16_t pc) -> const Insn& {
        if (is_in_flash(env.memory(), pc)) {
            return cache.get(pc, fetch);
        }
        in_ram = decode(pc, fetch);
        return in_ram;
    });
}

}  // namespace sim::hcs12
