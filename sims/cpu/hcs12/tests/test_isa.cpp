// Decoding: the addressing modes, lengths and cycles of the S12CPUV2 manual's tables, and the text of an instruction.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "hcs12/disasm.h"
#include "hcs12/isa.h"
#include "mctest/test.h"

using namespace sim::hcs12;

namespace {

using Bytes = std::array<uint8_t, 8>;
constexpr Insn at(uint16_t pc, Bytes b) {
    return decode(pc, [&](uint16_t a) { return b[uint16_t(a - pc)]; });
}
constexpr bool takes(Bytes b, int length, int cycles, int taken = 0) {
    const Insn in = at(0x4000, b);
    return in.length == length && in.next == 0x4000 + length && in.cycles == cycles && in.taken == taken;
}

// The columns of table A-1: LDAA, STAA, INC, JSR, LEAX in each addressing mode.
static_assert(takes({0x86, 1}, 2, 1) && takes({0xCC, 1, 2}, 3, 2) && takes({0x96, 1}, 2, 3) && takes({0xB6, 1, 2}, 3, 3));
static_assert(takes({0xA6, 0x00}, 2, 3) && takes({0xA6, 0xE0, 5}, 3, 3) && takes({0xA6, 0xE2, 1, 2}, 4, 4) &&
              takes({0xA6, 0xE3, 1, 2}, 4, 6) && takes({0xA6, 0xE7}, 2, 6));
static_assert(takes({0x5A, 1}, 2, 2) && takes({0x7A, 1, 2}, 3, 3) && takes({0x6A, 0x00}, 2, 2) &&
              takes({0x6A, 0xE0, 1}, 3, 3) && takes({0x6A, 0xE2, 1, 2}, 4, 3) && takes({0x6A, 0xE3, 1, 2}, 4, 4));
static_assert(takes({0x62, 0x00}, 2, 3) && takes({0x62, 0xE0, 1}, 3, 4) && takes({0x62, 0xE2, 1, 2}, 4, 5) &&
              takes({0x62, 0xE7}, 2, 6) && takes({0x72, 1, 2}, 3, 4));
static_assert(takes({0x17, 1}, 2, 4) && takes({0x16, 1, 2}, 3, 4) && takes({0x15, 0xE2, 1, 2}, 4, 5) && takes({0x15, 0xE7}, 2, 7));
static_assert(takes({0x1A, 0x00}, 2, 2) && takes({0x1A, 0xE2, 1, 2}, 4, 2));
static_assert(takes({0x0E, 0xE2, 1, 2, 3, 4}, 6, 6) && takes({0x1E, 1, 2, 3, 4}, 5, 5) && takes({0x4E, 1, 2, 3}, 4, 4));
static_assert(takes({0x18, 0x03, 1, 2, 3, 4}, 6, 5) && takes({0x18, 0x0B, 1, 2, 3}, 5, 4) && takes({0x18, 0x02, 0, 0}, 4, 5) &&
              takes({0x18, 0x04, 1, 2, 3, 4}, 6, 6));
static_assert(takes({0x4A, 1, 2, 3}, 4, 7) && takes({0x4B, 0xE2, 1, 2, 3}, 5, 8) && takes({0x4B, 0xE3, 1, 2}, 4, 10));
// Branches: 3 taken and 1 not, the long ones 4 and 3.
static_assert(takes({0x26, 0}, 2, 1, 2) && takes({0x20, 0}, 2, 3) && takes({0x21, 0}, 2, 1) &&
              takes({0x18, 0x26, 0, 0}, 4, 3, 1) && takes({0x18, 0x20, 0, 0}, 4, 4) && takes({0x18, 0x21, 0, 0}, 4, 3));

constexpr bool addresses(Bytes b, Mode mode, Reg base, int value) {
    return at(0, b).src == Operand{mode, base, uint16_t(value)};
}
// Table A-3's corners.
static_assert(addresses({0xA6, 0x0F}, Mode::Offset, Reg::X, 15) && addresses({0xA6, 0x10}, Mode::Offset, Reg::X, -16));
static_assert(addresses({0xA6, 0x20}, Mode::PreStep, Reg::X, 1) && addresses({0xA6, 0x27}, Mode::PreStep, Reg::X, 8) &&
              addresses({0xA6, 0x28}, Mode::PreStep, Reg::X, -8) && addresses({0xA6, 0x2F}, Mode::PreStep, Reg::X, -1));
static_assert(addresses({0xA6, 0x71}, Mode::PostStep, Reg::Y, 2) && addresses({0xA6, 0xBF}, Mode::PostStep, Reg::Sp, -1));
static_assert(addresses({0xA6, 0xE1, 0x00}, Mode::Offset, Reg::X, -256) && addresses({0xA6, 0xE9, 0xFF}, Mode::Offset, Reg::Y, -1) &&
              addresses({0xA6, 0xF0, 0xFF}, Mode::Offset, Reg::Sp, 255) && addresses({0xA6, 0xFA, 1, 2}, Mode::Offset, Reg::Pc, 0x102));
static_assert(addresses({0xA6, 0xE4}, Mode::AddA, Reg::X, 0) && addresses({0xA6, 0xED}, Mode::AddB, Reg::Y, 0) &&
              addresses({0xA6, 0xF6}, Mode::AddD, Reg::Sp, 0) && addresses({0xA6, 0xFF}, Mode::IndirectD, Reg::Pc, 0));
// The ninth bit of a loop's offset is in its postbyte.
static_assert(at(0x4000, {0x04, 0x35, 0xFD}).target == 0x4000 && at(0x4000, {0x04, 0x20, 0xFF}).target == 0x4102);
static_assert(at(0xFFFE, {0x20, 0x02}).target == 0x0002);

std::string text(std::vector<uint8_t> code) {
    code.resize(8);
    return disassemble(decode(0x4000, [&](uint16_t a) { return code[a - 0x4000u]; }));
}

}  // namespace

