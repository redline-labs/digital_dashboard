// What the instructions do (semantics.h): the interpreter's numbers against the S12CPUV2 Reference Manual's own equations
// for the flags, over every 8-bit operand, and against values worked out by hand from its descriptions.
#include <array>
#include <cstdint>
#include <initializer_list>

#include "flat_env.h"
#include "hcs12/interp.h"
#include "mctest/test.h"

using namespace sim::hcs12;
using namespace sim::hcs12::test;

namespace {

constexpr uint8_t C = ccr::kC, V = ccr::kV, Z = ccr::kZ, N = ccr::kN, I = ccr::kI, H = ccr::kH, X = ccr::kX, S = ccr::kS;

struct NoMemory {
    constexpr uint8_t read(uint16_t) const { throw "no memory"; }
    constexpr void write(uint16_t, uint8_t) const { throw "no memory"; }
};

struct Regs {
    uint16_t d = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t ccr = 0;
    constexpr bool operator==(const Regs&) const = default;
};
constexpr Regs run(std::array<uint8_t, 4> code, Regs r) {
    CpuState s;
    s.d = r.d;
    s.x = r.x;
    s.y = r.y;
    s.ccr = r.ccr;
    NoMemory m;
    const Interp d{m, s};
    const Insn in = decode(0, [&](uint16_t at) { return code.at(at); });
    if (!perform(d, in)) {
        throw in.op;
    }
    return {s.d, s.x, s.y, s.ccr};
}

// ---------------------------------------------------------------------------------- 16 and 32 bits, by hand
static_assert(run({0xC3, 0x00, 0x01}, {.d = 0x7FFF, .ccr = H}) == Regs{.d = 0x8000, .ccr = H | N | V});    // ADDD leaves H
static_assert(run({0xC3, 0x00, 0x01}, {.d = 0xFFFF}) == Regs{.d = 0, .ccr = Z | C});
static_assert(run({0x83, 0x00, 0x01}, {.d = 0x8000}) == Regs{.d = 0x7FFF, .ccr = V});                      // SUBD
static_assert(run({0x8E, 0x12, 0x35}, {.x = 0x1234}) == Regs{.x = 0x1234, .ccr = N | C});                  // CPX
static_assert(run({0xCE, 0x80, 0x00}, {.ccr = V | C}) == Regs{.x = 0x8000, .ccr = N | C});                 // LDX
static_assert(run({0x08}, {.x = 0xFFFF, .ccr = N | V | C}) == Regs{.x = 0, .ccr = N | V | C | Z});         // INX: Z alone
static_assert(run({0x03}, {.y = 0, .ccr = Z}) == Regs{.y = 0xFFFF});                                       // DEY
static_assert(run({0x1A, 0x81}, {}).ccr == 0 && run({0x1A, 0xE5}, {.d = 0x00FF, .x = 0x0101}).x == 0x0200);  // LEAX B,X
static_assert(run({0x59}, {.d = 0xC000}) == Regs{.d = 0x8000, .ccr = N | C});                              // ASLD: V = N^C
static_assert(run({0x59}, {.d = 0x4000}) == Regs{.d = 0x8000, .ccr = N | V});
static_assert(run({0x49}, {.d = 0x0001}) == Regs{.d = 0, .ccr = Z | V | C});                               // LSRD
static_assert(run({0x18, 0x06}, {.d = 0x0F01}) == Regs{.d = 0x1001, .ccr = H});                            // ABA
static_assert(run({0x18, 0x16}, {.d = 0x0102}) == Regs{.d = 0xFF02, .ccr = N | C});                        // SBA
static_assert(run({0x18, 0x17}, {.d = 0x0202}) == Regs{.d = 0x0202, .ccr = Z});                            // CBA
static_assert(run({0x18, 0x0E}, {.d = 0x8000, .ccr = V}) == Regs{.d = 0x8080, .ccr = N});                  // TAB
static_assert(run({0x18, 0x0F}, {.d = 0x8000}) == Regs{.d = 0, .ccr = Z});                                 // TBA

// C of a product is its bit 7 or 15, to round the high half with an ADCA #0.
static_assert(run({0x12}, {.d = 0x1008}) == Regs{.d = 0x0080, .ccr = C} && run({0x12}, {.d = 0xFFFF, .ccr = N | Z}) == Regs{.d = 0xFE01, .ccr = N | Z});
static_assert(run({0x13}, {.d = 0xFFFF, .y = 0xFFFF}) == Regs{.d = 0x0001, .y = 0xFFFE, .ccr = N});
static_assert(run({0x13}, {.d = 0x0100, .y = 0x0080}) == Regs{.d = 0x8000, .y = 0, .ccr = C});
static_assert(run({0x18, 0x13}, {.d = 0xFFFF, .y = 0x0002}) == Regs{.d = 0xFFFE, .y = 0xFFFF, .ccr = N | C});
static_assert(run({0x18, 0x13}, {.d = 0, .y = 0x1234}) == Regs{.ccr = Z});

static_assert(run({0x18, 0x10}, {.d = 100, .x = 7, .ccr = V | C}) == Regs{.d = 2, .x = 14});               // IDIV
static_assert(run({0x18, 0x10}, {.d = 100, .x = 0}) == Regs{.d = 100, .x = 0xFFFF, .ccr = C});
static_assert(run({0x18, 0x11}, {.d = 1, .x = 2}) == Regs{.d = 0, .x = 0x8000});                           // FDIV: a half
static_assert(run({0x18, 0x11}, {.d = 2, .x = 2}).x == 0xFFFF && run({0x18, 0x11}, {.d = 2, .x = 2}).ccr == V);
static_assert(run({0x18, 0x11}, {.d = 2, .x = 0}).ccr == (V | C));
static_assert(run({0x18, 0x15}, {.d = 0xFF9C, .x = 7}) == Regs{.d = 0xFFFE, .x = 0xFFF2, .ccr = N});       // IDIVS: -100/7
static_assert((run({0x18, 0x15}, {.d = 0x8000, .x = 0xFFFF}).ccr & (V | C)) == V);
static_assert(run({0x11}, {.d = 0x0001, .x = 0x0010, .y = 0x0001}) == Regs{.d = 1, .x = 0x10, .y = 0x1000});  // EDIV
static_assert((run({0x11}, {.d = 0, .x = 1, .y = 1}).ccr & (V | C)) == V && (run({0x11}, {.d = 0, .x = 0, .y = 1}).ccr & C) == C);
static_assert(run({0x18, 0x14}, {.d = 0xFF9C, .x = 7, .y = 0xFFFF}) == Regs{.d = 0xFFFE, .x = 7, .y = 0xFFF2, .ccr = N});  // EDIVS
static_assert((run({0x18, 0x14}, {.d = 0, .x = 0xFFFF, .y = 0x8000}).ccr & (V | C)) == V);                 // -2^31 / -1

// Table A-5.
static_assert(run({0xB7, 0x45}, {.d = 0x1234, .ccr = Z}) == Regs{.d = 0x1234, .x = 0x1234, .ccr = Z});     // D => X
static_assert(run({0xB7, 0x51}, {.d = 0x1200, .x = 0xABCD}).d == 0x12CD);                                  // XL => B
static_assert(run({0xB7, 0x05}, {.d = 0x8012}).x == 0xFF80 && run({0xB7, 0x16}, {.d = 0x8012}).y == 0x0012);  // with the sign
static_assert(run({0xB7, 0x20}, {.d = 0, .ccr = S | C}).d == 0x8100);                                      // CCR => A
static_assert(run({0xB7, 0xC5}, {.d = 1, .x = 2}) == Regs{.d = 2, .x = 1});                                // XGDX
static_assert(run({0xB7, 0x81}, {.d = 0x1234}).d == 0x3412);                                               // EXG A,B
static_assert(run({0xB7, 0x85}, {.d = 0x1234, .x = 0xABCD}) == Regs{.d = 0xCD34, .x = 0x0012});            // $00:A => X, XL => A
static_assert(run({0xB7, 0xD1}, {.d = 0x1234, .x = 0xABCD}) == Regs{.d = 0x12CD, .x = 0xFF34});            // XL => B, $FF:B => X
static_assert(run({0xB7, 0xD0}, {.d = 0x1234, .x = 0xABCD}) == Regs{.d = 0xCD34, .x = 0x0012});            // XL => A, $00:A => X

// X can be cleared by software and not set.
static_assert(run({0x14, 0x40}, {}).ccr == 0 && run({0x10, 0x3F}, {.ccr = S | X | C}).ccr == C && run({0xB7, 0x02}, {.d = 0xFF00}).ccr == 0xBF);

constexpr bool bit(unsigned v, unsigned n) { return ((v >> n) & 1) != 0; }
constexpr uint8_t flags(unsigned r, bool v, bool c, bool h = false) {
    return uint8_t((r == 0 ? Z : 0) | (bit(r, 7) ? N : 0) | (v ? V : 0) | (c ? C : 0) | (h ? H : 0));
}
Regs on_a(uint8_t opcode, unsigned a, unsigned m, uint8_t ccr) {
    return run({opcode, uint8_t(m), 0, 0}, {.d = uint16_t(a << 8), .ccr = ccr});
}

}  // namespace

