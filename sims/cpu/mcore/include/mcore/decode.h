// An instruction word to what it means (isa.h): binutils' encodings (opcodes/mcore-opc.h), and the forms that binutils
// does not assemble but the core runs.
#pragma once

#include <array>
#include <cstdint>

#include "mcore/isa.h"

namespace sim::mcore {

namespace decoding {

constexpr Insn insn(Op op, uint32_t x = 0, uint32_t y = 0, uint32_t imm = 0, uint8_t size = 0) {
    return {.op = op, .x = uint8_t(x), .y = uint8_t(y), .size = size, .imm = imm};
}
inline constexpr Insn kUnsupported = insn(Op::Unsupported);

// 0x0000 to 0x00FF
constexpr Insn control_word(uint16_t word) {
    constexpr std::array kAlone{Op::Bkpt, Op::Sync, Op::Rte, Op::Rfi, Op::Stop, Op::Wait, Op::Doze, Op::Idly4};
    const uint32_t x = word & 15u;
    if (word < 0x08) {
        return insn(kAlone[word]);
    }
    if (word < 0x0C) {
        return insn(Op::Trap, 0, 0, word & 3u);
    }
    if (word < 0x0E) {
        return insn(Op::Dispatch, 0, 0, (word & 1u) << 13);
    }
    switch (word >> 4) {
        case 0x2: return insn(Op::Mvc, x);
        case 0x3: return insn(Op::Mvcv, x);
        // binutils refuses the list forms whose base is in the list, or that start at r0 or r15; the core runs them
        // (measured)
        case 0x4: return insn(Op::Ldq, 0, x);
        case 0x5: return insn(Op::Stq, 0, x);
        case 0x6: return insn(Op::Ldm, 0, 0, x);
        case 0x7: return insn(Op::Stm, 0, 0, x);
        case 0x8: return insn(Op::Dect, x);
        case 0x9: return insn(Op::Decf, x);
        case 0xA: return insn(Op::Inct, x);
        case 0xB: return insn(Op::Incf, x);
        case 0xC: return insn(Op::Jmp, x);
        case 0xD: return insn(Op::Jsr, x);
        case 0xE: return insn(Op::Ff1, x);
        case 0xF: return insn(Op::Brev, x);
        default: return kUnsupported;
    }
}

// 0x0100 to 0x01FF
constexpr Insn extract_word(uint16_t word) {
    constexpr std::array kOps{Op::Xtrb,  Op::Xtrb,   Op::Xtrb,  Op::Xtrb,  Op::Zextb, Op::Sextb, Op::Zexth, Op::Sexth,
                              Op::Declt, Op::Tstnbz, Op::Decgt, Op::Decne, Op::Clrt,  Op::Clrf,  Op::Abs,   Op::Not};
    const uint32_t x = word & 15u;
    const uint32_t which = (word >> 4) & 15u;
    return which < 4 ? insn(Op::Xtrb, kExtractedByte, x, 3 - which) : insn(kOps[which], x);
}

// 0x0200 to 0x0FFF and 0x1200 to 0x1FFF, but for the control registers
constexpr Insn register_pair(uint16_t word) {
    constexpr Op kNone = Op::Unsupported;
    constexpr std::array kOps{kNone,     kNone,     Op::Movt,  Op::Mult,  kNone,    Op::Subu,  Op::Addc, Op::Subc,
                              kNone,     kNone,     Op::Movf,  Op::Lsr,   Op::Cmphs, Op::Cmplt, Op::Tst,  Op::Cmpne,
                              kNone,     kNone,     Op::Mov,   Op::Bgenr, Op::Rsub, Op::Ixw,   Op::And,  Op::Xor,
                              kNone,     kNone,     Op::Asr,   Op::Lsl,   Op::Addu, Op::Ixh,   Op::Or,   Op::Andn};
    const Op op = kOps[word >> 8];
    return op == kNone ? kUnsupported : insn(op, word & 15u, (word >> 4) & 15u);
}

// 0x1000 to 0x11FF and 0x1800 to 0x19FF
constexpr Insn control_register(uint16_t word) {
    if (word >= 0x11F0 && word < 0x1200) {
        return insn((word & 8) != 0 ? Op::Psrset : Op::Psrclr, 0, 0, word & 7u);
    }
    const uint32_t n = (word >> 4) & 31u;
    return n < control::kCount ? insn(word < 0x1800 ? Op::Mfcr : Op::Mtcr, word & 15u, 0, n) : kUnsupported;
}

// 0x2000 to 0x3FFF. Some immediates are operations of their own.
constexpr Insn register_immediate(uint16_t word) {
    const uint32_t x = word & 15u;
    const uint32_t n = (word >> 4) & 31u;
    const auto shift = [&](Op by_one, Op by_n) { return n == 0 ? insn(by_one, x) : insn(by_n, x, 0, n); };
    switch ((word >> 9) & 15u) {
        case 0x0: return insn(Op::Addi, x, 0, n + 1);
        case 0x1: return insn(Op::Cmplti, x, 0, n + 1);
        case 0x2: return insn(Op::Subi, x, 0, n + 1);
        case 0x4: return insn(Op::Rsubi, x, 0, n);
        case 0x5: return insn(Op::Cmpnei, x, 0, n);
        case 0x6:
            return n == 0   ? insn(Op::Bmaski, x, 0, 32)
                   : n == 1 ? insn(Op::Divu, x, kExtractedByte)
                   : n < 8  ? kUnsupported
                            : insn(Op::Bmaski, x, 0, n);
        case 0x7: return insn(Op::Andi, x, 0, n);
        case 0x8: return insn(Op::Bclri, x, 0, n);
        case 0x9:
            return n == 1  ? insn(Op::Divs, x, kExtractedByte)
                   : n < 7 ? kUnsupported
                           : insn(Op::Bgeni, x, 0, n);
        case 0xA: return insn(Op::Bseti, x, 0, n);
        case 0xB: return insn(Op::Btsti, x, 0, n);
        case 0xC: return shift(Op::Xsr, Op::Rotli);
        case 0xD: return shift(Op::Asrc, Op::Asri);
        case 0xE: return shift(Op::Lslc, Op::Lsli);
        case 0xF: return shift(Op::Lsrc, Op::Lsri);
        default: return kUnsupported;
    }
}

// 0x8000 to 0xDFFF. The displacement counts in units of what is moved.
constexpr Insn load_store(uint16_t word) {
    constexpr std::array kOps{Op::Ld, Op::St, Op::Ldb, Op::Stb, Op::Ldh, Op::Sth};
    constexpr std::array<uint8_t, 6> kSizes{4, 4, 1, 1, 2, 2};
    const uint32_t which = (word >> 12) - 8u;
    return insn(kOps[which], (word >> 8) & 15u, word & 15u, ((word >> 4) & 15u) * kSizes[which], kSizes[which]);
}

// 0x0400 to 0x04FF, 0x7000 to 0x7FFF and 0xE000 to 0xFFFF
constexpr Insn pc_relative(uint16_t word, uint32_t pc) {
    const uint32_t next = pc + kInstructionSize;
    if (word < 0x0500) {
        return insn(Op::Loopt, (word >> 4) & 15u, 0, next - 2 * (16 - (word & 15u)));
    }
    if (word < 0x8000) {
        const uint32_t x = (word >> 8) & 15u;
        const uint32_t literal = (next + 4 * (word & 0xFFu)) & ~3u;
        return x == 0    ? insn(Op::Jmpi, 0, 0, literal)
               : x == 15 ? insn(Op::Jsri, 0, 0, literal)
                         : insn(Op::Lrw, x, 0, literal);
    }
    constexpr std::array kBranches{Op::Bt, Op::Bf, Op::Br, Op::Bsr};
    const uint32_t d = word & 0x7FFu;
    const uint32_t distance = (d & 0x400) != 0 ? d - 0x800 : d;  // 11 bits with their sign, in words
    return insn(kBranches[(word >> 11) & 3u], 0, 0, next + 2 * distance);
}

}  // namespace decoding

// The word at `pc`. One the core does not have is Op::Unsupported.
constexpr Insn decode(uint16_t word, uint32_t pc) {
    using namespace decoding;
    const uint32_t top = word >> 8;
    if (top == 0x04 || (top >= 0x70 && top < 0x80) || top >= 0xE0) {
        return pc_relative(word, pc);
    }
    if (top >= 0x80) {
        return load_store(word);
    }
    if (top >= 0x60) {
        return top < 0x68    ? insn(Op::Movi, word & 15u, 0, (word >> 4) & 127u)
               : top == 0x68 ? insn(Op::Mulsh, word & 15u, (word >> 4) & 15u)
                             : kUnsupported;
    }
    if (top >= 0x40) {
        return kUnsupported;
    }
    if (top >= 0x20) {
        return register_immediate(word);
    }
    switch (top) {
        case 0x00: return control_word(word);
        case 0x01: return extract_word(word);
        case 0x10: case 0x11: case 0x18: case 0x19: return control_register(word);
        default: return register_pair(word);
    }
}

}  // namespace sim::mcore
