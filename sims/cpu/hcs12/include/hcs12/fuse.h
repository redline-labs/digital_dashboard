// What a compiler writes in two instructions because the CPU12 has no ADCD, SBCD, ROLD or RORD, as P-code of 16 bits:
// ADCB low; ADCA high is one addition to D. From the bytes the decompiler cannot see the upper half of a long.
//
// They are handed over as one longer instruction. Where something jumps to the second of them, the decompiler finds that
// instruction by itself there, so a wrong guess costs clarity and nothing else.
#pragma once

#include <cstdint>
#include <optional>

#include "hcs12/isa.h"
#include "hcs12/lift.h"
#include "hcs12/semantics.h"

namespace sim::hcs12 {

namespace fuse {

// The word whose low byte is `low`; none if the bytes are not side by side, or an index moves between them.
constexpr std::optional<Operand> word_of(const Operand& high, const Operand& low) {
    if (high.mode != low.mode) {
        return std::nullopt;
    }
    switch (high.mode) {
        case Mode::Imm8: return Operand{Mode::Imm16, Reg::A, uint16_t(high.value << 8 | low.value)};
        case Mode::Direct: case Mode::Extended: case Mode::Offset:
            // (from the PC they count from the instruction's end)
            return high.base == low.base && high.base != Reg::Pc && low.value == uint16_t(high.value + 1) ? std::optional(high)
                                                                                                         : std::nullopt;
        case Mode::None: case Mode::Register: case Mode::Imm16: case Mode::PreStep: case Mode::PostStep: case Mode::AddA:
        case Mode::AddB: case Mode::AddD: case Mode::Indirect: case Mode::IndirectD:
            break;
    }
    return std::nullopt;
}

constexpr bool is_on(const Insn& in, Op op, Reg reg) {
    return in.op == op && in.src.mode == Mode::Register && in.src.base == reg;
}

}  // namespace fuse

// Two instructions as one, if they are one operation.
constexpr std::optional<pcode::Block> lift_fused(const Insn& first, const Insn& second) {
    pcode::Block block;
    PcodeDomain d{block};
    const bool adds = first.op == Op::Adc;
    if ((adds || first.op == Op::Sbc) && second.op == first.op && first.r1 == Reg::B && second.r1 == Reg::A) {
        const auto from = fuse::word_of(second.src, first.src);
        if (!from) {
            return std::nullopt;
        }
        const auto w = semantics::operand<2>(d, second, *from);
        const auto a = d.get(Reg::D);
        const auto r = adds ? d.add<2>(a, w, d.status(ccr::kC)) : d.subtract<2>(a, w, d.status(ccr::kC));
        d.set(Reg::D, r.value);
        // Z is of the high byte alone, and so is H
        d.set_flags(semantics::kNZVC, {d.known(false), d.sign<2>(r.value), d.zero<1>(d.high(r.value)), r.overflow, r.carry});
        if (adds) {
            d.set_flags(ccr::kH, {d.bit<2>(d.one_bit(d.one_bit(a, w), r.value), 12), d.known(false), d.known(false),
                                  d.known(false), d.known(false)});
        }
        return block;
    }
    const bool left = fuse::is_on(first, Op::Rol, Reg::B) && fuse::is_on(second, Op::Rol, Reg::A);
    if (left || (fuse::is_on(first, Op::Ror, Reg::A) && fuse::is_on(second, Op::Ror, Reg::B))) {
        const auto w = d.get(Reg::D);
        const auto r = left ? d.shifted<Op::Rol, 2>(w) : d.shifted<Op::Ror, 2>(w);
        const auto last = left ? d.high(r) : d.low(r);
        const auto carry = d.bit<2>(w, left ? 15 : 0);
        const auto n = d.sign<1>(last);
        d.set(Reg::D, r);
        d.set_flags(semantics::kNZVC, {d.known(false), n, d.zero<1>(last), d.differ(n, carry), carry});
        return block;
    }
    return std::nullopt;
}

}  // namespace sim::hcs12
