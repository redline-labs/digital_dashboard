// What the instructions do (semantics.h): the interpreter's numbers against the CPU08 Reference Manual's own equations
// for the flags, and the P-code of every encoding against the interpreter.
#include <array>
#include <memory>
#include <random>
#include <set>
#include <string>

#include "hc08/disasm.h"
#include "hc08/interp.h"
#include "hc08/lift.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::hc08;
using namespace sim::hc08::test;

namespace {

// ---------------------------------------------------------------------------------- against the manual

constexpr uint8_t C = ccr::kC, Z = ccr::kZ, N = ccr::kN, I = ccr::kI, H = ccr::kH, V = ccr::kV;

struct NoMemory {
    constexpr uint8_t read(uint16_t) const { throw "no memory"; }
    constexpr void write(uint16_t, uint8_t) const { throw "no memory"; }
    constexpr bool irq_pin() const { return true; }
};

struct Regs {
    uint8_t a = 0;
    uint16_t hx = 0;
    uint8_t flags = 0;  // of the CCR, but for the two bits that are always set
    bool operator==(const Regs&) const = default;
};
constexpr Regs run(const Insn& in, Regs r) {
    CpuState s;
    s.a = r.a;
    s.hx = r.hx;
    s.ccr = uint8_t(r.flags | ccr::kOnes);
    NoMemory m;
    const Interp d{m, s};
    if (!perform(d, in)) {
        throw in.op;
    }
    return {s.a, s.hx, uint8_t(s.ccr & ~ccr::kOnes)};
}
constexpr Regs once(std::array<uint8_t, 3> code, Regs r) {
    return run(decode(0, [&](uint16_t at) { return code[at]; }), r);
}
constexpr Regs on_a(uint8_t opcode, uint8_t a, uint8_t operand, uint8_t flags = 0) {
    return once({opcode, operand, 0}, {a, 0, flags});
}
constexpr Regs is(uint8_t a, uint8_t flags) {
    return {a, 0, flags};
}

constexpr uint8_t kSub = 0xA0, kCmp = 0xA1, kSbc = 0xA2, kCpx = 0xA3, kAnd = 0xA4, kBit = 0xA5, kLda = 0xA6, kEor = 0xA8,
                  kAdc = 0xA9, kOra = 0xAA, kAdd = 0xAB, kLdx = 0xAE, kNeg = 0x40, kMul = 0x42, kCom = 0x43, kLsr = 0x44,
                  kRor = 0x46, kAsr = 0x47, kLsl = 0x48, kRol = 0x49, kDec = 0x4A, kInc = 0x4C, kTst = 0x4D, kClr = 0x4F,
                  kDiv = 0x52, kNsa = 0x62, kDaa = 0x72, kTap = 0x84, kTpa = 0x85, kCphx = 0x65, kLdhx = 0x45, kAix = 0xAF;

// Worked out by hand from the manual's descriptions.
static_assert(on_a(kAdd, 0x7F, 0x01) == is(0x80, H | V | N) && on_a(kAdd, 0xFF, 0x01) == is(0x00, H | Z | C));
static_assert(on_a(kAdc, 0x7F, 0x80, C) == is(0x00, H | Z | C) && on_a(kAdc, 0x80, 0x80) == is(0x00, V | Z | C));
static_assert(on_a(kSub, 0x80, 0x01, H) == is(0x7F, H | V) && on_a(kSub, 0x01, 0x02) == is(0xFF, N | C));  // H stays
static_assert(on_a(kSbc, 0x05, 0x04, C) == is(0x00, Z) && on_a(kSbc, 0x00, 0xFF, C) == is(0x00, Z | C));
static_assert(on_a(kCmp, 0x01, 0x02) == is(0x01, N | C) && on_a(kCmp, 0x7F, 0xFF) == is(0x7F, V | N | C));
static_assert(once({kCpx, 0x10, 0}, {0, 0x5510, C}) == Regs{0, 0x5510, Z});
static_assert(on_a(kAnd, 0xF0, 0x0F, C | V) == is(0x00, Z | C) && on_a(kOra, 0x80, 0x01) == is(0x81, N));
static_assert(on_a(kEor, 0x5A, 0x5A) == is(0x00, Z) && on_a(kBit, 0x81, 0x80, V) == is(0x81, N));
static_assert(on_a(kLda, 0x55, 0x00, V | N | C) == is(0x00, Z | C));
static_assert(once({kLdx, 0x80, 0}, {0, 0x1234, V}) == Regs{0, 0x1280, N});  // H stays
static_assert(on_a(kNeg, 0x80, 0) == is(0x80, V | N | C) && on_a(kNeg, 0x00, 0, C) == is(0x00, Z));
static_assert(on_a(kCom, 0xFF, 0) == is(0x00, Z | C) && on_a(kCom, 0x55, 0, V) == is(0xAA, N | C));
static_assert(on_a(kInc, 0x7F, 0, C) == is(0x80, V | N | C) && on_a(kDec, 0x80, 0, C) == is(0x7F, V | C));
static_assert(on_a(kDec, 0x01, 0, H) == is(0x00, H | Z));
static_assert(on_a(kLsr, 0x01, 0) == is(0x00, V | Z | C) && on_a(kLsr, 0x80, 0) == is(0x40, 0));
static_assert(on_a(kAsr, 0x81, 0) == is(0xC0, N | C) && on_a(kAsr, 0x80, 0) == is(0xC0, V | N));
static_assert(on_a(kRor, 0x01, 0, C) == is(0x80, N | C) && on_a(kRor, 0x02, 0) == is(0x01, 0));
static_assert(on_a(kLsl, 0x80, 0) == is(0x00, V | Z | C) && on_a(kLsl, 0xC0, 0) == is(0x80, N | C));
static_assert(on_a(kRol, 0x40, 0, C) == is(0x81, V | N) && on_a(kRol, 0x80, 0) == is(0x00, V | Z | C));
static_assert(on_a(kTst, 0x80, 0, V | C) == is(0x80, N | C) && on_a(kClr, 0x80, 0, V | N | C) == is(0x00, Z | C));
static_assert(once({kMul, 0, 0}, {0xFF, 0x12FF, H | N | Z | C}) == Regs{0x01, 0x12FE, N | Z});
static_assert(once({kDiv, 0, 0}, {0x07, 0x0110, C}) == Regs{0x10, 0x0710, 0});           // 107h / 10h = 10h, 7 over
static_assert(once({kDiv, 0, 0}, {0x03, 0x0004, C}) == Regs{0x00, 0x0304, Z});
static_assert((once({kDiv, 0, 0}, {0x03, 0x0400, 0}).flags & C) != 0 && (once({kDiv, 0, 0}, {0, 0x0404, 0}).flags & C) != 0);
static_assert(on_a(kNsa, 0xA5, 0, C | Z) == is(0x5A, C | Z));
static_assert(on_a(kTpa, 0x00, 0, V | C) == is(0xE1, V | C) && on_a(kTap, 0x94, 0, I) == is(0x94, V | H | N));
static_assert(once({kLdhx, 0x80, 0x00}, {0, 0, V}) == Regs{0, 0x8000, N});
static_assert(once({kCphx, 0x00, 0x01}, {0, 0x8000, 0}) == Regs{0, 0x8000, V} &&
              once({kCphx, 0x80, 0x00}, {0, 0x7FFF, 0}) == Regs{0, 0x7FFF, V | N | C} &&
              once({kCphx, 0x01, 0x00}, {0, 0x0100, C}) == Regs{0, 0x0100, Z});
static_assert(once({kAix, 0xFF, 0}, {0, 0x0000, Z}) == Regs{0, 0xFFFF, Z});  // -1; no flags

using Bits = unsigned;
constexpr Bits not_(Bits b) { return b ^ 1; }

// The manual's equations, bit by bit as it prints them, for A + M = R and A - M = R; H of the first alone.
constexpr uint8_t flags_of(Bits v, Bits h, Bits R, Bits c) {
    return uint8_t((v << 7) | (h << 4) | (bit_of(R, 7) << 2) | ((R & 0xFF) == 0 ? Z : 0) | c);
}
constexpr uint8_t manual_add_flags(Bits a, Bits m, Bits R) {
    const auto carry = [&](unsigned n) {
        return (bit_of(a, n) & bit_of(m, n)) | (bit_of(m, n) & not_(bit_of(R, n))) | (not_(bit_of(R, n)) & bit_of(a, n));
    };
    const Bits v = (bit_of(a, 7) & bit_of(m, 7) & not_(bit_of(R, 7))) | (not_(bit_of(a, 7)) & not_(bit_of(m, 7)) & bit_of(R, 7));
    return flags_of(v, carry(3), R, carry(7));
}
constexpr uint8_t manual_subtract_flags(Bits a, Bits m, Bits R) {
    const Bits c = (not_(bit_of(a, 7)) & bit_of(m, 7)) | (bit_of(m, 7) & bit_of(R, 7)) | (bit_of(R, 7) & not_(bit_of(a, 7)));
    const Bits v = (bit_of(a, 7) & not_(bit_of(m, 7)) & not_(bit_of(R, 7))) | (not_(bit_of(a, 7)) & bit_of(m, 7) & bit_of(R, 7));
    return flags_of(v, 0, R, c);
}

// A step at 0x40 in a memory of 256 bytes, each of them its address: the pc, H:X, and what was written.
struct Step {
    uint16_t pc = 0;
    uint16_t hx = 0;
    uint8_t to = 0;
    uint8_t value = 0;
    bool operator==(const Step&) const = default;
};
struct Echo {
    Step* step;
    constexpr uint8_t read(uint16_t at) const { return uint8_t(at); }
    constexpr void write(uint16_t at, uint8_t v) const {
        step->to = uint8_t(at);
        step->value = v;
    }
    constexpr bool irq_pin() const { return true; }
};
constexpr Step step(std::array<uint8_t, 4> code, uint8_t a, uint16_t hx, uint8_t flags = 0) {
    constexpr uint16_t kPc = 0x40;
    const Insn in = decode(kPc, [&](uint16_t at) { return code[uint16_t(at - kPc) % code.size()]; });
    CpuState s;
    s.a = a;
    s.hx = hx;
    s.sp = 0x80;
    s.ccr = uint8_t(flags | ccr::kOnes);
    s.pc = uint16_t(kPc + in.length);
    Step out;
    const Echo m{&out};
    const Interp d{m, s};
    if (!perform(d, in)) {
        throw in.op;
    }
    out.pc = s.pc;
    out.hx = s.hx;
    return out;
}
// A branch counts from the end of its instruction, wherever in that the offset is.
static_assert(step({0x71, 0x10, 0, 0}, 0x20, 0x20) == Step{0x52, 0x21});           // CBEQ X+,10
static_assert(step({0x61, 0x02, 0x10, 0}, 0x22, 0x20) == Step{0x53, 0x21});        // CBEQ 2,X+,10
static_assert(step({0x61, 0x02, 0x10, 0}, 0x21, 0x20) == Step{0x43, 0x21});
static_assert(step({0x9E, 0x61, 0x02, 0x10}, 0x82, 0x20) == Step{0x54, 0x20});     // CBEQ 2,SP,10
static_assert(step({0x9E, 0x6B, 0x02, 0xF0}, 0, 0) == Step{0x34, 0, 0x82, 0x81});  // DBNZ 2,SP,-10
static_assert(step({0x01, 0x03, 0x10, 0}, 0, 0) == Step{0x43, 0});                 // BRCLR 0,3,10
static_assert(step({0x00, 0x03, 0x10, 0}, 0, 0) == Step{0x53, 0});                 // BRSET 0,3,10
static_assert(step({0x7E, 0x90, 0, 0}, 0, 0x20) == Step{0x42, 0x21, 0x90, 0x20});  // MOV X+,90
static_assert(step({0x5E, 0x90, 0, 0}, 0, 0x20) == Step{0x42, 0x21, 0x20, 0x90});  // MOV 90,X+

}  // namespace

