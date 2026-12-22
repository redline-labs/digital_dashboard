// The encodings: decode() against encode() over every first word, and against words an assembler produced.
#include "avr/assembler.h"
#include "avr/isa.h"
#include "mctest/test.h"

using namespace sim::avr;

// Known words, checked by the compiler (from the instruction set manual's own encodings).
static_assert(decode(0x0000, 0).op == Op::Nop);
static_assert(decode(0x0001, 0).op == Op::Illegal);
static_assert(decode(0xFFFF, 0).op == Op::Illegal, "erased flash is not a program");
static_assert(decode(0x9508, 0).op == Op::Ret);
static_assert(decode(0x95A8, 0).op == Op::Wdr);
static_assert(decode(0x9478, 0).op == Op::Bset && decode(0x9478, 0).bit == 7);  // sei
static_assert(decode(0xE5F1, 0).op == Op::Ldi && decode(0xE5F1, 0).rd == 31 && decode(0xE5F1, 0).k == 0x51);
static_assert(decode(0x940C, 0x3800).op == Op::Jmp && decode(0x940C, 0x3800).k == 0x3800);
static_assert(decode(0xCFFF, 0).op == Op::Rjmp && decode(0xCFFF, 0).k == 0xFFFF);  // rjmp .-2
static_assert(decode(0x9380, 0x0123).op == Op::Sts && decode(0x9380, 0x0123).rd == 24 && decode(0x9380, 0x0123).k == 0x123);
static_assert(decode(0xA9FF, 0).op == Op::Ldd && decode(0xA9FF, 0).rr == kY && decode(0xA9FF, 0).k == 0x37);
static_assert(decode(0xBE0F, 0).op == Op::Out && decode(0xBE0F, 0).k == 0x5F);  // out SREG, r0

TEST(every_word_survives_decode_and_encode) {
    unsigned legal = 0;
    for (uint32_t w = 0; w < 0x10000; w++) {
        const Insn in = decode(uint16_t(w), 0x1234);
        CHECK_EQ(in.words, two_words(uint16_t(w)) ? 2 : 1);
        if (in.op == Op::Illegal) {
            continue;
        }
        legal++;
        const Encoding e = encode(in);
        // aliases: LPM without operands is LPM r0,Z; JMP and CALL ignore the high address bits this part lacks
        const uint32_t canonical = w == 0x95C8 ? 0x9004 : (w & 0xFE0C) == 0x940C ? (w & 0xFE0E) : w;
        if (e.word != canonical) {
            mctest::check(false, disassemble(in, 0).c_str());
        }
        CHECK_EQ(e.words, in.words);
    }
    // A decoder that rejected a whole group would pass the loop, so the count is checked too. Undefined, by the manual:
    // 0x0001-0x00FF (255), 0xF8-0xFF with bit 3 set (1024), five load modes (160), seven store modes (224), and in
    // 0x94-0x95 the columns 4 and B (64), 9 but for IJMP and ICALL (30), and nine of 0x95x8.
    CHECK_EQ(legal, 0x10000u - (255 + 1024 + 160 + 224 + 64 + 30 + 9));
}

TEST(operands_out_of_range_have_no_encoding) {
    CHECK_EQ(encode(Insn{.op = Op::Ldi, .rd = 15, .k = 1}).words, 0);
    CHECK_EQ(encode(Insn{.op = Op::Adiw, .rd = 24, .k = 64}).words, 0);
    CHECK_EQ(encode(Insn{.op = Op::Sbi, .bit = 0, .k = 0x40}).words, 0);
    CHECK_EQ(encode(Insn{.op = Op::Brbs, .bit = 1, .k = 64}).words, 0);
    CHECK_EQ(encode(Insn{.op = Op::Ldd, .rd = 1, .rr = kX, .k = 1}).words, 0);
}

TEST(the_disassembler_prints_what_objdump_prints) {
    const auto text = [](uint16_t w, uint16_t next, uint16_t pc) { return disassemble(decode(w, next), pc); };
    CHECK_EQ(text(0xE5F1, 0, 0), std::string("ldi r31,0x51"));
    CHECK_EQ(text(0x940C, 0x3800, 0), std::string("jmp 0x7000"));
    CHECK_EQ(text(0xF7F1, 0, 0x10), std::string("brne 0x001E"));
    CHECK_EQ(text(0x9478, 0, 0), std::string("sei"));
    CHECK_EQ(text(0x8181, 0, 0), std::string("ldd r24,Z+1"));
    CHECK_EQ(text(0xBE0F, 0, 0), std::string("out 0x3F,r0"));
}