TEST(sums_have_the_manuals_flags) {
    for (unsigned a = 0; a < 256; a++) {
        for (unsigned m = 0; m < 256; m++) {
            for (const bool carry : {false, true}) {
                const auto before = uint8_t(carry ? C : 0);
                for (const bool with : {false, true}) {
                    const unsigned r = (a + m + (with && carry ? 1 : 0)) & 0xFF;
                    const auto carried = [&](unsigned n) {
                        return (bit(a, n) && bit(m, n)) || (bit(m, n) && !bit(r, n)) || (!bit(r, n) && bit(a, n));
                    };
                    const bool v = (bit(a, 7) && bit(m, 7) && !bit(r, 7)) || (!bit(a, 7) && !bit(m, 7) && bit(r, 7));
                    CHECK(on_a(with ? 0x89 : 0x8B, a, m, before) == (Regs{.d = uint16_t(r << 8), .ccr = flags(r, v, carried(7), carried(3))}));
                }
                for (const bool with : {false, true}) {
                    const unsigned r = (a - m - (with && carry ? 1u : 0u)) & 0xFF;
                    const bool v = (bit(a, 7) && !bit(m, 7) && !bit(r, 7)) || (!bit(a, 7) && bit(m, 7) && bit(r, 7));
                    const bool c = (!bit(a, 7) && bit(m, 7)) || (bit(m, 7) && bit(r, 7)) || (bit(r, 7) && !bit(a, 7));
                    const auto after = uint8_t(flags(r, v, c) | H);  // H stays
                    CHECK(on_a(with ? 0x82 : 0x80, a, m, uint8_t(before | H)) == (Regs{.d = uint16_t(r << 8), .ccr = after}));
                    if (!with) {
                        CHECK(on_a(0x81, a, m, uint8_t(before | H)) == (Regs{.d = uint16_t(a << 8), .ccr = after}));
                    }
                }
            }
        }
    }
}

