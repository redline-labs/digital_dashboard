// What the instructions do (semantics.h): the interpreter's numbers against the AVR Instruction Set Manual's own
// equations for the flags, and the P-code of every encoding against the interpreter.
#include <array>
#include <memory>
#include <random>
#include <set>

#include "avr/interp.h"
#include "avr/lift.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::avr;
using namespace sim::avr::test;

namespace {

constexpr Flash kNoFlash{};

// ---------------------------------------------------------------------------------- against the manual

struct Outcome {
    uint16_t r;
    uint8_t flags;
    bool operator==(const Outcome&) const = default;
};
using Bits = unsigned;
constexpr Bits not_(Bits b) { return b ^ 1; }
constexpr uint8_t flags_of(Bits h, Bits v, Bits n, Bits z, Bits c) {
    return uint8_t((h << 5) | ((n ^ v) << 4) | (v << 3) | (n << 2) | (z << 1) | c);
}

// The manual's equations, bit by bit as it prints them, for d + r = R and d - r = R.
constexpr uint8_t manual_add_flags(Bits d, Bits r, Bits R) {
    const auto carry = [&](unsigned n) {
        return (bit_of(d, n) & bit_of(r, n)) | (bit_of(r, n) & not_(bit_of(R, n))) | (not_(bit_of(R, n)) & bit_of(d, n));
    };
    const Bits v = (bit_of(d, 7) & bit_of(r, 7) & not_(bit_of(R, 7))) | (not_(bit_of(d, 7)) & not_(bit_of(r, 7)) & bit_of(R, 7));
    return flags_of(carry(3), v, bit_of(R, 7), R == 0, carry(7));
}
constexpr uint8_t manual_subtract_flags(Bits d, Bits r, Bits R, Bits z) {
    const auto borrow = [&](unsigned n) {
        return (not_(bit_of(d, n)) & bit_of(r, n)) | (bit_of(r, n) & bit_of(R, n)) | (bit_of(R, n) & not_(bit_of(d, n)));
    };
    const Bits v = (bit_of(d, 7) & not_(bit_of(r, 7)) & not_(bit_of(R, 7))) | (not_(bit_of(d, 7)) & bit_of(r, 7) & bit_of(R, 7));
    return flags_of(borrow(3), v, bit_of(R, 7), z, borrow(7));
}

// The instruction on r16 (and r17), or r25:r24 for a word, from SREG = `flags`: what is in it afterwards.
constexpr Outcome run(CpuState& s, const Insn& in, uint16_t a, uint16_t b, uint8_t flags) {
    s.data[in.rd] = uint8_t(a);
    s.data[in.rd + 1u] = uint8_t(b);
    if (in.op == Op::Adiw || in.op == Op::Sbiw) {
        s.set_word(in.rd, a);
    }
    s.data[kSreg] = flags;
    Memory m{s};
    const Interp d{m, s, kNoFlash};
    if (!perform(d, in)) {
        throw in.op;
    }
    const bool word = in.op == Op::Adiw || in.op == Op::Sbiw;
    const bool product = in.op == Op::Mul || in.op == Op::Muls || in.op == Op::Mulsu || in.op == Op::Fmul ||
                         in.op == Op::Fmuls || in.op == Op::Fmulsu;
    const uint16_t byte = s.data[in.rd];
    return {product ? s.word(0) : word ? s.word(in.rd) : byte, s.data[kSreg]};
}
constexpr Outcome once(uint16_t encoding, uint16_t a, uint16_t b, uint8_t flags = 0) {
    CpuState s;
    return run(s, decode(encoding, 0), a, b, flags);
}

constexpr uint16_t kAdd = 0x0F01, kAdc = 0x1F01, kSub = 0x1B01, kSbc = 0x0B01, kCp = 0x1701, kCpc = 0x0701, kAnd = 0x2301,
                   kOr = 0x2B01, kEor = 0x2701, kCom = 0x9500, kNeg = 0x9501, kSwap = 0x9502, kInc = 0x9503, kAsr = 0x9505,
                   kLsr = 0x9506, kRor = 0x9507, kDec = 0x950A, kMul = 0x9F01, kMuls = 0x0201, kMulsu = 0x0301,
                   kFmul = 0x0309, kFmuls = 0x0381, kFmulsu = 0x0389, kAdiw24 = 0x9600, kSbiw24 = 0x9700;
constexpr uint8_t C = sreg::kC, Z = sreg::kZ, N = sreg::kN, V = sreg::kV, S = sreg::kS, H = sreg::kH, T = sreg::kT;

// Worked out by hand from the manual's descriptions.
static_assert(once(kAdd, 0x7F, 0x01) == Outcome{0x80, H | V | N});
static_assert(once(kAdd, 0xFF, 0x01) == Outcome{0x00, H | Z | C});
static_assert(once(kAdc, 0x7F, 0x80, C) == Outcome{0x00, H | Z | C});
static_assert(once(kAdc, 0x00, 0x00, Z) == Outcome{0x00, Z} && once(kAdc, 0x00, 0x00) == Outcome{0x00, Z});  // Z is new
static_assert(once(kSub, 0x80, 0x01) == Outcome{0x7F, H | V | S});
static_assert(once(kSbc, 0x05, 0x04, C | Z) == Outcome{0x00, Z} && once(kSbc, 0x05, 0x04, C) == Outcome{0x00, 0});
static_assert(once(kCpc, 0x05, 0x05, Z) == Outcome{0x05, Z} && once(kCpc, 0x05, 0x05) == Outcome{0x05, 0});
static_assert(once(kCp, 0x01, 0x02) == Outcome{0x01, H | S | N | C});
static_assert(once(kNeg, 0x80, 0) == Outcome{0x80, V | N | C} && once(kNeg, 0x00, 0) == Outcome{0x00, Z});
static_assert(once(kCom, 0xFF, 0) == Outcome{0x00, Z | C} && once(kCom, 0x55, 0, V | H) == Outcome{0xAA, H | S | N | C});
static_assert(once(kAnd, 0xF0, 0x0F, C | V) == Outcome{0x00, Z | C} && once(kOr, 0x80, 0x01) == Outcome{0x81, S | N});
static_assert(once(kEor, 0x5A, 0x5A) == Outcome{0x00, Z});
static_assert(once(kInc, 0x7F, 0, C) == Outcome{0x80, V | N | C} && once(kDec, 0x80, 0, C) == Outcome{0x7F, V | S | C});
static_assert(once(kDec, 0x01, 0, H) == Outcome{0x00, H | Z});
static_assert(once(kSwap, 0xA5, 0, C | Z) == Outcome{0x5A, C | Z});
static_assert(once(kLsr, 0x01, 0) == Outcome{0x00, S | V | Z | C} && once(kLsr, 0x80, 0) == Outcome{0x40, 0});
static_assert(once(kAsr, 0x81, 0) == Outcome{0xC0, S | N | C} && once(kAsr, 0x80, 0) == Outcome{0xC0, V | N});
static_assert(once(kRor, 0x01, 0, C) == Outcome{0x80, S | N | C} && once(kRor, 0x02, 0) == Outcome{0x01, 0});
static_assert(once(kAdiw24 | 0x01, 0x00FF, 0) == Outcome{0x0100, 0} &&
              once(kAdiw24 | 0x01, 0x7FFF, 0, H) == Outcome{0x8000, H | V | N} &&
              once(kAdiw24 | 0x01, 0xFFFF, 0) == Outcome{0x0000, Z | C});
static_assert(once(kSbiw24 | 0x01, 0x0000, 0) == Outcome{0xFFFF, S | N | C} &&
              once(kSbiw24 | 0x01, 0x8000, 0) == Outcome{0x7FFF, V | S} && once(kSbiw24 | 0x01, 1, 0) == Outcome{0, Z});
static_assert(once(kMul, 0xFF, 0xFF) == Outcome{0xFE01, C} && once(kMuls, 0xFF, 0xFF) == Outcome{0x0001, 0});
static_assert(once(kMulsu, 0xFF, 0xFF) == Outcome{0xFF01, C} && once(kMul, 0x00, 0x7F, N) == Outcome{0, N | Z});
// 1.7 fractions: 0.5 * 0.5 = 0.25, -1 * -1 = -1 in 1.15, for it has no 1; C is the bit shifted out
static_assert(once(kFmul, 0x40, 0x40) == Outcome{0x2000, 0} && once(kFmuls, 0x80, 0x80) == Outcome{0x8000, 0});
static_assert(once(kFmulsu, 0xC0, 0x40) == Outcome{0xE000, C} && once(kFmul, 0xFF, 0xFF) == Outcome{0xFC02, C});
static_assert(once(0xF903, 0x00, 0, T) == Outcome{0x08, T} && once(0xF903, 0xFF, 0) == Outcome{0xF7, 0});  // BLD r16, 3
static_assert(once(0xFB03, 0x08, 0) == Outcome{0x08, T} && once(0xFB03, 0xF7, 0, T | C) == Outcome{0xF7, C});  // BST

}  // namespace