TEST(a_branch_behind_a_comparison_is_taken_when_its_name_says) {
    const auto taken = [](uint8_t opcode, uint8_t flags) { return step({opcode, 0x10, 0, 0}, 0, 0, flags).pc == 0x52; };
    size_t wrong = 0;
    for (unsigned a = 0; a < 256; a++) {
        for (unsigned m = 0; m < 256; m++) {
            const uint8_t flags = on_a(kCmp, uint8_t(a), uint8_t(m)).flags;
            const int s = int8_t(a);
            const int t = int8_t(m);
            const std::array<std::pair<uint8_t, bool>, 12> branches{{
                {0x22, a > m}, {0x23, a <= m}, {0x24, a >= m}, {0x25, a < m}, {0x26, a != m}, {0x27, a == m},  // BHI ... BEQ
                {0x90, s >= t}, {0x91, s < t}, {0x92, s > t}, {0x93, s <= t},                                  // BGE ... BLE
                {0x20, true}, {0x21, false},                                                                   // BRA, BRN
            }};
            for (const auto& [opcode, when] : branches) {
                wrong += taken(opcode, flags) == when ? 0u : 1u;
            }
        }
    }
    CHECK_EQ(wrong, size_t{0});
    for (const auto& [opcode, flag] : {std::pair{uint8_t{0x29}, H}, {uint8_t{0x2B}, N}, {uint8_t{0x2D}, I}}) {
        CHECK(taken(opcode, flag) && !taken(opcode, uint8_t(~flag)));                        // BHCS, BMI, BMS
        CHECK(taken(uint8_t(opcode - 1), uint8_t(~flag)) && !taken(uint8_t(opcode - 1), flag));  // BHCC, BPL, BMC
    }
}