TEST(logic_leaves_the_carry) {
    for (unsigned a = 0; a < 256; a++) {
        for (unsigned m = 0; m < 256; m++) {
            const auto is = [&](uint8_t opcode, unsigned r, unsigned kept) {
                return on_a(opcode, a, m, V | C) == Regs{.d = uint16_t(kept << 8), .ccr = flags(r, false, true)};
            };
            CHECK(is(0x84, a & m, a & m) && is(0x85, a & m, a) && is(0x86, m, m) && is(0x88, a ^ m, a ^ m) && is(0x8A, a | m, a | m));
        }
    }
}

TEST(one_byte_operations) {
    for (unsigned a = 0; a < 256; a++) {
        for (const bool c : {false, true}) {
            const auto is = [&](uint8_t opcode, unsigned result, bool v, bool carry) {
                const unsigned r = result & 0xFF;
                return on_a(opcode, a, 0, uint8_t((c ? C : 0) | V)) == Regs{.d = uint16_t(r << 8), .ccr = flags(r, v, carry)};
            };
            const auto shifted = [&](uint8_t opcode, unsigned result, bool out) {  // V = N ^ C, after the shift
                return is(opcode, result, bit(result, 7) != out, out);
            };
            CHECK(is(0x40, 0 - a, a == 0x80, a != 0) && is(0x41, ~a, false, true));
            CHECK(is(0x42, a + 1, a == 0x7F, c) && is(0x43, a - 1, a == 0x80, c));
            CHECK(is(0x87, 0, false, false) && is(0x97, a, false, false));
            CHECK(shifted(0x44, a >> 1, bit(a, 0)) && shifted(0x47, (a >> 1) | (a & 0x80), bit(a, 0)));
            CHECK(shifted(0x48, a << 1, bit(a, 7)) && shifted(0x45, (a << 1) | (c ? 1 : 0), bit(a, 7)));
            CHECK(shifted(0x46, (a >> 1) | (c ? 0x80 : 0), bit(a, 0)));
        }
    }
}

