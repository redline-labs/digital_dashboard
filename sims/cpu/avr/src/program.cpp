#include "avr/program.h"

#include <algorithm>
#include <array>

#include "avr/fuse.h"
#include "avr/lift.h"

namespace sim::avr {

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    if (address >= used_ || out.size() > used_ - address) {
        return false;  // (what is in the data space is only known when it runs)
    }
    for (uint8_t& byte : out) {
        byte = flash_byte(flash_, uint16_t(address++));
    }
    return true;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    if (address >= used_ || (address & 1) != 0) {
        return {};
    }
    std::array<Insn, 3> in;
    uint32_t pc = address / 2;
    std::array<uint32_t, 3> at{};
    for (size_t k = 0; k < in.size(); k++) {
        at.at(k) = pc;
        in.at(k) = decode(flash_[pc & kPcMask], flash_[(pc + 1) & kPcMask]);
        pc += in.at(k).words;
    }
    if (in[0].op == Op::Illegal || used_ - address < 2u * in[0].words) {
        return {};
    }
    if (const auto fused = lift_fused(in)) {
        Instruction out{.length = 0, .text = {}, .meaning = fused->meaning};
        for (size_t k = 0; k < fused->instructions; k++) {
            out.length += 2u * in.at(k).words;
            out.text += (k == 0 ? "" : "; ") + disassemble(in.at(k), uint16_t(at.at(k)));
        }
        return out;
    }
    return {.length = 2u * in[0].words, .text = disassemble(in[0], uint16_t(at[0])),
            .meaning = lift(at[0], in[0], flash_[at[1] & kPcMask])};
}

std::vector<uint32_t> vector_targets(const Flash& flash, unsigned count) {
    std::vector<uint32_t> out;
    for (uint32_t pc = 0; pc < 2 * count; pc += 2) {
        const Insn in = decode(flash[pc], flash[pc + 1]);
        if (in.op == Op::Jmp || in.op == Op::Rjmp) {
            out.push_back(2 * (target_of(in, pc + in.words) & kPcMask));
        }
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

}  // namespace sim::avr