TEST(the_flags_are_the_manuals_for_every_pair_of_bytes) {
    size_t wrong = 0;
    for (unsigned a = 0; a < 256; a++) {
        for (unsigned m = 0; m < 256; m++) {
            for (const uint8_t c : {uint8_t{0}, C}) {
                const auto expect = [&](uint8_t opcode, Bits r, uint8_t flags) {
                    wrong += on_a(opcode, uint8_t(a), uint8_t(m), c) == is(uint8_t(r), flags) ? 0u : 1u;
                };
                const auto low = [](Bits r) { return r & 0xFF; };
                expect(kAdd, a + m, manual_add_flags(a, m, low(a + m)));
                expect(kAdc, a + m + c, manual_add_flags(a, m, low(a + m + c)));
                expect(kSub, a - m, manual_subtract_flags(a, m, low(a - m)));
                expect(kSbc, a - m - c, manual_subtract_flags(a, m, low(a - m - c)));
                expect(kCmp, a, manual_subtract_flags(a, m, low(a - m)));
                const auto x = uint16_t(0xAB00 | a);
                wrong += once({kCpx, uint8_t(m), 0}, {0, x, c}) == Regs{0, x, manual_subtract_flags(a, m, low(a - m))} ? 0u : 1u;
            }
        }
    }
    CHECK_EQ(wrong, size_t{0});
}