TEST(the_flags_are_the_manuals_for_every_pair_of_bytes) {
    CpuState s;
    size_t wrong = 0;
    for (unsigned a = 0; a < 256; a++) {
        for (unsigned b = 0; b < 256; b++) {
            for (const uint8_t before : {uint8_t{0}, C, Z, uint8_t(C | Z)}) {
                const Bits c = before & C;
                const Bits was_zero = bit_of(before, 1);
                const auto is = [&](uint16_t encoding, Bits r, uint8_t flags) {
                    const auto low = uint8_t(r);
                    wrong += run(s, decode(encoding, 0), uint16_t(a), uint16_t(b), before) == Outcome{low, flags} ? 0u : 1u;
                };
                const auto low = [](Bits r) { return r & 0xFF; };
                const Bits difference = low(a - b);
                const Bits borrowed = low(a - b - c);
                is(kAdd, a + b, manual_add_flags(a, b, low(a + b)));
                is(kAdc, a + b + c, manual_add_flags(a, b, low(a + b + c)));
                is(kSub, difference, manual_subtract_flags(a, b, difference, difference == 0));
                is(kSbc, borrowed, manual_subtract_flags(a, b, borrowed, borrowed == 0 && was_zero));
                is(kCp, a, manual_subtract_flags(a, b, difference, difference == 0));
                is(kCpc, a, manual_subtract_flags(a, b, borrowed, borrowed == 0 && was_zero));
            }
        }
    }
    CHECK_EQ(wrong, size_t{0});
}