TEST(text_of_an_instruction) {
    CHECK_EQ(text({0xA6, 0x71}), "ldaa 2,y+");
    CHECK_EQ(text({0xA6, 0x2F}), "ldaa 1,-x");
    CHECK_EQ(text({0xEE, 0xE7}), "ldx [d,x]");
    CHECK_EQ(text({0xFC, 0x12, 0x34}), "ldd $1234");
    CHECK_EQ(text({0x6D, 0xAE}), "sty 2,-sp");
    CHECK_EQ(text({0xA6, 0xFA, 0x00, 0x10}), "ldaa $4014,pcr");
    CHECK_EQ(text({0x0E, 0x05, 0x80, 0x03}), "brset 5,x,#$80,$4007");
    CHECK_EQ(text({0x18, 0x06}), "aba");
    CHECK_EQ(text({0x18, 0x0E}), "tab");
    CHECK_EQ(text({0xB7, 0x46}), "tfr d,y");
    CHECK_EQ(text({0xB7, 0x04}), "sex a,d");
    CHECK_EQ(text({0x18, 0x27, 0x00, 0x10}), "lbeq $4014");
    CHECK_EQ(text({0x18, 0x0B, 0x55, 0x12, 0x34}), "movb #$55,$1234");
    CHECK_EQ(text({0x18, 0x1A, 0x00}), "emaxd 0,x");
    CHECK_EQ(text({0x4A, 0x80, 0x00, 0x0D}), "call $8000,$0d");
}

// Whatever the bytes are, an instruction comes of them: a length, a time and a name.
TEST(every_two_byte_start_decodes) {
    unsigned traps = 0;
    for (unsigned v = 0; v < 0x10000; v++) {
        const Insn in = at(0xFFFC, {uint8_t(v >> 8), uint8_t(v), 0xE2, 0xE2, 0xE2, 0xE2, 0xE2, 0xE2});
        CHECK(in.length >= 1 && in.length <= kMaxLength && in.cycles >= 1);
        CHECK(!mnemonic(in).empty() && mnemonic(in).find('?') == std::string::npos);
        traps += in.op == Op::Trap ? 1 : 0;
    }
    CHECK_EQ(traps, 202u);  // the unused opcodes of page 2: $30-$39 and $40-$FF
}