// The manual's table is for sums of two BCD numbers: of all of them, with and without a carry in.
TEST(daa_makes_a_sum_of_bcd_numbers_one) {
    const auto bcd = [](unsigned v) { return (v / 10) << 4 | v % 10; };
    for (unsigned a = 0; a < 100; a++) {
        for (unsigned b = 0; b < 100; b++) {
            for (const unsigned c : {0u, 1u}) {
                const Regs sum = on_a(0x89, bcd(a), bcd(b), uint8_t(c));
                const Regs r = run({0x18, 0x07}, sum);
                const unsigned expected = a + b + c;
                CHECK_EQ(r.d >> 8, int(bcd(expected % 100)));
                CHECK_EQ((r.ccr & C) != 0, expected > 99);
            }
        }
    }
}

TEST(branches_go_as_their_names_say) {
    struct Branch {
        uint8_t opcode;
        bool (*taken)(int, int);  // after CMPA: a, m
        bool is_signed;
    };
    constexpr std::array<Branch, 10> kBranches{{
        {0x22, [](int a, int m) { return a > m; }, false},  {0x23, [](int a, int m) { return a <= m; }, false},
        {0x24, [](int a, int m) { return a >= m; }, false}, {0x25, [](int a, int m) { return a < m; }, false},
        {0x26, [](int a, int m) { return a != m; }, false}, {0x27, [](int a, int m) { return a == m; }, false},
        {0x2C, [](int a, int m) { return a >= m; }, true},  {0x2D, [](int a, int m) { return a < m; }, true},
        {0x2E, [](int a, int m) { return a > m; }, true},   {0x2F, [](int a, int m) { return a <= m; }, true},
    }};
    FlatEnv env;
    for (const Branch& b : kBranches) {
        for (int a = 0; a < 256; a += 5) {
            for (int m = 0; m < 256; m += 3) {
                env.load(0x1000, {0x81, uint8_t(m), b.opcode, 0x10});
                CpuState s;
                s.set_a(uint8_t(a));
                s.pc = 0x1000;
                step(s, env);
                step(s, env);
                const bool taken = b.is_signed ? b.taken(int8_t(a), int8_t(m)) : b.taken(a, m);
                CHECK_EQ(s.pc, taken ? 0x1014 : 0x1004);
                CHECK_EQ(s.cycles, taken ? 4u : 2u);
            }
        }
    }
}

namespace {
struct Bench {
    FlatEnv env;
    CpuState s;
    explicit Bench(std::initializer_list<uint8_t> code) {
        env.load(0x1000, code);
        s.pc = 0x1000;
        s.sp = 0x2000;
        s.ccr = 0;
    }
    Bench& go(int n = 1) {
        while (n-- > 0) {
            step(s, env);
        }
        return *this;
    }
};
}  // namespace

