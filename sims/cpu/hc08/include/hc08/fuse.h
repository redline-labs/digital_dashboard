// What a compiler writes for one 16-bit operation, as P-code: two loads are a load of a word, and an addition and what it
// carries into the high byte is one of words. From the bytes the decompiler would make
// CONCAT11(b + d + CARRY1(a, c), a + c).
//
// They are handed over as one longer instruction. Where something jumps to the second of them, the decompiler finds
// that instruction by itself there, so a wrong guess costs clarity and nothing else. Two things are taken for granted:
// what was pushed and pulled again is not looked at below the stack pointer, and where the low byte of a result goes
// is not where a high byte is still to be read, by a pointer to it.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "common/pcode.h"
#include "hc08/bytes.h"
#include "hc08/isa.h"
#include "hc08/lift.h"
#include "hc08/semantics.h"

namespace sim::hc08 {

struct Fused {
    size_t instructions;
    pcode::Block meaning;
};

namespace fuse {

using Varnode = pcode::Varnode;
using OpCode = pcode::OpCode;
using Code = std::span<const Insn>;  // from the first instruction on, further than any of these goes

inline constexpr size_t kLongest = 10;

constexpr bool is(const Insn& in, Op op) {
    return in.op == op;
}
constexpr bool is(const Insn& in, Op op, Mode mode) {
    return in.op == op && in.mode == mode;
}
// Whether the branch at `k` is over the `count` instructions behind it.
constexpr bool skips(Code in, size_t k, size_t count) {
    int length = 0;
    for (const Insn& each : in.subspan(k + 1, count)) {
        length += each.length;
    }
    return in[k].mode == Mode::Rel && sext8(in[k].b[0]) == length;
}

// Where a byte is, by what stays the same over a few instructions.
struct Place {
    enum class Base : uint8_t { Zero, Index, Stack } base = Base::Zero;
    uint16_t offset = 0;
    constexpr bool operator==(const Place&) const = default;
};
constexpr std::optional<Place> place_of(const Insn& in) {
    using enum Place::Base;
    switch (in.mode) {
        case Mode::Dir: return Place{Zero, in.b[0]};
        case Mode::Ext: return Place{Zero, in.word()};
        case Mode::Ix: return Place{Index, 0};
        case Mode::Ix1: return Place{Index, in.b[0]};
        case Mode::Ix2: return Place{Index, in.word()};
        case Mode::Sp1: return Place{Stack, in.b[0]};
        case Mode::Sp2: return Place{Stack, in.word()};
        case Mode::None: case Mode::Inh: case Mode::InhA: case Mode::InhX: case Mode::Imm: case Mode::Imm16: case Mode::Rel:
        case Mode::IxPlus: case Mode::Ix1Plus: case Mode::DirDir: case Mode::DirIxP: case Mode::ImmDir:
            return std::nullopt;
    }
    return std::nullopt;
}
constexpr bool are_a_word(const Place& high, const Place& low) {
    return high.base == low.base && low.offset == high.offset + 1;
}
constexpr bool are_a_word(const Insn& high, const Insn& low) {
    const auto h = place_of(high);
    const auto l = place_of(low);
    return h && l && are_a_word(*h, *l);
}
constexpr Varnode address(PcodeDomain& d, const Place& p) {
    switch (p.base) {
        case Place::Base::Zero: return d.constant<2>(p.offset);
        case Place::Base::Index: return d.step<2>(d.hx(), p.offset);
        case Place::Base::Stack: return d.step<2>(d.sp(), p.offset);
    }
    return d.constant<2>(0);
}

constexpr Varnode xa(PcodeDomain& d) {
    return d.copy(pcode_register::word(pcode_register::kX));
}
constexpr void set_xa(PcodeDomain& d, Varnode w) {
    d.set(pcode_register::word(pcode_register::kX), w);
}
constexpr void set_flags_of(PcodeDomain& d, Varnode byte) {
    semantics::logic_flags<1>(d, byte);
}

// ---------------------------------------------------------------------------------------- moves
// PSHA; PULH and PSHX; PULH; TAX, behind which H:X is what was in A and X, or in X and A. The number of instructions.
constexpr size_t moves_to_h(Code in) {
    if (is(in[0], Op::Psha) && is(in[1], Op::Pulh)) {
        return 2;
    }
    return is(in[0], Op::Pshx) && is(in[1], Op::Pulh) && is(in[2], Op::Tax) ? 3 : 0;
}
constexpr size_t to_h(PcodeDomain& d, Code in) {
    const size_t count = moves_to_h(in);
    if (count == 2) {
        d.set_h(d.a());
    } else if (count == 3) {
        d.set_hx(xa(d));
    }
    return count;
}

// A word from memory, its high byte in X or in A. If that goes on to H, it is a pointer.
constexpr size_t loads(PcodeDomain& d, Code in) {
    const auto loads_byte = [](const Insn& one) { return (is(one, Op::Lda) || is(one, Op::Ldx)) && place_of(one); };
    if (!loads_byte(in[0]) || !loads_byte(in[1]) || in[0].op == in[1].op) {
        return 0;
    }
    const bool high_first = are_a_word(in[0], in[1]);
    const Insn& high = in[high_first ? 0 : 1];
    const Insn& low = in[high_first ? 1 : 0];
    const auto place = place_of(high);
    if (!are_a_word(high, low) || (place->base == Place::Base::Index && is(in[0], Op::Ldx))) {
        return 0;  // (the first would change where the second is)
    }
    const Varnode w = d.load_word(address(d, *place));
    const bool in_xa = is(high, Op::Ldx);
    const size_t moves = moves_to_h(in.subspan(2));
    const bool pointer = moves == (in_xa ? 3 : 2);
    if (pointer) {
        d.set_hx(w);
        d.set_a(in_xa ? d.low(w) : d.high(w));
    } else if (in_xa) {
        set_xa(d, w);
    } else {
        d.set_a(d.high(w));
        d.set_x(d.low(w));
    }
    set_flags_of(d, high_first ? d.low(w) : d.high(w));
    return pointer ? 2 + moves : 2;
}

constexpr size_t stores(PcodeDomain& d, Code in) {
    const auto stores_byte = [](const Insn& one) { return (is(one, Op::Sta) || is(one, Op::Stx)) && place_of(one); };
    if (!stores_byte(in[0]) || !stores_byte(in[1]) || in[0].op == in[1].op) {
        return 0;
    }
    const bool high_first = are_a_word(in[0], in[1]);
    const Insn& high = in[high_first ? 0 : 1];
    if (!high_first && !are_a_word(in[1], in[0])) {
        return 0;
    }
    const Varnode w = is(high, Op::Stx) ? xa(d) : d.joined(d.a(), d.x());
    d.store_word(address(d, *place_of(high)), w);
    set_flags_of(d, is(in[1], Op::Sta) ? d.a() : d.x());
    return 2;
}

// ---------------------------------------------------------------------------------------- arithmetic
// INC low; BNE over; INC high
constexpr size_t counts_up(PcodeDomain& d, Code in) {
    if (!is(in[0], Op::Inc) || !is(in[1], Op::Bne) || !is(in[2], Op::Inc) || !skips(in, 1, 1) || !are_a_word(in[2], in[0])) {
        return 0;
    }
    const Varnode at = address(d, *place_of(in[2]));
    const Varnode w = d.step<2>(d.load_word(at), 1);
    d.store_word(at, w);
    const Varnode low = d.low(w);
    const Varnode carried = d.zero<1>(low);
    const auto of = [&](auto&& test) {
        return d.either(d.both(carried, test(d.high(w))), d.both(d.invert(carried), test(low)));
    };
    const Varnode overflow = of([&](Varnode v) { return d.equal(v, d.constant<1>(0x80)); });
    d.set_flags<semantics::kLogic>({d.known(false), overflow, of([&](Varnode v) { return d.sign<1>(v); }),
                                    d.zero<2>(w), d.known(false)});
    return 3;
}

// Z is whether the low byte is zero: BNE over; DEC high; over: DEC low. Behind TST low, or behind a load of the word, high
// byte first, into A and X and on into H:X: the value it had.
constexpr size_t counts_down(PcodeDomain& d, Code in) {
    const bool loaded = is(in[0], Op::Lda) && is(in[1], Op::Ldx) && are_a_word(in[0], in[1]) && moves_to_h(in.subspan(2)) == 2;
    const size_t k = loaded ? 4 : 1;
    const Insn& low = in[k + 2];
    if (!(loaded || is(in[0], Op::Tst)) || !is(in[k], Op::Bne) || !is(in[k + 1], Op::Dec) || !is(low, Op::Dec) ||
        !skips(in, k, 1) || !are_a_word(in[k + 1], low) || place_of(low) != place_of(in[k - (loaded ? 3 : 1)])) {
        return 0;
    }
    if (loaded && place_of(low)->base == Place::Base::Index) {
        return 0;  // (it was another H:X)
    }
    const Varnode at = address(d, *place_of(in[k + 1]));
    const Varnode w = d.load_word(at);
    if (loaded) {
        d.set_hx(w);
        d.set_a(d.high(w));
    }
    const Varnode r = d.step<2>(w, -1);
    d.store_word(at, r);
    const Varnode v = d.low(r);
    d.set_flags<semantics::kLogic>(
        {d.known(false), d.equal(v, d.constant<1>(0x7F)), d.sign<1>(v), d.zero<1>(v), d.known(false)});
    return k + 3;
}

// ADD byte; BCC over; INCX, and SUB byte; BCC over; DECX
constexpr size_t adds_a_byte(PcodeDomain& d, Code in) {
    const bool adds = is(in[0], Op::Add);
    if (!(adds || is(in[0], Op::Sub)) || !is(in[1], Op::Bcc) || !is(in[2], adds ? Op::Inc : Op::Dec, Mode::InhX) || !skips(in, 1, 1)) {
        return 0;
    }
    const Varnode a = d.a();
    const Varnode m = semantics::operand(d, in[0]);
    const auto low = adds ? d.add<1>(a, m) : d.subtract<1>(a, m);
    const Varnode w = xa(d);
    const Varnode wide = d.widened(m);
    const Varnode r = d.out.make(adds ? OpCode::IntAdd : OpCode::IntSub, 2, {w, wide});
    set_xa(d, r);
    const Varnode high = d.high(r);
    const auto of = [&](Varnode carried, Varnode not_carried) {
        return d.either(d.both(low.carry, carried), d.both(d.invert(low.carry), not_carried));
    };
    d.set_flags<semantics::kCompare>({d.known(false),
                                      of(d.equal(high, d.constant<1>(adds ? 0x80 : 0x7F)), low.overflow),
                                      of(d.sign<1>(high), d.sign<1>(low.value)),
                                      of(d.zero<1>(high), d.zero<1>(low.value)), low.carry});
    if (adds) {
        d.set(pcode_register::flag(4), low.half);
    }
    return 3;
}

// COMX; NEGA; BCS over; INCX
constexpr size_t negates(PcodeDomain& d, Code in) {
    if (!is(in[0], Op::Com, Mode::InhX) || !is(in[1], Op::Neg, Mode::InhA) || !is(in[2], Op::Bcs) ||
        !is(in[3], Op::Inc, Mode::InhX) || !skips(in, 2, 1)) {
        return 0;
    }
    const auto low = d.subtract<1>(d.constant<1>(0), d.a());
    const Varnode r = d.out.make(OpCode::IntSub, 2, {d.constant<2>(0), xa(d)});
    set_xa(d, r);
    const Varnode high = d.high(r);
    const auto of = [&](Varnode carried, Varnode not_carried) {
        return d.either(d.both(low.carry, carried), d.both(d.invert(low.carry), not_carried));
    };
    d.set_flags<semantics::kCompare>({d.known(false), of(low.overflow, d.equal(high, d.constant<1>(0x80))),
                                      of(d.sign<1>(low.value), d.sign<1>(high)), of(d.known(false), d.zero<1>(high)), low.carry});
    return 4;
}

// LSLA; ROLX and LSRX; RORA on X:A, LSLX; ROLA and LSRA; RORX on A:X. To the right the high byte goes first, and the
// flags are the last one's.
constexpr size_t shifts(PcodeDomain& d, Code in) {
    const bool left = is(in[0], Op::Lsl) && is(in[1], Op::Rol);
    const bool right = (is(in[0], Op::Lsr) || is(in[0], Op::Asr)) && is(in[1], Op::Ror);
    const auto in_register = [](const Insn& one) { return one.mode == Mode::InhA || one.mode == Mode::InhX; };
    if (!(left || right) || !in_register(in[0]) || !in_register(in[1]) || in[0].mode == in[1].mode) {
        return 0;
    }
    const bool in_xa = in[left ? 1 : 0].mode == Mode::InhX;
    const Varnode w = in_xa ? xa(d) : d.joined(d.a(), d.x());
    const Varnode r = d.out.make(left ? OpCode::IntLeft : is(in[0], Op::Asr) ? OpCode::IntSRight : OpCode::IntRight, 2,
                                 {w, d.constant<2>(1)});
    if (in_xa) {
        set_xa(d, r);
    } else {
        d.set_a(d.high(r));
        d.set_x(d.low(r));
    }
    const Varnode last = left ? d.high(r) : d.low(r);
    const Varnode carry = d.bit<2>(w, left ? 15 : 0);
    const Varnode n = d.sign<1>(last);
    d.set_flags<semantics::kCompare>({d.known(false), d.differ(n, carry), n, d.zero<1>(last), carry});
    return 2;
}

// Whether a word is zero: LDA of one half; ORA of the other
constexpr size_t tests_zero(PcodeDomain& d, Code in) {
    if (!is(in[0], Op::Lda) || !is(in[1], Op::Ora) || !(are_a_word(in[0], in[1]) || are_a_word(in[1], in[0]))) {
        return 0;
    }
    const Varnode w = d.load_word(address(d, *place_of(in[are_a_word(in[0], in[1]) ? 0 : 1])));
    const Varnode r = d.either_bit(d.high(w), d.low(w));
    d.set_a(r);
    d.set_flags<semantics::kLogic>({d.known(false), d.known(false), d.sign<1>(r), d.zero<2>(w), d.known(false)});
    return 2;
}

// A byte that an operation on words takes: a number, in memory, or what is in A or X.
struct Source {
    enum class Kind : uint8_t { Number, Memory, A, X } kind = Kind::A;
    uint8_t number = 0;
    Place place{};
};
constexpr Varnode value(PcodeDomain& d, const Source& s) {
    switch (s.kind) {
        case Source::Kind::Number: return d.constant<1>(s.number);
        case Source::Kind::Memory: return d.load(address(d, s.place));
        case Source::Kind::A: return d.a();
        case Source::Kind::X: return d.x();
    }
    return d.constant<1>(0);
}
constexpr Varnode word_of(PcodeDomain& d, const Source& high, const Source& low) {
    using enum Source::Kind;
    if (high.kind == Number && low.kind == Number) {
        return d.constant<2>((uint32_t{high.number} << 8) | low.number);
    }
    if (high.kind == Memory && low.kind == Memory && are_a_word(high.place, low.place)) {
        return d.load_word(address(d, high.place));
    }
    if (high.kind == X && low.kind == A) {
        return xa(d);
    }
    return high.kind == Number && high.number == 0 ? d.widened(value(d, low)) : d.joined(value(d, high), value(d, low));
}

// The places as they are at the first instruction, whatever has been pushed since, or put into H:X by TSX.
struct Operands {
    int pushed = 0;
    std::optional<int> index;  // H:X, if it is this far above SP

