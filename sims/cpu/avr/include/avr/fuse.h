// What a compiler writes for one 16-bit operation, two or three instructions mostly, as P-code: ADD and ADC are an addition of
// words, two LDs a load of one. From the bytes the decompiler would make CONCAT11(b + d + CARRY1(a, c), a + c).
//
// They are handed over as one longer instruction. Where something jumps to the second of them, the decompiler finds
// that instruction by itself there, so a wrong guess costs clarity and nothing else.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "avr/isa.h"
#include "avr/lift.h"
#include "avr/semantics.h"
#include "common/pcode.h"

namespace sim::avr {

struct Fused {
    size_t instructions;
    pcode::Block meaning;
};

namespace fuse {

using Varnode = pcode::Varnode;
using OpCode = pcode::OpCode;
using Pair = std::span<const Insn, 2>;

constexpr bool are(Pair in, Op first, Op second) {
    return in[0].op == first && in[1].op == second;
}
constexpr bool is_low(unsigned low, unsigned high) {
    return (low & 1) == 0 && high == low + 1;
}
constexpr Varnode high_of(PcodeDomain& d, Varnode w) {
    return d.out.make(OpCode::SubPiece, 1, {w, pcode::constant(1, 4)});
}
constexpr Varnode low_of(PcodeDomain& d, Varnode w) {
    return d.out.make(OpCode::SubPiece, 1, {w, pcode::constant(0, 4)});
}
constexpr Varnode word_of(PcodeDomain& d, unsigned low, unsigned high) {
    return is_low(low, high) ? d.pair(low)
                             : d.out.make(OpCode::Piece, 2, {pcode_register::byte(high), pcode_register::byte(low)});
}

// The flags are the high byte's, which are the word's but for Z after an addition.
constexpr bool arithmetic(PcodeDomain& d, Pair in) {
    const auto& [x, y] = std::array{in[0], in[1]};
    const bool adds = are(in, Op::Add, Op::Adc) || are(in, Op::Adc, Op::Adc);
    const bool compares = are(in, Op::Cp, Op::Cpc) || are(in, Op::Cpc, Op::Cpc) || are(in, Op::Cpi, Op::Cpc);
    const bool constants = are(in, Op::Subi, Op::Sbci) || are(in, Op::Sbci, Op::Sbci);
    const bool subtracts = are(in, Op::Sub, Op::Sbc) || are(in, Op::Sbc, Op::Sbc);
    if (!(adds || compares || constants || subtracts) || !is_low(x.rd, y.rd) || ((adds || subtracts) && y.rr == x.rd)) {
        return false;
    }
    const bool carries = x.op == y.op;
    const auto a = d.pair(x.rd);
    const auto b = constants            ? d.constant<2>(uint32_t{x.k} | (uint32_t{y.k} << 8))
                   : x.op == Op::Cpi ? d.out.make(OpCode::Piece, 2, {pcode_register::byte(y.rr), d.constant<1>(x.k)})
                                        : word_of(d, x.rr, y.rr);
    const auto r = adds ? (carries ? d.add<2>(a, b, d.c()) : d.add<2>(a, b))
                        : (carries ? d.subtract<2>(a, b, d.c()) : d.subtract<2>(a, b));
    const auto whole = d.zero<2>(r.value);
    const auto z = adds ? d.zero<1>(high_of(d, r.value)) : carries ? d.both(whole, d.status(1)) : whole;
    d.set_flags<sreg::kArithmetic>({r.half, r.less, r.overflow, d.sign<2>(r.value), z, r.carry});
    if (!compares) {
        d.set_pair(x.rd, r.value);
    }
    return true;
}

constexpr bool logic(PcodeDomain& d, Pair in) {
    const auto& [x, y] = std::array{in[0], in[1]};
    const bool constants = x.op == Op::Andi || x.op == Op::Ori;
    const bool registers = x.op == Op::And || x.op == Op::Or || x.op == Op::Eor;
    if (x.op != y.op || !(constants || registers) || !is_low(x.rd, y.rd) || (registers && y.rr == x.rd)) {
        return false;
    }
    const auto a = d.pair(x.rd);
    const auto b = constants ? d.constant<2>(uint32_t{x.k} | (uint32_t{y.k} << 8)) : word_of(d, x.rr, y.rr);
    const OpCode code = x.op == Op::And || x.op == Op::Andi ? OpCode::IntAnd : x.op == Op::Eor ? OpCode::IntXor : OpCode::IntOr;
    const auto r = d.out.make(code, 2, {a, b});
    const auto n = d.sign<2>(r);
    d.set_flags<semantics::kLogic>({d.known(false), n, d.known(false), n, d.zero<1>(high_of(d, r)), d.known(false)});
    d.set_pair(x.rd, r);
    return true;
}

// OR of a word's two halves: whether it is zero
constexpr bool zero_test(PcodeDomain& d, std::span<const Insn, 1> in) {
    const auto [low, high] = std::minmax(in[0].rd, in[0].rr);
    if (in[0].op != Op::Or || !is_low(low, high)) {
        return false;
    }
    const auto z = d.zero<2>(d.pair(low));
    const auto r = d.out.make(OpCode::IntOr, 1, {d.reg(in[0].rd), d.reg(in[0].rr)});
    const auto n = d.sign<1>(r);
    d.set_flags<semantics::kLogic>({d.known(false), n, d.known(false), n, z, d.known(false)});
    d.set_reg(in[0].rd, r);
    return true;
}

// To the right the high byte goes first, and the flags are the low one's.
constexpr bool shift(PcodeDomain& d, Pair in) {
    const auto& [x, y] = std::array{in[0], in[1]};
    if (y.op != Op::Ror || (x.op != Op::Lsr && x.op != Op::Asr && x.op != Op::Ror) || !is_low(y.rd, x.rd)) {
        return false;
    }
    const auto a = d.pair(y.rd);
    auto r = d.out.make(x.op == Op::Asr ? OpCode::IntSRight : OpCode::IntRight, 2, {a, d.constant<2>(1)});
    if (x.op == Op::Ror) {
        r = d.out.make(OpCode::IntOr, 2, {r, d.out.make(OpCode::IntLeft, 2, {d.number<2>(d.c()), d.constant<2>(15)})});
    }
    const auto carry = d.bit<2>(a, 0);
    const auto low = low_of(d, r);
    const auto n = d.sign<1>(low);
    d.set_flags<semantics::kLogic | sreg::kC>({d.known(false), carry, d.differ(n, carry), n, d.zero<1>(low), carry});
    d.set_pair(y.rd, r);
    return true;
}

// Where an access is, from what the pointer holds before it, and what it adds to the pointer.
struct Access {
    bool store = false;
    bool flash = false;
    int at = 0;
    int moves = 0;
};
constexpr std::optional<Access> access_of(const Insn& in) {
    switch (in.op) {
        case Op::Ldd: return Access{.at = in.k};
        case Op::LdX: return Access{};
        case Op::LdInc: return Access{.moves = 1};
        case Op::LdDec: return Access{.at = -1, .moves = -1};
        case Op::Std: return Access{.store = true, .at = in.k};
        case Op::StX: return Access{.store = true};
        case Op::StInc: return Access{.store = true, .moves = 1};
        case Op::StDec: return Access{.store = true, .at = -1, .moves = -1};
        case Op::Lpm: return Access{.flash = true};
        case Op::LpmInc: return Access{.flash = true, .moves = 1};
        case Op::Illegal: case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls:
        case Op::Fmulsu: case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cpse: case Op::Cp:
        case Op::Sub: case Op::Adc: case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci:
        case Op::Subi: case Op::Ori: case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com:
        case Op::Neg: case Op::Swap: case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld:
        case Op::Bst: case Op::Lds: case Op::Sts: case Op::Push: case Op::Pop: case Op::Spm: case Op::In: case Op::Out:
        case Op::Sbi: case Op::Cbi: case Op::Sbic: case Op::Sbis: case Op::Rjmp: case Op::Rcall: case Op::Jmp:
        case Op::Call: case Op::Ijmp: case Op::Icall: case Op::Ret: case Op::Reti: case Op::Brbs: case Op::Brbc:
        case Op::Sbrc: case Op::Sbrs: case Op::Bset: case Op::Bclr: case Op::Sleep: case Op::Break: case Op::Wdr:
            return std::nullopt;
    }
    return std::nullopt;
}
struct WordAccess {
    Access whole;
    bool low_first = true;
};
constexpr std::optional<WordAccess> word_access(Pair in) {
    const auto a = access_of(in[0]);
    const auto b = access_of(in[1]);
    if (!a || !b || a->store != b->store || a->flash != b->flash || in[0].rr != in[1].rr) {
        return std::nullopt;
    }
    const int second = a->moves + b->at;
    if (second != a->at + 1 && second != a->at - 1) {
        return std::nullopt;
    }
    const bool low_first = second > a->at;
    return WordAccess{{a->store, a->flash, low_first ? a->at : second, a->moves + b->moves}, low_first};
}
constexpr Varnode load_word(PcodeDomain& d, const Access& a, Varnode p) {
    const auto at = d.step(p, a.at);
    return d.out.make(OpCode::Load, 2, {a.flash ? d.out.make(OpCode::IntZext, 4, {at}) : d.in_data(at)});
}

constexpr bool through_a_pointer(PcodeDomain& d, Pair in) {
    const auto w = word_access(in);
    if (!w) {
        return false;
    }
    const unsigned low = in[w->low_first ? 0 : 1].rd;
    const unsigned pointer = in[0].rr;
    if (!is_low(low, in[w->low_first ? 1 : 0].rd) || (low == pointer && (!w->whole.store || w->whole.moves != 0))) {
        return false;  // (the first would change where the second goes)
    }
    const auto p = d.pair(pointer);
    if (w->whole.store) {
        const auto v = d.pair(low);
        d.out.add(OpCode::Store, {}, {d.in_data(d.step(p, w->whole.at)), v});
    } else {
        d.set_pair(low, load_word(d, w->whole, p));
    }
    if (w->whole.moves != 0) {
        d.set_pair(pointer, d.step(p, w->whole.moves));
    }
    return true;
}

// LD r0, Z+; LD r31, Z; MOV r30, r0: a pointer replaced by what it points to
constexpr bool through_r0(PcodeDomain& d, std::span<const Insn, 3> in) {
    const auto w = word_access(in.first<2>());
    const Insn& move = in[2];
    if (!w || w->whole.store || !w->low_first || in[0].rd != 0 || move.op != Op::Mov || move.rr != 0 ||
        !is_low(move.rd, in[1].rd) || move.rd == 0) {
        return false;
    }
    const auto p = d.pair(in[0].rr);
    const auto v = load_word(d, w->whole, p);
    d.set_reg(0, low_of(d, v));
    if (w->whole.moves != 0) {
        d.set_pair(in[0].rr, d.step(p, w->whole.moves));
    }
    d.set_pair(move.rd, v);
    return true;
}

// A variable, a register of the chip that has two bytes, or SP
constexpr bool at_an_address(PcodeDomain& d, Pair in) {
    const auto loads = [](Op op) { return op == Op::Lds || op == Op::In; };
    const auto stores = [](Op op) { return op == Op::Sts || op == Op::Out; };
    const bool store = stores(in[0].op) && stores(in[1].op);
    if (!store && !(loads(in[0].op) && loads(in[1].op))) {
        return false;
    }
    const Insn& low = in[in[0].k < in[1].k ? 0 : 1];
    const Insn& high = in[in[0].k < in[1].k ? 1 : 0];
    const bool one_place = low.k == kSpl || low.k > kSreg || (low.k >= 0x20 && high.k < kSpl);
    if (!is_low(low.rd, high.rd) || high.k != low.k + 1 || !one_place) {
        return false;
    }
    Varnode place = d.at(low.k);
    place.size = 2;
    if (store) {
        d.set(place, d.pair(low.rd));
    } else {
        d.set_pair(low.rd, place);
    }
    return true;
}

// CLR r25; SBRC r24, 7; COM r25: a byte made a word, with its sign
constexpr bool extends_sign(PcodeDomain& d, std::span<const Insn, 3> in) {
    const Insn& clear = in[0];
    const Insn& skip = in[1];
    const unsigned high = clear.rd;
    if (clear.op != Op::Eor || clear.rr != high || skip.op != Op::Sbrc || skip.bit != 7 || !is_low(skip.rd, high) ||
        in[2].op != Op::Com || in[2].rd != high) {
        return false;
    }
    const auto v = d.reg(skip.rd);
    const auto negative = d.sign<1>(v);
    const auto r = d.out.make(OpCode::IntSext, 2, {v});
    d.set(d.c(), d.either(d.c(), negative));
    d.set_flags<semantics::kLogic>({d.known(false), negative, d.known(false), negative, d.invert(negative), d.known(false)});
    d.set_pair(skip.rd, r);
    return true;
}

}  // namespace fuse

// The first instructions of `in` as one, if they are one operation.
constexpr std::optional<Fused> lift_fused(std::span<const Insn, 3> in) {
    const auto attempt = [](auto&& f, auto part) -> std::optional<Fused> {
        Fused out{part.size(), {}};
        PcodeDomain d{out.meaning, 0, 0};  // (none of them jumps)
        return f(d, part) ? std::optional(out) : std::nullopt;
    };
    for (const auto f : {fuse::through_r0, fuse::extends_sign}) {
        if (auto found = attempt(f, in)) {
            return found;
        }
    }
    for (const auto f : {fuse::arithmetic, fuse::logic, fuse::shift, fuse::through_a_pointer, fuse::at_an_address}) {
        if (auto found = attempt(f, in.first<2>())) {
            return found;
        }
    }
    return attempt(fuse::zero_test, in.first<1>());
}

}  // namespace sim::avr