TEST(an_index_moves_before_or_after) {
    Bench b({0xA6, 0x20, 0xA6, 0x2F, 0xE6, 0x31, 0xEE, 0xB1});  // ldaa 1,+x; ldaa 1,-x; ldab 2,x+; ldx 2,sp+
    b.s.x = 0x1800;
    b.env.load(0x1800, {0x11, 0x22});
    b.go();
    CHECK(b.s.a() == 0x22 && b.s.x == 0x1801);
    b.go();
    CHECK(b.s.a() == 0x11 && b.s.x == 0x1800);
    b.go();
    CHECK(b.s.b() == 0x11 && b.s.x == 0x1802);
    b.env.word(0x2000, 0xBEEF);
    b.go();
    CHECK(b.s.x == 0xBEEF && b.s.sp == 0x2002);
}

TEST(indirect_operands) {
    Bench b({0xA6, 0xEB, 0x00, 0x10, 0xE6, 0xEF, 0x15, 0xFB, 0x00, 0x04});  // ldaa [16,y]; ldab [d,y]; jsr [4,pcr]
    b.s.y = 0x1800;
    b.env.word(0x1810, 0x1900);
    b.env.load(0x1900, {0x20});
    b.env.word(0x3800, 0x1901);  // y + $2000
    b.env.load(0x1901, {0x77});
    b.env.word(0x100E, 0x1234);
    b.go(2);
    CHECK_EQ(b.s.d, 0x2077);
    b.go();
    CHECK(b.s.pc == 0x1234 && b.s.sp == 0x1FFE && b.env.word(0x1FFE) == 0x100A);
}

// 2,x- is stored to before X moves, and an index register that is stored has moved already.
TEST(a_store_of_its_own_index) {
    Bench b({0x6E, 0x31, 0x6E, 0x21, 0xEE, 0x31});  // stx 2,x+; stx 2,+x; ldx 2,x+
    b.s.x = 0x1800;
    b.go();
    CHECK(b.s.x == 0x1802 && b.env.word(0x1800) == 0x1802);
    b.go();
    CHECK(b.s.x == 0x1804 && b.env.word(0x1804) == 0x1804);
    b.env.word(0x1804, 0x4321);
    b.go();
    CHECK_EQ(b.s.x, 0x4321);
}

TEST(extremes) {
    Bench b({0x18, 0x18, 0x00, 0x18, 0x19, 0x00, 0x18, 0x1E, 0x00, 0x18, 0x1F, 0x00});  // maxa, mina, emaxm, eminm 0,x
    b.s.x = 0x1800;
    b.s.d = 0x3000;
    b.env.word(0x1800, 0x4000);
    b.go();
    CHECK(b.s.a() == 0x40 && b.s.ccr == (N | C));  // of 30 - 40
    b.env.word(0x1800, 0x2000);
    b.go();
    CHECK(b.s.a() == 0x20 && b.s.ccr == 0);
    b.go();
    CHECK(b.env.word(0x1800) == 0x2000 && b.s.ccr == Z);
    b.s.d = 0x1FFF;
    b.go();
    CHECK(b.env.word(0x1800) == 0x1FFF && b.s.ccr == (N | C));
}

TEST(tables_are_interpolated) {
    Bench b({0x18, 0x3D, 0x00, 0x18, 0x3D, 0x00, 0x18, 0x3F, 0x00});  // tbl 0,x twice; etbl 0,x
    b.s.x = 0x1800;
    b.env.load(0x1800, {0x10, 0x20});
    b.s.set_b(0x80);
    b.go();
    CHECK(b.s.a() == 0x18 && b.s.ccr == 0);
    b.env.load(0x1800, {0x20, 0x10});
    b.s.set_b(0x48);  // -4.5: down to $1B, which rounds up
    b.go();
    CHECK(b.s.a() == 0x1B && b.s.ccr == C);
    b.env.load(0x1800, {0x10, 0x00, 0x20, 0x00});
    b.s.set_b(0x40);
    b.go();
    CHECK(b.s.d == 0x1400 && b.s.ccr == 0);
}