    constexpr std::optional<Place> place(const Insn& in) const {
        auto p = place_of(in);
        if (p && p->base == Place::Base::Index && index) {
            p = Place{Place::Base::Stack, uint16_t(p->offset + *index)};
        } else if (p && p->base == Place::Base::Stack) {
            p->offset = uint16_t(p->offset - pushed);
        }
        const bool was_pushed = p && p->base == Place::Base::Stack && uint16_t(-p->offset) < pushed;
        return was_pushed ? std::nullopt : p;
    }
    constexpr std::optional<Source> source(const Insn& in) const {
        if (in.mode == Mode::Imm) {
            return Source{.kind = Source::Kind::Number, .number = in.b[0]};
        }
        const auto p = place(in);
        return p ? std::optional(Source{.kind = Source::Kind::Memory, .place = *p}) : std::nullopt;
    }
};

// [LDA low]; ADD low; the sum is stored or pushed; LDA high, or TXA, or CLRA; ADC high; and the same with SUB and SBC. The
// result goes to memory, or, if its low byte was pushed, to X:A or H:X. With neither it is a comparison.
constexpr size_t arithmetic(PcodeDomain& d, Code in) {
    using enum Source::Kind;
    Operands now;
    size_t k = 0;
    Source a_low;
    const bool loaded = is(in[0], Op::Lda);
    if (loaded) {
        const auto from = now.source(in[k++]);
        if (!from) {
            return 0;
        }
        a_low = *from;
    }
    const bool adds = is(in[k], Op::Add);
    if (!adds && !is(in[k], Op::Sub) && !is(in[k], Op::Cmp)) {
        return 0;
    }
    const bool compares = is(in[k], Op::Cmp);
    const auto b_low = now.source(in[k++]);
    if (!b_low) {
        return 0;
    }

    const auto passes_tsx = [&] {
        if (is(in[k], Op::Tsx)) {
            now.index = 1 - now.pushed;
            k++;
        }
    };
    std::optional<Place> to_low;
    passes_tsx();
    if (is(in[k], Op::Sta)) {
        to_low = now.place(in[k++]);
        passes_tsx();
    } else if (is(in[k], Op::Psha)) {
        now.pushed = 1;
        k++;
        passes_tsx();
    }
    if (compares && (to_low || now.pushed != 0)) {
        return 0;
    }

    Source a_high;
    if (is(in[k], Op::Txa)) {
        if (now.index) {
            return 0;  // (it is SP's by now)
        }
        a_high.kind = X;
    } else if (is(in[k], Op::Clr, Mode::InhA)) {
        a_high.kind = Number;
    } else if (const auto from = now.source(in[k]); is(in[k], Op::Lda) && from) {
        a_high = *from;
    } else {
        return 0;
    }
    k++;
    passes_tsx();
    if (!is(in[k], adds ? Op::Adc : Op::Sbc)) {
        return 0;
    }
    const auto b_high = now.source(in[k++]);
    if (!b_high || (to_low && ((a_high.kind == Memory && a_high.place == *to_low) ||
                               (b_high->kind == Memory && b_high->place == *to_low)))) {
        return 0;
    }

    enum class To : uint8_t { Nowhere, Memory, Xa, Hx } to = To::Nowhere;
    if (to_low) {
        passes_tsx();
        const auto to_high = now.place(in[k]);
        if (!is(in[k++], Op::Sta) || !to_high || !are_a_word(*to_high, *to_low)) {
            return 0;
        }
        to = To::Memory;
    } else if (now.pushed != 0) {
        if (is(in[k], Op::Tax) && is(in[k + 1], Op::Pula)) {
            to = To::Xa;
            k += 2;
        } else if (is(in[k], Op::Psha) && is(in[k + 1], Op::Pulh) && is(in[k + 2], Op::Pulx)) {
            to = To::Hx;
            k += 3;
        } else {
            return 0;
        }
    }

    const Varnode a = word_of(d, a_high, a_low);
    const Varnode b = word_of(d, *b_high, *b_low);
    const auto r = adds ? d.add<2>(a, b) : d.subtract<2>(a, b);
    const Varnode high = d.high(r.value);
    const Varnode n = d.sign<2>(r.value);
    const Varnode overflow = to == To::Memory ? d.known(false) : r.overflow;
    d.set_flags<semantics::kCompare>({d.known(false), overflow, n, d.zero<1>(high), r.carry});
    if (adds) {
        const Varnode bits = d.out.make(OpCode::IntXor, 2, {d.out.make(OpCode::IntXor, 2, {a, b}), r.value});
        d.set(pcode_register::flag(4), d.bit<2>(bits, 12));
    }
    if (to == To::Memory) {
        d.store_word(address(d, {to_low->base, uint16_t(to_low->offset - 1)}), r.value);
    }
    if (now.index && to != To::Hx) {
        d.set_hx(d.step<2>(d.sp(), *now.index));
    }
    switch (to) {
        case To::Nowhere: case To::Memory: d.set_a(high); break;
        case To::Xa: set_xa(d, r.value); break;
        case To::Hx:
            d.set_hx(r.value);
            d.set_a(high);
            break;
    }
    return k;
}

}  // namespace fuse

// The first instructions of `in` as one, if they are one operation. There have to be fuse::kLongest; what is behind the
// end of the code is Illegal.
constexpr std::optional<Fused> lift_fused(std::span<const Insn, fuse::kLongest> in) {
    for (const auto f : {fuse::arithmetic, fuse::counts_down, fuse::loads, fuse::to_h, fuse::stores, fuse::counts_up,
                         fuse::adds_a_byte, fuse::negates, fuse::shifts, fuse::tests_zero}) {
        Fused out{0, {}};
        PcodeDomain d{out.meaning, 0};  // (none of them jumps)
        out.instructions = f(d, in);
        if (out.instructions != 0) {
            return out;
        }
    }
    return std::nullopt;
}

}  // namespace sim::hc08