TEST(every_encoding_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20250101);
    const auto word = [&random] { return uint16_t(random()); };
    const auto pair = std::make_unique<Pair>(random);
    size_t compared = 0;
    size_t failed = 0;
    std::set<Op> seen;
    for (uint32_t w = 0; w < 0x10000; w++) {
        for (unsigned round = 0; round < 24; round++) {
            const auto pc = uint32_t(0x100 + random() % 0x3000);
            // the word behind it, then: an address, or an instruction to skip, of one word or two
            const std::array<uint16_t, 3> words{uint16_t(w), round % 3 == 0 ? uint16_t{0x9100} : word(), word()};
            std::ranges::copy(words, pair->flash.begin() + pc);
            const Insn in = decode(words[0], words[1]);
            if (!has_shared_semantics(in.op)) {
                continue;
            }
            pair->shuffle(random);
            compared++;
            seen.insert(in.op);
            const char* const what = pair->difference(pc, in);
            if (what[0] != '\0' && failed++ < 10) {
                mctest::check(false, disassemble(in, uint16_t(pc)) + ": " + what);
            }
        }
    }
    CHECK(compared > 1'000'000);
    for (unsigned op = 0; op <= unsigned(Op::Wdr); op++) {
        CHECK_EQ(seen.contains(Op(op)), has_shared_semantics(Op(op)));
    }
    CHECK_EQ(failed, size_t{0});
}

TEST(what_is_the_machines_is_told_to_the_decompiler) {
    using sim::pcode::OpCode;
    const auto only = [](uint16_t encoding) { return lift(0, decode(encoding, 0), 0).value().ops()[0]; };
    CHECK(only(0x9588).in[0].offset == uint32_t(UserOp::Sleep) && only(0x9598).in[0].offset == uint32_t(UserOp::Break));
    CHECK(only(0x95A8).in[0].offset == uint32_t(UserOp::ResetWatchdog));
    CHECK(only(0x95E8).in[0].offset == uint32_t(UserOp::StoreFlash));
    CHECK(only(0x9518).code == OpCode::Return);  // RETI
    CHECK(!lift(0, decode(0xFFFF, 0), 0));
}
