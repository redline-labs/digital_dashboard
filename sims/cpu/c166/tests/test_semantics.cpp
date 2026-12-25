// The shared semantics (c166/semantics.h), mostly at compile time.
//
// Two different things are checked. What an instruction does is held against results worked out from the instruction set
// manual: the interpreter, the JIT and the decompiler now share one description, so comparing them with each other says
// nothing about whether it is right. And an instruction's P-code, run, is held against the interpreter: that checks the
// decompiler's half, its values and its idea of where operands are. The static_asserts do it for one encoding of each
// kind; the test does it for every encoding there is, on random states.
#include <random>
#include <set>
#include <string>
#include <utility>

#include "c166/decode.h"
#include "c166/interp.h"
#include "c166/lift.h"
#include "flat_memory.h"
#include "mctest/test.h"

using namespace sim::c166;
using sim::c166::test::FlatMemory;

namespace {

constexpr uint32_t kPc = 0xC0'1000;
constexpr uint16_t N = psw::kN, C = psw::kC, V = psw::kV, Z = psw::kZ, E = psw::kE;

// ---------------------------------------------------------------------------------- against the manual

struct After {
    uint16_t value = 0;
    uint16_t flags = 0;
    bool operator==(const After&) const = default;
};

// `op r1, r2` (or on RL1 and RL2)
constexpr After alu(Op op, uint16_t a, uint16_t b, uint16_t flags = 0, bool byte = false) {
    CpuState s;
    s.r[1] = a;
    s.r[2] = b;
    s.psw = flags;
    FlatMemory m(s);
    Insn in;
    in.op = op;
    in.byte = byte;
    const auto r = uint8_t(byte ? 2 : 1);
    in.a = {Mode::Reg, r, 0};
    in.b = {Mode::Reg, uint8_t(2 * r), 0};
    const Interp<FlatMemory> d(m, s);
    return perform(d, in) ? After{s.r[1], s.psw} : throw op;
}

static_assert(alu(Op::Add, 0x7FFF, 1) == After{0x8000, N | V});
static_assert(alu(Op::Add, 0xFFFF, 1) == After{0, C | Z});
static_assert(alu(Op::Add, 0x8000, 0x8000) == After{0, C | V | Z | E});
static_assert(alu(Op::Add, 0x127F, 0x0001, 0, true) == After{0x1280, N | V});  // RH1 stays
static_assert(alu(Op::Add, 0x12FF, 0x0080, 0, true) == After{0x127F, C | V | E});
static_assert(alu(Op::Add, 1, 1, N | C | V | Z | E) == After{2, 0});
static_assert(alu(Op::Addc, 0xFFFF, 0, C) == After{0, C});  // Z was clear, and stays so
static_assert(alu(Op::Addc, 0xFFFF, 0, C | Z) == After{0, C | Z});
static_assert(alu(Op::Addc, 0x7FFF, 0, C) == After{0x8000, N | V});
static_assert(alu(Op::Addc, 0x8000, 0xFFFF, C) == After{0x8000, N | C});
static_assert(alu(Op::Sub, 0, 1) == After{0xFFFF, N | C});
static_assert(alu(Op::Sub, 0x8000, 1) == After{0x7FFF, V});
static_assert(alu(Op::Sub, 5, 5) == After{0, Z});
static_assert(alu(Op::Subc, 5, 5, C | Z) == After{0xFFFF, N | C});
static_assert(alu(Op::Subc, 0x8000, 0x7FFF, C) == After{0, V});
static_assert(alu(Op::Subc, 6, 5, C | Z) == After{0, Z});
static_assert(alu(Op::Cmp, 3, 7) == After{3, N | C});
static_assert(alu(Op::And, 0xF0F0, 0x8000, C | V) == After{0x8000, N | E});
static_assert(alu(Op::Or, 0, 0, C | V) == After{0, Z});
static_assert(alu(Op::Xor, 0xFFFF, 0x7FFF) == After{0x8000, N});
static_assert(alu(Op::Mov, 9, 0x8000, C | V | Z) == After{0x8000, N | C | V | E});
// (MOVBZ and MOVBS here are of R1's own low byte)
static_assert(alu(Op::MovBz, 0xFF80, 0, C | N) == After{0x0080, C});
static_assert(alu(Op::MovBz, 0xFF00, 0, V) == After{0, V | Z});
static_assert(alu(Op::MovBs, 0x0080, 0, E) == After{0xFF80, N});
static_assert(alu(Op::Neg, 0x8000, 0) == After{0x8000, N | C | V | E});
static_assert(alu(Op::Neg, 0, 0) == After{0, Z});
static_assert(alu(Op::Neg, 1, 0) == After{0xFFFF, N | C});
static_assert(alu(Op::Cpl, 0xFFFF, 0, C | V) == After{0, Z});
static_assert(alu(Op::Cpl, 0x8000, 0) == After{0x7FFF, E});

// Where a pointer in R1 is afterwards, and where the operand was.
constexpr bool steps(Mode mode, bool byte, uint16_t from, uint16_t to, uint16_t at) {
    for (const bool store : {false, true}) {
        CpuState s;
        s.dpp = {0, 1, 2, 3};
        s.r[1] = from;
        s.r[2] = 0x5AA5;
        FlatMemory m(s);
        const uint16_t there = byte ? uint16_t(m.read8(at)) : m.read16(at);
        Insn in;
        in.op = Op::Mov;
        in.byte = byte;
        const Operand pointer{mode, 1, 0};
        const Operand value{Mode::Reg, uint8_t(byte ? 4 : 2), 0};
        in.a = store ? pointer : value;
        in.b = store ? value : pointer;
        const Interp<FlatMemory> d(m, s);
        perform(d, in);
        const uint16_t got = store ? (byte ? uint16_t(m.read8(at)) : m.read16(at)) : d.read<2>({Mode::Reg, 2, 0});
        const uint16_t want = store ? (byte ? 0xA5 : 0x5AA5) : byte ? uint16_t(0x5A00 | there) : there;
        if (s.r[1] != to || got != want) {
            return false;
        }
    }
    return true;
}
static_assert(steps(Mode::Ind, false, 0xC900, 0xC900, 0xC900) && steps(Mode::Ind, true, 0xC901, 0xC901, 0xC901));
static_assert(steps(Mode::IndInc, false, 0xC900, 0xC902, 0xC900) && steps(Mode::IndInc, true, 0xC900, 0xC901, 0xC900));
static_assert(steps(Mode::IndDec, false, 0xC900, 0xC8FE, 0xC8FE) && steps(Mode::IndDec, true, 0xC900, 0xC8FF, 0xC8FF));

constexpr void run(FlatMemory& m, CpuState& s, const Insn& in) {
    const Interp<FlatMemory> d(m, s);
    if (!perform(d, in)) {
        throw in.op;
    }
}

// Shifts of R1, by a number in the instruction and by R2 alike.
constexpr After shift(Op op, uint16_t a, uint16_t n) {
    const After by_register = alu(op, a, n, C | V | E);
    CpuState s;
    s.r[1] = a;
    s.psw = C | V | E;
    FlatMemory m(s);
    Insn in;
    in.op = op;
    in.a = {Mode::Reg, 1, 0};
    in.b = {Mode::Imm, 0, n};
    run(m, s, in);
    return After{s.r[1], s.psw} == by_register ? by_register : throw op;
}
static_assert(shift(Op::Shl, 0x8001, 1) == After{0x0002, C});
static_assert(shift(Op::Shl, 0x4001, 1) == After{0x8002, N});
static_assert(shift(Op::Shl, 0x0001, 15) == After{0x8000, N});
static_assert(shift(Op::Shl, 0x0002, 15) == After{0, C | Z});
static_assert(shift(Op::Shl, 0x0004, 15) == After{0, Z});  // to the left, what is lost leaves no V
static_assert(shift(Op::Shl, 0x1234, 0) == After{0x1234, 0});
static_assert(shift(Op::Shr, 0x0003, 1) == After{0x0001, C});
static_assert(shift(Op::Shr, 0x0003, 2) == After{0, C | V | Z});
static_assert(shift(Op::Shr, 0x0001, 2) == After{0, V | Z});
static_assert(shift(Op::Shr, 0x8000, 15) == After{0x0001, 0});
static_assert(shift(Op::Shr, 0x8000, 0) == After{0x8000, N});
static_assert(shift(Op::Ashr, 0x8000, 15) == After{0xFFFF, N});
static_assert(shift(Op::Ashr, 0x8003, 2) == After{0xE000, N | C | V});
static_assert(shift(Op::Ashr, 0x7FFF, 1) == After{0x3FFF, C});
static_assert(shift(Op::Rol, 0x8001, 1) == After{0x0003, C});
static_assert(shift(Op::Rol, 0x8001, 4) == After{0x0018, 0});
static_assert(shift(Op::Rol, 0x8001, 0) == After{0x8001, N});
static_assert(shift(Op::Ror, 0x0001, 1) == After{0x8000, N | C});
static_assert(shift(Op::Ror, 0x0003, 2) == After{0xC000, N | C | V});
static_assert(shift(Op::Ror, 0x0001, 2) == After{0x4000, V});
static_assert(alu(Op::Shl, 1, 0x0014) == After{0x0010, 0});  // four bits of the count count

struct Product {
    uint32_t md = 0;
    uint16_t flags = 0;
    bool operator==(const Product&) const = default;
};
// MUL and MULU of R1 and R2; DIV and its kin of `md` by R1, whose quotient is the low half and remainder the high one
constexpr Product md_of(Op op, uint16_t a, uint16_t b, uint32_t md = 0) {
    CpuState s;
    s.r[1] = a;
    s.r[2] = b;
    s.mdl = uint16_t(md);
    s.mdh = uint16_t(md >> 16);
    s.psw = C | V | E;
    FlatMemory m(s);
    Insn in;
    in.op = op;
    in.a = {Mode::Reg, 1, 0};
    in.b = {Mode::Reg, 2, 0};
    run(m, s, in);
    return {(uint32_t(s.mdh) << 16) | s.mdl, s.psw};
}
static_assert(md_of(Op::Mulu, 0xFFFF, 0xFFFF) == Product{0xFFFE'0001, N | V});
static_assert(md_of(Op::Mulu, 0x00FF, 0x0101) == Product{0xFFFF, 0});
static_assert(md_of(Op::Mulu, 0x0100, 0x0100) == Product{0x1'0000, V});
static_assert(md_of(Op::Mulu, 0, 0xFFFF) == Product{0, Z});
static_assert(md_of(Op::Mul, 0xFFFF, 0xFFFF) == Product{1, 0});
static_assert(md_of(Op::Mul, 0xFFFF, 1) == Product{0xFFFF'FFFF, N});
static_assert(md_of(Op::Mul, 0x8000, 0x8000) == Product{0x4000'0000, V});
static_assert(md_of(Op::Mul, 0x0100, 0x0080) == Product{0x8000, V});  // one more than a signed word holds
static_assert(md_of(Op::Mul, 0x0100, 0xFF80) == Product{0xFFFF'8000, N});

constexpr Product divided(Op op, uint32_t md, uint16_t by) {
    return md_of(op, by, 0, md);
}
static_assert(divided(Op::Divu, 0xABCD'0007, 2) == Product{0x0001'0003, 0});  // of MDL alone
static_assert(divided(Op::Divu, 0xFFFF, 1) == Product{0x0000'FFFF, N});
static_assert(divided(Op::Divu, 1, 2) == Product{0x0001'0000, Z});
static_assert(divided(Op::Div, 0xFFF9, 2) == Product{0xFFFF'FFFD, N});  // -7 / 2 = -3, and -1 is left
static_assert(divided(Op::Div, 7, 0xFFFE) == Product{0x0001'FFFD, N});  // 7 / -2 = -3, and 1 is left
static_assert(divided(Op::Divlu, 0x0001'0000, 2) == Product{0x0000'8000, N});
static_assert(divided(Op::Divlu, 0x1234'5678, 0x2000) == Product{0x1678'91A2, N});
static_assert(divided(Op::Divl, 0xFFFF'0000, 0x0010) == Product{0x0000'F000, N});  // -65536 / 16
static_assert(divided(Op::Divl, 0x0000'8000, 0xFFFF) == Product{0x0000'8000, N});  // 32768 / -1 fits
// too big, and by zero: V, and nothing else is defined
static_assert((divided(Op::Divlu, 0x0002'0000, 2).flags & (C | V)) == V && (divided(Op::Divl, 0x8000, 1).flags & (C | V)) == V);
static_assert((divided(Op::Div, 0x8000, 0xFFFF).flags & (C | V)) == V && (divided(Op::Divu, 1, 0).flags & (C | V)) == V);

static_assert(alu(Op::Prior, 9, 0x8000, N | C | V | E) == After{0, 0});
static_assert(alu(Op::Prior, 9, 0x0001) == After{15, 0});
static_assert(alu(Op::Prior, 9, 0x00FF) == After{8, 0});
static_assert(alu(Op::Prior, 9, 0) == After{0, Z});

// `op R1.to, R2.from`
constexpr After bits(Op op, uint16_t a, unsigned to, uint16_t b, unsigned from) {
    CpuState s;
    s.r[1] = a;
    s.r[2] = b;
    s.psw = C | V | E;
    FlatMemory m(s);
    Insn in;
    in.op = op;
    in.aux = uint8_t((from << 4) | to);
    in.a = {Mode::Reg, 1, 0};
    in.b = {Mode::Reg, 2, 0};
    run(m, s, in);
    return {s.r[1], s.psw};
}
static_assert(bits(Op::Bmov, 0x0000, 15, 0x0008, 3) == After{0x8000, N});
static_assert(bits(Op::Bmov, 0xFFFF, 0, 0xFFF7, 3) == After{0xFFFE, Z});
static_assert(bits(Op::Bmovn, 0xFFFF, 4, 0x0001, 0) == After{0xFFEF, N});  // N and Z are the source's
static_assert(bits(Op::Bmovn, 0x0000, 4, 0xFFFE, 0) == After{0x0010, Z});
constexpr bool two_bits(Op op, unsigned truth) {  // truth: the result for 00, 01, 10 and 11, from bit 0
    constexpr uint16_t kFlags[] = {Z, uint16_t(N | V), uint16_t(N | V), uint16_t(C | V)};
    for (unsigned k = 0; k < 4; k++) {
        const uint16_t a = (k & 1) != 0 ? 0x0010 : 0;
        const uint16_t want = op == Op::Bcmp ? a : (truth >> k & 1) != 0 ? 0x0010 : 0;
        if (bits(op, a, 4, (k & 2) != 0 ? 0x0200 : 0xFDFF, 9) != After{want, kFlags[k]}) {
            return false;
        }
    }
    return true;
}
static_assert(two_bits(Op::Band, 0b1000) && two_bits(Op::Bor, 0b1110) && two_bits(Op::Bxor, 0b0110) && two_bits(Op::Bcmp, 0));

constexpr After after(uint16_t word0, uint16_t word1, uint16_t r1, uint16_t flags = 0) {
    CpuState s;
    s.r[1] = r1;
    s.psw = flags;
    FlatMemory m(s);
    run(m, s, decode(kPc, word0, word1));
    return {s.r[1], s.psw};
}
static_assert(after(0xF10A, 0x05FF, 0x12AA, C | V | E) == After{0x1205, 0});       // BFLDL R1, #FFh, #05h
static_assert(after(0xF10A, 0x000F, 0x000A) == After{0, Z});                       // BFLDL R1, #0Fh, #0
static_assert(after(0xF11A, 0xF080, 0x0034) == After{0x8034, N});                  // BFLDH R1, #F0h, #80h
static_assert(after(0x2180, 0, 1) == After{2, N | C});                             // CMPI1 R1, #2
static_assert(after(0x2190, 0, 2) == After{4, Z});                                 // CMPI2 R1, #2
static_assert(after(0x21A0, 0, 3) == After{2, 0});                                 // CMPD1 R1, #2
static_assert(after(0x21B0, 0, 0x8001) == After{0x7FFF, V});                       // CMPD2 R1, #2

// Where a jump on a bit goes, and what is left of the bit.
constexpr bool jumps_on_bit(Op op, bool set, bool jumps, bool set_after) {
    CpuState s;
    s.pc = kPc + 4;
    s.r[1] = set ? 0xFFFF : 0x0000;
    s.psw = C | V | E;
    FlatMemory m(s);
    Insn in;
    in.op = op;
    in.aux = 6;
    in.a = {Mode::Reg, 1, 0};
    in.target = 0x2000;
    run(m, s, in);
    const uint16_t want = uint16_t(((set ? 0xFFFF : 0) & ~0x40) | (set_after ? 0x40 : 0));
    return s.pc == (jumps ? 0xC0'2000 : kPc + 4) && s.r[1] == want && s.psw == (set ? N : Z);
}
static_assert(jumps_on_bit(Op::Jbc, true, true, false) && jumps_on_bit(Op::Jbc, false, false, false));
static_assert(jumps_on_bit(Op::Jnbs, false, true, true) && jumps_on_bit(Op::Jnbs, true, false, true));

// Calls inside a segment push one word, and return with one.
constexpr bool calls_near(Op op, uint8_t code, uint16_t flags, bool goes) {
    CpuState s;
    s.pc = kPc + 4;
    s.sp = 0xE000;
    s.r[2] = 0x2000;
    s.psw = flags;
    FlatMemory m(s);
    Insn in;
    in.op = op;
    in.cc = code;
    in.target = 0x2000;
    in.b = {Mode::Reg, 2, 0};
    const Interp<FlatMemory> d(m, s);
    perform(d, in);
    if (!goes) {
        return s.pc == kPc + 4 && s.sp == 0xE000;
    }
    if (s.pc != 0xC0'2000 || s.sp != 0xDFFE || m.read16(0xDFFE) != 0x1004) {
        return false;
    }
    in.op = Op::Ret;
    perform(d, in);
    return s.pc == kPc + 4 && s.sp == 0xE000;
}
static_assert(calls_near(Op::Calla, cc::kUc, 0, true) && calls_near(Op::Calla, cc::kZ, Z, true) &&
              calls_near(Op::Calla, cc::kZ, 0, false) && calls_near(Op::Callr, 0, 0, true) &&
              calls_near(Op::Calli, cc::kNz, 0, true) && calls_near(Op::Calli, cc::kNz, Z, false));

// SCXT SP is the case where the order shows: what is pushed is the old value, at the old stack.
constexpr bool switches_context() {
    CpuState s;
    s.sp = 0xE000;
    s.mdc = 0x0010;
    FlatMemory m(s);
    Insn in;
    in.op = Op::Scxt;
    in.a = {Mode::Sfr, 0, (sfr::kMdc - 0xFE00) / 2};
    in.b = {Mode::Imm, 0, 0x0000};
    const Interp<FlatMemory> d(m, s);
    perform(d, in);
    const bool mdc = s.mdc == 0 && s.sp == 0xDFFE && m.read16(0xDFFE) == 0x0010;
    in.a = {Mode::Sfr, 0, (sfr::kSp - 0xFE00) / 2};
    in.b = {Mode::Imm, 0, 0xD000};
    perform(d, in);
    return mdc && s.sp == 0xD000 && m.read16(0xDFFC) == 0xDFFE;
}
static_assert(switches_context());

// The condition codes, from what a comparison of two numbers must answer.
constexpr bool comparisons_hold() {
    constexpr uint16_t kValues[] = {0, 1, 2, 0x7FFE, 0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF};
    for (const uint16_t a : kValues) {
        for (const uint16_t b : kValues) {
            const uint16_t f = alu(Op::Cmp, a, b).flags;
            const auto sa = int16_t(a);
            const auto sb = int16_t(b);
            if (condition(cc::kZ, f) != (a == b) || condition(cc::kNz, f) != (a != b) || condition(cc::kC, f) != (a < b) ||
                condition(cc::kNc, f) != (a >= b) || condition(cc::kUle, f) != (a <= b) || condition(cc::kUgt, f) != (a > b) ||
                condition(cc::kSlt, f) != (sa < sb) || condition(cc::kSge, f) != (sa >= sb) ||
                condition(cc::kSle, f) != (sa <= sb) || condition(cc::kSgt, f) != (sa > sb) ||
                condition(cc::kNet, f) != (a != b && b != 0x8000)) {
                return false;
            }
        }
    }
    return true;
}
static_assert(comparisons_hold());

// ---------------------------------------------------------------------------------- P-code against the interpreter

constexpr bool through_pointer(const Operand& o) {
    return o.mode == Mode::Ind || o.mode == Mode::IndInc || o.mode == Mode::IndDec || o.mode == Mode::IndOff;
}

constexpr LiftContext context_of(const CpuState& s, bool value_known) {
    LiftContext c{.dpp = s.dpp, .near_page = s.dpp[3], .ext = s.ext, .ext_regs = s.ext_regs, .ext_value = std::nullopt};
    if (value_known) {
        c.ext_value = s.ext_value;
    }
    return c;
}

// Empty if both do the same; else what differs.
constexpr const char* difference(const Insn& in, const CpuState& before, bool value_known) {
    namespace reg = pcode_register;
    CpuState s = before;
    FlatMemory memory(s);
    const uint32_t next = (kPc & 0xFF'0000) | uint16_t(kPc + 2u * in.words);
    s.pc = next;
    const Interp<FlatMemory> interpreter(memory, s);
    if (!perform(interpreter, in)) {
        return "the interpreter does not have it";
    }

    CpuState cpu_side = before;  // (what the P-code's own memory accesses would find of the CPU: nothing should)
    FlatMemory lifted_memory(cpu_side);
    sim::pcode::Evaluator<FlatMemory> p(lifted_memory);
    const auto put = [&p](uint32_t at, uint16_t v) { p.set(reg::word(at), v); };
    for (uint32_t k = 0; k < 16; k++) {
        put(2 * k, before.r[k]);
    }
    for (uint32_t k = 0; k < 4; k++) {
        put(reg::kDpp0 + 2 * k, before.dpp[k]);
    }
    put(reg::kSp, before.sp);
    put(reg::kCp, before.cp);
    put(reg::kMdl, before.mdl);
    put(reg::kMdh, before.mdh);
    put(reg::kMdc, before.mdc);
    put(reg::kExtPage, before.ext_value);
    constexpr std::array<std::pair<uint32_t, uint16_t>, 7> kFlagBits{{{reg::kN, N}, {reg::kC, C}, {reg::kV, V}, {reg::kZ, Z},
        {reg::kE, E}, {reg::kUsr0, psw::kUsr0}, {reg::kUsr0 + 1, psw::kUsr1}}};
    for (const auto& [at, mask] : kFlagBits) {
        p.set(reg::flag(at), (before.psw & mask) != 0 ? 1 : 0);
    }
    const auto block = lift(kPc, in, context_of(before, value_known));
    if (!block) {
        return "it was not lifted";
    }
    p.run(*block);

    using Flow = sim::pcode::Evaluator<FlatMemory>::Flow;
    const bool returns = in.op == Op::Ret || in.op == Op::Rets;
    const bool calls = in.op == Op::Calls || in.op == Op::Callr ||
                       ((in.op == Op::Calla || in.op == Op::Calli) && condition(in.cc, before.psw));
    const bool leaves = returns || calls;
    if (p.flow == Flow::Call ? !calls : p.flow == Flow::Return ? !returns : leaves) {
        return "whether it calls or returns";
    }
    if (!returns && s.pc != (p.flow == Flow::Next ? next : p.target)) {
        return "where it goes";
    }
    const bool multiplies = in.op == Op::Mul || in.op == Op::Mulu;
    const bool divides = in.op == Op::Div || in.op == Op::Divu || in.op == Op::Divl || in.op == Op::Divlu;
    const bool undefined = divides && (s.psw & V) != 0;  // only V says something
    const auto same = [&p](uint32_t at, uint16_t v) { return p.get(reg::word(at)) == v; };
    for (uint32_t k = 0; k < 16; k++) {
        if (!same(2 * k, s.r[k])) {
            return "a register";
        }
    }
    for (const auto& [at, mask] : kFlagBits) {
        if ((p.get(reg::flag(at)) != 0) != ((s.psw & mask) != 0) && !(undefined && mask != V)) {
            return "a flag";
        }
    }
    if (((s.psw ^ cpu_side.psw) & ~(psw::kFlags | psw::kUsr0 | psw::kUsr1)) != 0) {
        return "the rest of PSW";
    }
    for (uint32_t k = 0; k < 4; k++) {
        if (!same(reg::kDpp0 + 2 * k, s.dpp[k])) {
            return "a page pointer";
        }
    }
    if (!undefined && (!same(reg::kMdl, s.mdl) || !same(reg::kMdh, s.mdh))) {
        return "MD";
    }
    // (that MD is in use is not lifted)
    if (!same(reg::kCp, s.cp) || !same(reg::kMdc, multiplies || divides ? before.mdc : s.mdc)) {
        return "a register of the CPU's";
    }
    // a call and a return leave the stack out
    if (!leaves && (!same(reg::kSp, s.sp) || !memory.same_as(lifted_memory))) {
        return "the stack or memory";
    }
    return "";
}
constexpr bool agrees(uint16_t word0, uint16_t word1, const CpuState& s, bool value_known = true) {
    return difference(decode(kPc, word0, word1), s, value_known)[0] == '\0';
}

constexpr CpuState state(uint16_t r1, uint16_t r2, uint16_t flags, ExtKind ext = ExtKind::None, uint16_t value = 0) {
    CpuState s;
    for (size_t k = 0; k < 16; k++) {
        s.r[k] = uint16_t(0x1111 * k);
    }
    s.r[1] = r1;
    s.r[2] = r2;
    s.psw = flags;
    s.dpp = {0, 0x304, 3, 3};
    s.sp = 0xE000;
    s.mdl = uint16_t(r2 + 0x9005);  // (something to divide, of either sign)
    s.mdh = (r2 & 1) != 0 ? 0xFFFF : 0;
    s.ext = ext;
    s.ext_value = value;
    return s;
}

constexpr bool agrees_on_values(uint16_t word0, uint16_t word1 = 0) {
    constexpr uint16_t kValues[] = {0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF};
    for (const uint16_t a : kValues) {
        for (const uint16_t b : {a, uint16_t{1}, uint16_t{0x8000}, uint16_t{0x80FF}}) {
            for (const uint16_t flags : {uint16_t{0}, C, Z, uint16_t(C | Z)}) {
                if (!agrees(word0, word1, state(a, b, flags))) {
                    return false;
                }
            }
        }
    }
    return true;
}
constexpr bool agrees_on_bits(uint16_t word0, uint16_t word1) {
    for (unsigned k = 0; k < 4; k++) {
        if (!agrees(word0, word1, state((k & 1) != 0 ? 0xFFFF : 0, (k & 2) != 0 ? 0xFFFF : 0, C | E))) {
            return false;
        }
    }
    return true;
}
static_assert(agrees_on_values(0x1200));          // ADD R1, R2
static_assert(agrees_on_values(0x1201));          // ADDB RH0, RL1
static_assert(agrees_on_values(0x1210));          // ADDC
static_assert(agrees_on_values(0x2411));          // ADDCB RL1, RL2
static_assert(agrees_on_values(0x1220));          // SUB
static_assert(agrees_on_values(0x1230));          // SUBC
static_assert(agrees_on_values(0x2431));          // SUBCB RL1, RL2
static_assert(agrees_on_values(0x1240));          // CMP
static_assert(agrees_on_values(0x1250));          // XOR
static_assert(agrees_on_values(0x1260));          // AND
static_assert(agrees_on_values(0x1270));          // OR
static_assert(agrees_on_values(0x12F0));          // MOV
static_assert(agrees_on_values(0x21C0));          // MOVBZ R1, RL1
static_assert(agrees_on_values(0x21D0));          // MOVBS
static_assert(agrees_on_values(0x1081));          // NEG
static_assert(agrees_on_values(0x2091));          // CPL
static_assert(agrees_on_values(0xF17F));          // BSET R1.7
static_assert(agrees_on_values(0xF1FE));          // BCLR R1.15
static_assert(agrees_on_values(0xF18A, 0xF010));  // JB R1.15
static_assert(agrees_on_values(0x2180));          // CMPI1 R1, #2
static_assert(agrees_on_values(0x515C));          // SHL R1, #5
static_assert(agrees_on_values(0x124C));          // SHL R1, R2
static_assert(agrees_on_values(0x126C));          // SHR R1, R2
static_assert(agrees_on_values(0x717C));          // SHR R1, #7
static_assert(agrees_on_values(0x12AC));          // ASHR R1, R2
static_assert(agrees_on_values(0x21BC));          // ASHR R1, #2
static_assert(agrees_on_values(0x120C));          // ROL R1, R2
static_assert(agrees_on_values(0x213C));          // ROR R1, #2
static_assert(agrees_on_values(0x120B));          // MUL R1, R2
static_assert(agrees_on_values(0x121B));          // MULU
static_assert(agrees_on_values(0x114B));          // DIV R1
static_assert(agrees_on_values(0x115B));          // DIVU
static_assert(agrees_on_values(0x116B));          // DIVL
static_assert(agrees_on_values(0x117B));          // DIVLU
static_assert(agrees_on_values(0x122B));          // PRIOR
static_assert(agrees_on_bits(0xF24A, 0x3FF1));  // BMOV R1.15, R2.3
static_assert(agrees_on_bits(0xF23A, 0x3FF1));  // BMOVN
static_assert(agrees_on_bits(0xF26A, 0x07F1));  // BAND R1.7, R2.0
static_assert(agrees_on_bits(0xF22A, 0x07F1));  // BCMP
static_assert(agrees_on_bits(0xF25A, 0x07F1));  // BOR
static_assert(agrees_on_bits(0xF27A, 0x07F1));  // BXOR
static_assert(agrees_on_values(0xF10A, 0x05FF));  // BFLDL R1
static_assert(agrees_on_values(0xF1AA, 0xF010));  // JBC R1.15
static_assert(agrees_on_values(0xF1BA, 0xF010));  // JNBS R1.15
static_assert(agrees_on_values(0xF1EC));          // PUSH R1
static_assert(agrees_on_values(0xF1FC));          // POP R1

// (each code a constant expression of its own: compilers limit how long one may take)
template <unsigned Code>
constexpr bool condition_agrees() {
    for (uint16_t flags = 0; flags < 32; flags++) {
        if (!agrees(uint16_t(0x100D | (Code << 4)), 0, state(0, 0, flags))) {
            return false;
        }
    }
    return true;
}
template <unsigned Code>
constexpr bool kConditionAgrees = condition_agrees<Code>();
static_assert([]<unsigned... Code>(std::integer_sequence<unsigned, Code...>) {
    return (kConditionAgrees<Code> && ...);
}(std::make_integer_sequence<unsigned, 16>{}));

// where operands are
static_assert(!lift(kPc, decode(kPc, 0xF4F2, 0xFF10), {.dpp = {0, 1, 2, 3}, .ext_value = std::nullopt}));  // MOV .., PSW
static_assert(agrees(0x2198, 0, state(0xC900, 0, 0)));                              // MOV R2, [R1+]
static_assert(agrees(0x1198, 0, state(0xC900, 0, 0)));                              // MOV R1, [R1+]
static_assert(agrees(0x2188, 0, state(0xC900, 7, 0)));                              // MOV [-R1], R2
static_assert(agrees(0x21C4, 0x0010, state(0xC900, 7, 0)));                         // MOV [R1 + #10h], R2
static_assert(agrees(0x21D4, 0xFFFE, state(0xC900, 7, 0)));                         // MOV R2, [R1 + #FFFEh]
static_assert(agrees(0x21D4, 0x4100, state(6, 7, 0)));                              // MOV R2, [R1 + a table]
static_assert(agrees(0xF2F2, 0x885C, state(0, 0, 0)));                              // MOV R2, a variable
static_assert(agrees(0xF2F2, 0x30C2, state(0, 0, 0, ExtKind::Page, 3)));            // the same after EXTP #3
static_assert(agrees(0xF2F2, 0x30C2, state(0, 0, 0, ExtKind::Page, 3), false));     // and after EXTP Rn
static_assert(agrees(0x21A8, 0, state(0x0F4A, 0, 0, ExtKind::Page, 0x301), false));
static_assert(agrees(0x21A8, 0, state(0x9000, 0, 0, ExtKind::Segment, 0xC1)));
static_assert(agrees(0xF6F2, 0xFF1E, state(0, 0, 0)));                              // MOV R6, ONES
static_assert(agrees(0x09E6, 0xE100, state(0, 0, 0)));                              // MOV SP, #E100h
static_assert(agrees(0x00CA, 0x2000, state(0, 0, 0)) && agrees(0x20CA, 0x2000, state(0, 0, 0)) &&
              agrees(0x20CA, 0x2000, state(0, 0, Z)));                              // CALLA cc_UC, cc_Z
static_assert(agrees(0x00CB, 0, state(0, 0, 0)) && agrees(0x10BB, 0, state(0, 0, 0)));                    // RET, CALLR
static_assert(agrees(0x02AB, 0, state(0, 0x2000, 0)) && agrees(0x029C, 0, state(0, 0x2000, 0)));          // CALLI, JMPI
static_assert(agrees(0xC1FA, 0x075A, state(0, 0, 0)));                              // JMPS
static_assert(agrees(0x0BD6, 0x1234, state(0, 0, 0)));                              // SCXT
// the bits of PSW that programs change and ask for
static_assert(agrees(0x88BF, 0, state(0, 0, N | C)) && agrees(0x88BE, 0, state(0, 0, Z)));                // BSET, BCLR IEN
static_assert(agrees(0x882F, 0, state(0, 0, N | C)) && agrees(0x883E, 0, state(0, 0, Z | C)));            // V, Z
static_assert(agrees(0x881A, 0x0203, state(0, 0, N | C)));                          // BFLDH PSW, #3, #2: the bank
static_assert(agrees(0x884A, 0x10F1, state(0, 0, C)) && agrees(0x883A, 0x30F1, state(0, 0, Z)));  // BMOV R1.0, PSW.1; BMOVN .3
static_assert(!lift(kPc, decode(kPc, 0x880A, 0x0203), {.ext_value = std::nullopt}));  // BFLDL PSW: not one of those
static_assert(agrees(0xC1DA, 0x075A, state(0, 0, 0)) && agrees(0x00DB, 0, state(0, 0, 0)));  // CALLS, RETS

}  // namespace

// What has no values in it: the interpreter does these to the machine.
constexpr bool tells(uint16_t word0, uint16_t word1, UserOp what) {
    const auto block = lift(kPc, decode(kPc, word0, word1), {.ext_value = std::nullopt});
    return block && block->ops().size() == 1 && block->ops()[0].code == sim::pcode::OpCode::CallOther &&
           block->ops()[0].in[0].offset == uint32_t(what);
}
static_assert(tells(0x7887, 0x8787, UserOp::Idle) && tells(0x48B7, 0xB7B7, UserOp::Reset) &&
              tells(0x58A7, 0xA7A7, UserOp::ServiceWatchdog) && tells(0x5AA5, 0xA5A5, UserOp::DisableWatchdog) &&
              tells(0x4AB5, 0xB5B5, UserOp::EndOfInitialization));
static_assert(lift(kPc, decode(kPc, 0x88FB, 0), {.ext_value = std::nullopt})->ops()[0].code == sim::pcode::OpCode::Return);  // RETI

TEST(every_shared_encoding_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20250101);
    const auto word = [&random] { return uint16_t(random()); };
    constexpr uint16_t kEdges[] = {0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF};
    size_t compared = 0;
    std::set<Op> seen;
    size_t failed = 0;
    for (uint32_t w0 = 0; w0 < 0x10000; w0++) {
        for (unsigned round = 0; round < 24; round++) {
            CpuState s = state(0, 0, uint16_t(word() & (psw::kFlags | psw::kUsr0 | psw::kUsr1)));
            for (uint16_t& r : s.r) {
                r = random() % 4 == 0 ? kEdges[random() % 8] : word();
            }
            s.psw |= uint16_t(word() & (psw::kBank | psw::kIen | psw::kIlvl));
            s.mdl = word();
            s.mdh = word();
            s.ext_regs = random() % 4 == 0;
            s.ext = ExtKind(random() % 4 % 3);  // none, half of the time
            s.ext_value = s.ext == ExtKind::None ? uint16_t{0} : s.ext == ExtKind::Page ? uint16_t(0x300 + random() % 16)
                                                                                        : uint16_t(0xC0 + random() % 4);
            // an address in the instruction: even, a third of them variables in RAM
            uint16_t w1 = word();
            Insn in = decode(kPc, uint16_t(w0), w1);
            if (!has_shared_semantics(in.op)) {
                continue;
            }
            const LiftContext context = context_of(s, true);
            if (names_psw(in, context) && !lift(kPc, in, context)) {
                continue;
            }
            for (Operand* const o : {&in.a, &in.b}) {
                if (o->mode == Mode::Mem && !in.byte) {
                    o->v &= 0xFFFE;
                }
                if (!through_pointer(*o)) {
                    continue;
                }
                // what lift.h takes for granted of a pointer: it is in page 3 and not among the registers; an offset or
                // an index does not leave the page
                uint16_t& r = s.r[o->r];
                r = uint16_t((s.ext == ExtKind::None ? 0x8100 : 0x0100) | (word() & 0x1FFE));
                if (o->mode == Mode::IndOff) {
                    const uint16_t top = s.ext == ExtKind::Page ? 0x3F00 : 0xFF00;
                    const bool negative = (o->v & (top | 0xFF)) >= top;
                    const bool field = negative || (s.ext == ExtKind::None && o->v < 0x4000);
                    o->v &= negative ? 0xFFFE : field ? 0x0FFE : 0xCFFE;
                    r = field ? r : uint16_t(r & 0x1FFE);
                }
            }
            compared++;
            seen.insert(in.op);
            for (const bool known : {true, false}) {
                const char* const what = difference(in, s, known);
                if (what[0] != '\0' && failed++ < 10) {
                    mctest::check(false, disassemble(in, s.ext_regs) + ": " + what);
                }
            }
        }
    }
    CHECK(compared > 1'000'000);
    for (unsigned op = 0; op <= unsigned(Op::Sbrk); op++) {
        CHECK_EQ(seen.contains(Op(op)), has_shared_semantics(Op(op)));
    }
    CHECK_EQ(failed, size_t{0});
}