TEST(a_decimal_sum_is_adjusted_to_a_decimal_sum) {
    size_t wrong = 0;
    for (unsigned a = 0; a < 100; a++) {
        for (unsigned m = 0; m < 100; m++) {
            for (unsigned c = 0; c < 2; c++) {
                const auto bcd = [](unsigned n) { return uint8_t(((n / 10 % 10) << 4) | (n % 10)); };
                const Regs sum = on_a(kAdc, bcd(a), bcd(m), uint8_t(c));
                const Regs r = on_a(kDaa, sum.a, 0, sum.flags);
                wrong += r.a == bcd(a + m + c) && ((r.flags & C) != 0) == (a + m + c >= 100) ? 0u : 1u;
            }
        }
    }
    CHECK_EQ(wrong, size_t{0});
}

TEST(a_quotient_and_its_remainder_make_the_dividend) {
    size_t wrong = 0;
    for (unsigned w = 0; w < 0x10000; w++) {
        const auto x = uint8_t(w * 31 + 7);
        const Regs r = once({kDiv, 0, 0}, {uint8_t(w), uint16_t((w & 0xFF00) | x), 0});
        const bool fits = x != 0 && w / x < 0x100;
        const bool right = fits ? unsigned{r.a} * x + (r.hx >> 8) == w && (r.hx >> 8) < x && r.flags == (r.a == 0 ? Z : 0)
                                : (r.flags & C) != 0;
        wrong += right && (r.hx & 0xFF) == x ? 0u : 1u;
    }
    CHECK_EQ(wrong, size_t{0});
}

TEST(every_encoding_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20250101);
    const auto pair = std::make_unique<Pair>(random);
    size_t compared = 0;
    size_t failed = 0;
    std::set<Op> seen;
    for (unsigned opcode = 0; opcode < 0x200; opcode++) {
        for (unsigned round = 0; round < 3000; round++) {
            const auto pc = uint16_t(random());
            const bool prefixed = opcode >= 0x100;
            std::array<uint8_t, 4> code{uint8_t(prefixed ? 0x9E : opcode), uint8_t(prefixed ? opcode : random()),
                                        uint8_t(random()), uint8_t(random())};
            const Insn in = decode(pc, [&](uint16_t at) { return code[uint16_t(at - pc)]; });
            if (!has_shared_semantics(in.op)) {
                continue;
            }
            pair->shuffle(random);
            compared++;
            seen.insert(in.op);
            const char* const what = pair->difference(pc, in);
            if (what[0] != '\0' && failed++ < 10) {
                mctest::check(false, disassemble(in, pc) + ": " + what);
            }
        }
    }
    CHECK_EQ(failed, size_t{0});
    CHECK(compared > 750'000);
    size_t shared = 0;
    for (unsigned op = 0; op <= unsigned(Op::Nop); op++) {
        shared += has_shared_semantics(Op(op)) ? 1u : 0u;
    }
    CHECK_EQ(seen.size(), shared);
}

TEST(what_is_the_machines_lifts_to_what_the_decompiler_shows) {
    const auto block = [](uint8_t opcode) { return lift(0x8000, decode(0, [&](uint16_t) { return opcode; })); };
    CHECK(block(0x80)->ops().back().code == sim::pcode::OpCode::Return);     // RTI
    for (const uint8_t opcode : {uint8_t{0x83}, uint8_t{0x8E}, uint8_t{0x8F}}) {  // SWI, STOP, WAIT
        CHECK(block(opcode)->ops().back().code == sim::pcode::OpCode::CallOther);
    }
    CHECK(!block(0x82).has_value());  // an HCS08's BGND
}