TEST(emacs) {
    Bench b({0x18, 0x12, 0x18, 0x20});
    b.s.x = 0x1800;
    b.s.y = 0x1802;
    b.env.word(0x1800, 0xFFFE);  // -2
    b.env.word(0x1802, 0x0003);
    b.env.word(0x1820, 0x0000);
    b.env.word(0x1822, 0x0006);
    b.go();
    CHECK(b.env.word(0x1820) == 0 && b.env.word(0x1822) == 0 && b.s.ccr == (Z | C) && b.s.cycles == 13);
}

TEST(bits_and_moves) {
    // bset 0,x,#$81; brset 0,x,#$81,+4; brclr 0,x,#$7E,+4 (not reached); movw 0,x,2,+x
    Bench b({0x0C, 0x00, 0x81, 0x0E, 0x00, 0x81, 0x04, 0x0F, 0x00, 0x7E, 0x04, 0x18, 0x02, 0x00, 0x21});
    b.s.x = 0x1800;
    b.env.load(0x1800, {0x10, 0x55});
    b.go();
    CHECK(b.env.flat->bytes[0x1800] == 0x91 && b.s.ccr == N);
    b.go();
    CHECK_EQ(b.s.pc, 0x100B);
    b.go();
    CHECK(b.s.x == 0x1802 && b.env.word(0x1802) == 0x9155 && b.s.ccr == N);
    b.env.load(0x1800, {0xFF});
    b.s.pc = 0x1007;
    b.s.x = 0x1800;
    b.go();
    CHECK_EQ(b.s.pc, 0x100B);
}

TEST(loops_count_without_flags) {
    Bench b({0x04, 0x35, 0xFD, 0x04, 0x80, 0x10, 0x04, 0x61, 0x10});  // dbne x,*; ibeq a,+16; tbne b,+16
    b.s.x = 3;
    b.go(3);
    CHECK(b.s.x == 0 && b.s.pc == 0x1003 && b.s.ccr == 0 && b.s.cycles == 9);
    b.s.set_a(0xFF);
    b.go();
    CHECK(b.s.a() == 0 && b.s.pc == 0x1016 && b.s.ccr == 0);
    b.s.pc = 0x1006;
    b.go();
    CHECK_EQ(b.s.pc, 0x1009);
}

TEST(the_stack) {
    Bench b({0x3B, 0x39, 0x36, 0x32, 0x38, 0x31});  // pshd; pshc; psha; pula; pulc; puly
    b.s.d = 0x1234;
    b.s.ccr = Z;
    b.go(3);
    CHECK(b.s.sp == 0x1FFC && b.env.word(0x1FFC) == 0x1204 && b.env.word(0x1FFE) == 0x1234);
    b.s.ccr = 0;
    b.go(3);
    CHECK(b.s.sp == 0x2000 && b.s.y == 0x1234 && b.s.ccr == Z);
}

TEST(a_far_call_and_back) {
    Bench b({0x4A, 0x18, 0x00, 0x0D, 0x4B, 0xE3, 0x00, 0x00});  // call $1800,$0D; call [0,x]
    b.env.load(0x1800, {0x0A});
    b.env.ppage = 0x0E;
    b.go();
    CHECK(b.s.pc == 0x1800 && b.env.ppage == 0x0D && b.s.sp == 0x1FFD);
    CHECK(b.env.flat->bytes[0x1FFD] == 0x0E && b.env.word(0x1FFE) == 0x1004);
    b.go();
    CHECK(b.s.pc == 0x1004 && b.env.ppage == 0x0E && b.s.sp == 0x2000 && b.s.cycles == 14);
    b.s.x = 0x1900;
    b.env.load(0x1900, {0x18, 0x00, 0x03});
    b.go();
    CHECK(b.s.pc == 0x1800 && b.env.ppage == 0x03 && b.env.word(0x1FFE) == 0x1008);
}

