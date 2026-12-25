// Decoding, in the header so that a static_assert can start from the words of an instruction.
#pragma once

#include "c166/isa.h"

namespace sim::c166 {

namespace decoding {

inline constexpr Op kAlu[8] = {Op::Add, Op::Addc, Op::Sub, Op::Subc, Op::Cmp, Op::Xor, Op::And, Op::Or};

constexpr Operand reg(unsigned r) {
    return {Mode::Reg, uint8_t(r), 0};
}
constexpr Operand imm(unsigned v) {
    return {Mode::Imm, 0, uint16_t(v)};
}
constexpr Operand mem(unsigned v) {
    return {Mode::Mem, 0, uint16_t(v)};
}
constexpr Operand ind(Mode mode, unsigned r, unsigned v = 0) {
    return {mode, uint8_t(r), uint16_t(v)};
}
// an 8-bit `reg` field: a register from F0h, else a special function register
constexpr Operand short_reg(unsigned field) {
    return field >= 0xF0 ? reg(field & 0xF) : Operand{Mode::Sfr, 0, uint16_t(field)};
}
constexpr Operand bit_word(unsigned field) {
    return field >= 0xF0 ? reg(field & 0xF) : Operand{Mode::BitWord, 0, uint16_t(field)};
}

// The 5-bit condition of JMPA and CALLA. Of the odd ones only the four that test the user flags exist.
constexpr int extended_condition(unsigned x) {
    if ((x & 1) == 0) {
        return int(x >> 1);
    }
    return x < 8 ? int(cc::kNusr0 + (x >> 1)) : -1;
}

// Always inline, like cost(): the interpreter decodes every instruction it runs, and the two as calls cost it 5%.
[[gnu::always_inline]] constexpr Insn decode_fields(uint32_t pc, uint16_t word0, uint16_t word1) {
    const unsigned op = word0 & 0xFF;
    const unsigned second = word0 >> 8;
    const unsigned n = second >> 4;
    const unsigned m = second & 0xF;
    const unsigned high = op >> 4;
    const unsigned low = op & 0xF;
    const unsigned w = word1;
    const auto relative = [pc](unsigned displacement, unsigned words) {
        return uint16_t(pc + 2 * words + unsigned(2 * int(int8_t(displacement))));
    };

    Insn in;
    in.words = 1;
    const auto two = [&in](Op o, Operand a, Operand b = {}) {
        in.op = o;
        in.a = a;
        in.b = b;
    };

    // ---- the regular columns
    if (low == 0xD) {
        two(Op::Jmpr, {});
        in.cc = uint8_t(high);
        in.target = relative(second, 1);
        return in;
    }
    if (low == 0xE || low == 0xF) {
        two(low == 0xE ? Op::Bclr : Op::Bset, bit_word(second));
        in.aux = uint8_t(high);
        return in;
    }
    if (high < 8 && low <= 9) {
        in.byte = (low & 1) != 0;
        const Op alu = kAlu[high];
        switch (low >> 1) {
            case 0: two(alu, reg(n), reg(m)); return in;
            case 1: two(alu, short_reg(second), mem(w)); break;
            case 2: two(alu, mem(w), short_reg(second)); break;
            case 3: two(alu, short_reg(second), imm(in.byte ? w & 0xFF : w)); break;
            default:
                two(alu, reg(n), m < 8 ? imm(m) : ind(m < 12 ? Mode::Ind : Mode::IndInc, m & 3));
                return in;
        }
        in.words = 2;
        return in;
    }

    // ---- the others: one word unless it says otherwise
    switch (op) {
        case 0x81: two(Op::Neg, reg(n)); return in;
        case 0xA1: two(Op::Neg, reg(n)); in.byte = true; return in;
        case 0x91: two(Op::Cpl, reg(n)); return in;
        case 0xB1: two(Op::Cpl, reg(n)); in.byte = true; return in;
        case 0x0B: two(Op::Mul, reg(n), reg(m)); return in;
        case 0x1B: two(Op::Mulu, reg(n), reg(m)); return in;
        case 0x2B: two(Op::Prior, reg(n), reg(m)); return in;
        case 0x4B: two(Op::Div, reg(n)); return in;
        case 0x5B: two(Op::Divu, reg(n)); return in;
        case 0x6B: two(Op::Divl, reg(n)); return in;
        case 0x7B: two(Op::Divlu, reg(n)); return in;
        case 0x0C: two(Op::Rol, reg(n), reg(m)); return in;
        case 0x1C: two(Op::Rol, reg(m), imm(n)); return in;
        case 0x2C: two(Op::Ror, reg(n), reg(m)); return in;
        case 0x3C: two(Op::Ror, reg(m), imm(n)); return in;
        case 0x4C: two(Op::Shl, reg(n), reg(m)); return in;
        case 0x5C: two(Op::Shl, reg(m), imm(n)); return in;
        case 0x6C: two(Op::Shr, reg(n), reg(m)); return in;
        case 0x7C: two(Op::Shr, reg(m), imm(n)); return in;
        case 0xAC: two(Op::Ashr, reg(n), reg(m)); return in;
        case 0xBC: two(Op::Ashr, reg(m), imm(n)); return in;

        case 0x80: case 0x90: case 0xA0: case 0xB0:
        case 0x82: case 0x92: case 0xA2: case 0xB2:
        case 0x86: case 0x96: case 0xA6: case 0xB6: {
            constexpr int8_t kStep[4] = {1, 2, -1, -2};
            // the two-word forms have F in the other nibble
            two(Op::CmpAdd, reg(m), low == 0 ? imm(n) : low == 2 ? mem(w) : imm(w));
            in.aux = uint8_t(kStep[high & 3]);
            in.words = low == 0 ? 1 : 2;
            return in;
        }

        case 0x88: two(Op::Mov, ind(Mode::IndDec, m), reg(n)); return in;
        case 0x89: two(Op::Mov, ind(Mode::IndDec, m), reg(n)); in.byte = true; return in;
        case 0x98: two(Op::Mov, reg(n), ind(Mode::IndInc, m)); return in;
        case 0x99: two(Op::Mov, reg(n), ind(Mode::IndInc, m)); in.byte = true; return in;
        case 0xA8: two(Op::Mov, reg(n), ind(Mode::Ind, m)); return in;
        case 0xA9: two(Op::Mov, reg(n), ind(Mode::Ind, m)); in.byte = true; return in;
        case 0xB8: two(Op::Mov, ind(Mode::Ind, m), reg(n)); return in;
        case 0xB9: two(Op::Mov, ind(Mode::Ind, m), reg(n)); in.byte = true; return in;
        case 0xC8: two(Op::Mov, ind(Mode::Ind, n), ind(Mode::Ind, m)); return in;
        case 0xC9: two(Op::Mov, ind(Mode::Ind, n), ind(Mode::Ind, m)); in.byte = true; return in;
        case 0xD8: two(Op::Mov, ind(Mode::IndInc, n), ind(Mode::Ind, m)); return in;
        case 0xD9: two(Op::Mov, ind(Mode::IndInc, n), ind(Mode::Ind, m)); in.byte = true; return in;
        case 0xE8: two(Op::Mov, ind(Mode::Ind, n), ind(Mode::IndInc, m)); return in;
        case 0xE9: two(Op::Mov, ind(Mode::Ind, n), ind(Mode::IndInc, m)); in.byte = true; return in;
        case 0xE0: two(Op::Mov, reg(m), imm(n)); return in;
        case 0xE1: two(Op::Mov, reg(m), imm(n)); in.byte = true; return in;
        case 0xF0: two(Op::Mov, reg(n), reg(m)); return in;
        case 0xF1: two(Op::Mov, reg(n), reg(m)); in.byte = true; return in;
        case 0xC0: two(Op::MovBz, reg(m), reg(n)); return in;
        case 0xD0: two(Op::MovBs, reg(m), reg(n)); return in;

        case 0xEC: two(Op::Push, short_reg(second)); return in;
        case 0xFC: two(Op::Pop, short_reg(second)); return in;

        case 0x9C: two(Op::Jmpi, {}, reg(m)); in.cc = uint8_t(n); return in;
        case 0xAB: two(Op::Calli, {}, reg(m)); in.cc = uint8_t(n); return in;
        case 0xBB: two(Op::Callr, {}); in.target = relative(second, 1); return in;
        case 0x9B: two((second & 1) ? Op::Illegal : Op::Trap, {}); in.aux = uint8_t(second >> 1); return in;
        case 0xCB: two(second == 0x00 ? Op::Ret : Op::Illegal, {}); return in;
        case 0xDB: two(second == 0x00 ? Op::Rets : Op::Illegal, {}); return in;
        case 0xEB: two(Op::Retp, short_reg(second)); return in;
        case 0xFB: two(second == 0x88 ? Op::Reti : Op::Illegal, {}); return in;
        case 0x8C: two(second == 0x00 ? Op::Sbrk : Op::Illegal, {}); return in;
        case 0xCC: two(Op::Nop, {}); in.aux = uint8_t(second & 0x1F); return in;

        case 0xD1:
            two((second & 0x4F) == 0 ? Op::Ext : Op::Illegal, {});
            in.aux = uint8_t((n & 3) + 1);
            in.ext_regs = (second & 0x80) != 0;
            return in;
        case 0xDC:
            two(Op::Ext, {}, reg(m));
            in.aux = uint8_t((n & 3) + 1);
            in.ext = (n & 4) ? ExtKind::Page : ExtKind::Segment;
            in.ext_regs = (n & 8) != 0;
            return in;
        default:
            break;
    }

    // ---- two words
    in.words = 2;
    switch (op) {
        case 0x84: two(Op::Mov, ind(Mode::Ind, m), mem(w)); return in;
        case 0x94: two(Op::Mov, mem(w), ind(Mode::Ind, m)); return in;
        case 0xA4: two(Op::Mov, ind(Mode::Ind, m), mem(w)); in.byte = true; return in;
        case 0xB4: two(Op::Mov, mem(w), ind(Mode::Ind, m)); in.byte = true; return in;
        case 0xC4: two(Op::Mov, ind(Mode::IndOff, m, w), reg(n)); return in;
        case 0xD4: two(Op::Mov, reg(n), ind(Mode::IndOff, m, w)); return in;
        case 0xE4: two(Op::Mov, ind(Mode::IndOff, m, w), reg(n)); in.byte = true; return in;
        case 0xF4: two(Op::Mov, reg(n), ind(Mode::IndOff, m, w)); in.byte = true; return in;
        case 0xE6: two(Op::Mov, short_reg(second), imm(w)); return in;
        case 0xE7: two(Op::Mov, short_reg(second), imm(w & 0xFF)); in.byte = true; return in;
        case 0xF2: two(Op::Mov, short_reg(second), mem(w)); return in;
        case 0xF3: two(Op::Mov, short_reg(second), mem(w)); in.byte = true; return in;
        case 0xF6: two(Op::Mov, mem(w), short_reg(second)); return in;
        case 0xF7: two(Op::Mov, mem(w), short_reg(second)); in.byte = true; return in;
        case 0xC2: two(Op::MovBz, short_reg(second), mem(w)); return in;
        case 0xD2: two(Op::MovBs, short_reg(second), mem(w)); return in;
        case 0xC5: two(Op::MovBz, mem(w), short_reg(second)); return in;
        case 0xD5: two(Op::MovBs, mem(w), short_reg(second)); return in;
        case 0xC6: two(Op::Scxt, short_reg(second), imm(w)); return in;
        case 0xD6: two(Op::Scxt, short_reg(second), mem(w)); return in;

        // BFLDL bitoff, #mask, #data and BFLDH bitoff, #mask, #data have the two bytes the other way round
        case 0x0A: two(Op::Bfld, bit_word(second), imm(w & 0xFF)); in.target = uint16_t(w >> 8); return in;
        case 0x1A:
            two(Op::Bfld, bit_word(second), imm(w & 0xFF00));
            in.target = uint16_t((w & 0xFF) << 8);
            return in;
        case 0x2A: case 0x3A: case 0x4A: case 0x5A: case 0x6A: case 0x7A: {
            constexpr Op kBits[6] = {Op::Bcmp, Op::Bmovn, Op::Bmov, Op::Bor, Op::Band, Op::Bxor};
            two(kBits[high - 2], bit_word(w & 0xFF), bit_word(second));
            in.aux = uint8_t((w >> 8 & 0xF) | (w >> 12 << 4));
            return in;
        }
        case 0x8A: case 0x9A: case 0xAA: case 0xBA: {
            constexpr Op kJumps[4] = {Op::Jb, Op::Jnb, Op::Jbc, Op::Jnbs};
            two((w & 0x0F00) == 0 ? kJumps[high - 8] : Op::Illegal, bit_word(second));
            in.aux = uint8_t(w >> 12);
            in.target = relative(w & 0xFF, 2);
            return in;
        }
        case 0xCA: case 0xEA: {
            const int condition = extended_condition(second >> 3);
            two(condition < 0 ? Op::Illegal : op == 0xCA ? Op::Calla : Op::Jmpa, {});
            in.cc = uint8_t(condition & 0x1F);
            in.target = word1;
            return in;
        }
        case 0xDA: case 0xFA:
            two(op == 0xDA ? Op::Calls : Op::Jmps, {});
            in.segment = uint8_t(second);
            in.target = word1;
            return in;
        case 0xE2: two(Op::Pcall, short_reg(second)); in.target = word1; return in;
        case 0xD7:
            in.ext = (second & 0x40) ? ExtKind::Page : ExtKind::Segment;
            two((second & 0x0F) == 0 ? Op::Ext : Op::Illegal, {}, imm(in.ext == ExtKind::Page ? w & 0x3FF : w & 0xFF));
            in.aux = uint8_t((n & 3) + 1);
            in.ext_regs = (second & 0x80) != 0;
            return in;

        // the protected instructions say everything twice
        case 0xB7: two(second == 0x48 && w == 0xB7B7 ? Op::Srst : Op::Illegal, {}); return in;
        case 0x87: two(second == 0x78 && w == 0x8787 ? Op::Idle : Op::Illegal, {}); return in;
        case 0x97: two(second == 0x68 && w == 0x9797 ? Op::Pwrdn : Op::Illegal, {}); return in;
        case 0xA7: two(second == 0x58 && w == 0xA7A7 ? Op::Srvwdt : Op::Illegal, {}); return in;
        case 0xA5: two(second == 0x5A && w == 0xA5A5 ? Op::Diswdt : Op::Illegal, {}); return in;
        case 0x85: two(second == 0x7A && w == 0x8585 ? Op::Enwdt : Op::Illegal, {}); return in;
        case 0xB5: two(second == 0x4A && w == 0xB5B5 ? Op::Einit : Op::Illegal, {}); return in;

        case 0x83: case 0x93: case 0xA3: case 0xB3: case 0xC3: case 0xD3:
            two(Op::Mac, {});
            return in;
        default:
            break;
    }
    in.words = 1;
    in.op = Op::Illegal;
    return in;
}

constexpr bool is_register(const Operand& o) {
    return o.mode == Mode::Reg || o.mode == Mode::None;
}

// The manual's table (chapter 9), for operands that are at hand.
[[gnu::always_inline]] constexpr uint8_t cost(const Insn& in) {
    switch (in.op) {
        case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu:
            return 19;  // 4, and 15 more until MDL and MDH can be read, which is what follows
        case Op::Scxt: case Op::Pcall: case Op::Rets: case Op::Calli: case Op::Retp:
            return 2;
        case Op::Trap:
            return 3;
        case Op::Reti:
            return 5;
        case Op::Nop:
            return in.aux == 0 ? uint8_t{1} : in.aux;
        case Op::Mov: case Op::MovBz: case Op::MovBs:
            // memory to memory, or an SFR
            return (!is_register(in.a) && !is_register(in.b) && in.b.mode != Mode::Imm) || in.a.mode == Mode::Sfr ||
                           in.b.mode == Mode::Sfr
                       ? 2
                       : 1;
        case Op::Bclr: case Op::Bset: case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor:
        case Op::Bcmp: case Op::Bfld: case Op::Jbc: case Op::Jnbs:
            return is_register(in.a) ? 1 : 2;
        case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp: case Op::Xor: case Op::And: case Op::Or:
            return in.a.mode == Mode::Sfr || in.b.mode == Mode::Sfr ? 2 : 1;
        case Op::Illegal: case Op::Mac: case Op::Neg: case Op::Cpl: case Op::CmpAdd: case Op::Shl: case Op::Shr:
        case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu: case Op::Prior: case Op::Jmpr:
        case Op::Jmpa: case Op::Jmpi: case Op::Jmps: case Op::Jb: case Op::Jnb: case Op::Calla: case Op::Callr:
        case Op::Calls: case Op::Ret: case Op::Push: case Op::Pop: case Op::Ext: case Op::Idle: case Op::Pwrdn:
        case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt: case Op::Einit: case Op::Sbrk:
            return 1;
    }
    return 1;
}

}  // namespace decoding

// `pc` is the instruction's own 24-bit address: relative targets are resolved with it.
constexpr Insn decode(uint32_t pc, uint16_t word0, uint16_t word1) {
    Insn in = decoding::decode_fields(pc, word0, word1);
    in.cycles = decoding::cost(in);
    return in;
}

// Whether the instruction can go anywhere but to the next one.
constexpr bool transfers_control(Op op) {
    switch (op) {
        case Op::Illegal: case Op::Mac: case Op::Jmpr: case Op::Jmpa: case Op::Jmpi: case Op::Jmps: case Op::Jb:
        case Op::Jbc: case Op::Jnb: case Op::Jnbs: case Op::Calla: case Op::Calli: case Op::Callr: case Op::Calls:
        case Op::Pcall: case Op::Trap: case Op::Ret: case Op::Rets: case Op::Retp: case Op::Reti: case Op::Idle:
        case Op::Pwrdn: case Op::Srst: case Op::Sbrk:
            return true;
        case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp: case Op::Xor: case Op::And: case Op::Or:
        case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg: case Op::Cpl: case Op::CmpAdd: case Op::Shl:
        case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu: case Op::Div:
        case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior: case Op::Bclr: case Op::Bset: case Op::Bmov:
        case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp: case Op::Bfld: case Op::Push:
        case Op::Pop: case Op::Scxt: case Op::Ext: case Op::Nop: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt:
        case Op::Einit:
            return false;
    }
    return true;
}

}  // namespace sim::c166
