// Decoding: encodings from the instruction set manual (C166S V2 UM), as the disassembler prints them, and words that are no
// instruction.
#include <string>

#include "c166/decode.h"
#include "c166/isa.h"
#include "mctest/test.h"

using namespace sim::c166;

namespace {
constexpr uint32_t kPc = 0xC0'1000;

std::string text(uint16_t word0, uint16_t word1 = 0) {
    return disassemble(decode(kPc, word0, word1));
}
}  // namespace

TEST(operands_come_out_as_the_manual_has_them) {
    CHECK_EQ(text(0x12F0), "MOV R1, R2");
    CHECK_EQ(text(0x75E0), "MOV R5, #7h");
    CHECK_EQ(text(0xF5E6, 0x1234), "MOV R5, #1234h");
    CHECK_EQ(text(0x08E6, 0xFC00), "MOV CP, #FC00h");
    CHECK_EQ(text(0xF4F2, 0x902C), "MOV R4, 902Ch");
    CHECK_EQ(text(0x2198), "MOV R2, [R1+]");
    CHECK_EQ(text(0x2188), "MOV [-R1], R2");
    CHECK_EQ(text(0x21C4, 0x0010), "MOV [R1 + #10h], R2");
    CHECK_EQ(text(0x3000), "ADD R3, R0");
    CHECK_EQ(text(0x3008), "ADD R3, #0h");
    CHECK_EQ(text(0x3808), "ADD R3, [R0]");
    CHECK_EQ(text(0x3C08), "ADD R3, [R0+]");
    CHECK_EQ(text(0x03F1), "MOVB RL0, RH1");
}

TEST(jumps_are_relative_to_the_next_instruction) {
    CHECK_EQ(text(0xFF0D), "JMPR cc_UC, 1000h");
    CHECK_EQ(text(0x023D), "JMPR cc_NZ, 1006h");
    CHECK_EQ(text(0x00EA, 0x4000), "JMPA cc_UC, 4000h");
    CHECK_EQ(text(0xC0DA, 0x4004), "CALLS C04004h");
    CHECK_EQ(text(0x02BB), "CALLR 1006h");
    CHECK_EQ(text(0x00DB), "RETS");
    CHECK_EQ(text(0x88FB), "RETI");
    CHECK(transfers_control(Op::Reti) && transfers_control(Op::Jmpr) && !transfers_control(Op::Nop));
}

TEST(sequences) {
    CHECK_EQ(text(0x00D1), "ATOMIC #1");
    CHECK_EQ(text(0xB0D1), "EXTR #4");
    CHECK_EQ(text(0x50D7, 0x0300), "EXTP #300h, #2");
    CHECK_EQ(text(0x00D7, 0x0020), "EXTS #20h, #1");
}

TEST(a_protected_instruction_needs_its_complement) {
    CHECK(decode(kPc, 0x7887, 0x8787).op == Op::Idle);
    CHECK(decode(kPc, 0x48B7, 0xB7B7).op == Op::Srst);
    CHECK(decode(kPc, 0x5AA5, 0xA5A5).op == Op::Diswdt);
    CHECK(decode(kPc, 0x4AB5, 0xB5B5).op == Op::Einit);
    CHECK(decode(kPc, 0x48B7, 0xB7B6).op == Op::Illegal);
    CHECK(decode(kPc, 0x49B7, 0xB7B7).op == Op::Illegal);
    CHECK(decode(kPc, 0x4AB5, 0x0000).op == Op::Illegal);
}

TEST(every_word_decodes_to_something_that_prints) {
    size_t illegal = 0;
    for (uint32_t word = 0; word < 0x10000; word++) {
        for (const uint16_t second : {uint16_t{0}, uint16_t{0xFFFF}, uint16_t{0xB7B7}}) {
            const Insn in = decode(kPc, uint16_t(word), second);
            CHECK(in.words == 1 || in.words == 2);
            CHECK(in.cycles >= 1);
            if (disassemble(in).empty()) {
                CHECK(false);
            }
            illegal += in.op == Op::Illegal ? 1 : 0;
        }
    }
    CHECK(illegal > 0);
}