// Figure 7-1's stack frame, from an interrupt and from SWI.
TEST(exceptions_stack_everything) {
    Bench b({0x3F, 0xA7});
    b.env.word(0xFFF6, 0x1100);
    b.env.word(0xFFF2, 0x1200);
    b.env.word(0xFFF8, 0x1300);
    b.env.load(0x1100, {0x0B});
    b.s.d = 0xAABB;
    b.s.x = 0x1122;
    b.s.y = 0x3344;
    b.s.ccr = C;
    b.go();
    CHECK(b.s.pc == 0x1100 && b.s.sp == 0x1FF7 && b.s.ccr == (C | I));
    CHECK(b.env.word(0x1FFE) == 0x1001 && b.env.word(0x1FFC) == 0x3344 && b.env.word(0x1FFA) == 0x1122);
    CHECK(b.env.word(0x1FF8) == 0xBBAA && b.env.flat->bytes[0x1FF7] == C);
    b.s.d = b.s.x = b.s.y = 0;
    b.go();
    CHECK(b.s.pc == 0x1001 && b.s.sp == 0x2000 && b.s.d == 0xAABB && b.s.x == 0x1122 && b.s.y == 0x3344 && b.s.ccr == C);
    CHECK_EQ(b.s.cycles, 17u);
    b.env.load(0x1001, {0x18, 0x40});
    b.go();
    CHECK(b.s.pc == 0x1300 && b.env.word(0x1FFE) == 0x1003);
}

// Section 9.4.1's membership functions, with one of its crisp shapes.
TEST(membership_grades) {
    Bench b({0x01, 0x01});
    b.s.x = 0x1800;
    b.s.y = 0x1900;
    b.s.set_a(0x48);
    b.env.load(0x1800, {0x40, 0xD0, 0x08, 0x04, 0x00, 0x40, 0x00, 0x00});
    b.go();
    CHECK(b.env.flat->bytes[0x1900] == 0x40 && b.s.x == 0x1804 && b.s.y == 0x1901);
    b.go();
    CHECK(b.env.flat->bytes[0x1901] == 0x00 && b.s.x == 0x1808 && b.s.y == 0x1902);
}

TEST(rules_and_their_average) {
    // rev over two rules, then wav; ediv
    Bench b({0x18, 0x3A, 0x18, 0x3C, 0x11});
    b.env.load(0x1900, {0x50, 0x80, 0x30, 0x00, 0x00});                          // three inputs, two outputs
    b.env.load(0x1800, {0x00, 0x01, 0xFE, 0x03, 0xFE, 0x02, 0xFE, 0x04, 0xFF});  // out3 = min(in0, in1), out4 = in2
    b.s.x = 0x1800;
    b.s.y = 0x1900;
    b.s.set_a(0xFF);
    b.go();
    CHECK(b.env.word(0x1903) == 0x5030 && b.s.x == 0x1809 && b.s.cycles == 3 + 9 * 3);
    b.env.load(0x1880, {0x10, 0x20});  // singletons
    b.s.x = 0x1880;
    b.s.y = 0x1903;
    b.s.set_b(2);
    b.go();
    CHECK(b.s.x == 0x80 && b.s.y == 0 && b.s.d == 0x50 * 0x10 + 0x30 * 0x20 && b.s.flag(Z));
    b.go();
    CHECK_EQ(b.s.y, (0x50 * 0x10 + 0x30 * 0x20) / 0x80);
}

TEST(weighted_rules) {
    Bench b({0x18, 0x3B});
    b.env.load(0x1900, {0x80, 0x00});  // an input and an output
    b.env.load(0x1910, {0x7F});        // a weight: a half
    for (int k = 0; const uint16_t w : std::array<uint16_t, 4>{0x1900, 0xFFFE, 0x1901, 0xFFFF}) {
        b.env.word(uint16_t(0x1800 + 2 * k++), w);
    }
    b.s.x = 0x1800;
    b.s.y = 0x1910;
    b.s.set_a(0xFF);
    b.s.ccr = C;
    b.go();
    CHECK_EQ(int(b.env.flat->bytes[0x1901]), 0x40);
}
