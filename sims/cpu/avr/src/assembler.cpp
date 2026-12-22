#include "avr/assembler.h"

namespace sim::avr {

namespace {

// The fields as unsigned: an Insn's bytes promote to int, and every encoding below is bit arithmetic.
struct Fields {
    unsigned base, rd, rr, k, bit;
    Fields(unsigned b, const Insn& in) : base(b), rd(in.rd), rr(in.rr), k(in.k), bit(in.bit) {
    }
};

uint16_t reg_reg(unsigned base, const Insn& in) {
    const Fields f(base, in);
    return uint16_t(f.base | (f.rd << 4) | (f.rr & 0x0F) | ((f.rr & 0x10) << 5));
}

uint16_t reg_imm(unsigned base, const Insn& in) {
    const Fields f(base, in);
    return uint16_t(f.base | ((f.rd - 16) << 4) | (f.k & 0x0F) | ((f.k & 0xF0) << 4));
}

uint16_t reg(unsigned base, const Insn& in) {
    const Fields f(base, in);
    return uint16_t(f.base | (f.rd << 4));
}

// LD and ST by addressing mode: the low nibble for (mode, pointer), 0xFF if the pair does not exist
constexpr uint8_t mode_nibble(uint8_t pointer, bool increment) {
    switch (pointer) {
        case kX: return increment ? 0xD : 0xE;
        case kY: return increment ? 0x9 : 0xA;
        case kZ: return increment ? 0x1 : 0x2;
        default: return 0xFF;
    }
}

// Whether the operands fit their fields.
constexpr bool operands_ok(const Insn& in) {
    const bool upper = in.rd >= 16;
    const bool io_low = in.k >= kIoBase && in.k < kIoBase + 0x20;
    if (in.rd > 31 || in.rr > 31 || in.bit > 7) {
        return false;
    }
    switch (in.op) {
        case Op::Movw: return in.rd % 2 == 0 && in.rr % 2 == 0;
        case Op::Muls: return upper && in.rr >= 16;
        case Op::Mulsu:
        case Op::Fmul:
        case Op::Fmuls:
        case Op::Fmulsu: return upper && in.rd < 24 && in.rr >= 16 && in.rr < 24;
        case Op::Cpi:
        case Op::Sbci:
        case Op::Subi:
        case Op::Ori:
        case Op::Andi:
        case Op::Ldi: return upper && in.k < 0x100;
        case Op::Adiw:
        case Op::Sbiw: return in.rd >= 24 && in.rd % 2 == 0 && in.k < 64;
        case Op::Ldd:
        case Op::Std: return (in.rr == kY || in.rr == kZ) && in.k < 64;
        case Op::LdX:
        case Op::StX: return in.rr == kX;
        case Op::LdInc:
        case Op::LdDec:
        case Op::StInc:
        case Op::StDec: return in.rr == kX || in.rr == kY || in.rr == kZ;
        case Op::In:
        case Op::Out: return in.k >= kIoBase && in.k < kIoBase + 0x40;
        case Op::Sbi:
        case Op::Cbi:
        case Op::Sbic:
        case Op::Sbis: return io_low;
        case Op::Rjmp:
        case Op::Rcall: return int16_t(in.k) >= -2048 && int16_t(in.k) < 2048;
        case Op::Brbs:
        case Op::Brbc: return int16_t(in.k) >= -64 && int16_t(in.k) < 64;
        case Op::Illegal: return false;
        case Op::Nop: case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cpse: case Op::Cp: case Op::Sub:
        case Op::Adc: case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Com: case Op::Neg: case Op::Swap:
        case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld: case Op::Bst: case Op::Lds:
        case Op::Sts: case Op::Push: case Op::Pop: case Op::Lpm: case Op::LpmInc: case Op::Spm: case Op::Jmp:
        case Op::Call: case Op::Ijmp: case Op::Icall: case Op::Ret: case Op::Reti: case Op::Sbrc: case Op::Sbrs:
        case Op::Bset: case Op::Bclr: case Op::Sleep: case Op::Break: case Op::Wdr:
            return true;
    }
    return false;
}

uint16_t first_word(const Insn& in) {
    const auto displaced = [&in](unsigned base) {
        const Fields f(base, in);
        return uint16_t(f.base | (f.rd << 4) | (f.rr == kY ? 8u : 0u) | (f.k & 7) | ((f.k & 0x18) << 7) |
                        ((f.k & 0x20) << 8));
    };
    const auto io6 = [&in](unsigned base) {
        const Fields f(base, in);
        const unsigned a = f.k - kIoBase;
        return uint16_t(f.base | (f.rd << 4) | (a & 0x0F) | ((a & 0x30) << 5));
    };
    const auto io5 = [&in](unsigned base) {
        const Fields f(base, in);
        return uint16_t(f.base | ((f.k - kIoBase) << 3) | f.bit);
    };
    const auto wide = [&in](unsigned base) {
        const Fields f(base, in);
        return uint16_t(f.base | ((f.rd - 24) << 3) | (f.k & 0x0F) | ((f.k & 0x30) << 2));
    };
    const auto low3 = [&in](unsigned base) {
        const Fields f(base, in);
        return uint16_t(f.base | ((f.rd - 16) << 4) | (f.rr - 16));
    };

    switch (in.op) {
        case Op::Illegal: return 0xFFFF;
        case Op::Nop: return 0x0000;
        case Op::Movw: return uint16_t(0x0100 | (in.rd << 3) | (in.rr >> 1));
        case Op::Muls: return low3(0x0200);
        case Op::Mulsu: return low3(0x0300);
        case Op::Fmul: return low3(0x0308);
        case Op::Fmuls: return low3(0x0380);
        case Op::Fmulsu: return low3(0x0388);
        case Op::Cpc: return reg_reg(0x0400, in);
        case Op::Sbc: return reg_reg(0x0800, in);
        case Op::Add: return reg_reg(0x0C00, in);
        case Op::Cpse: return reg_reg(0x1000, in);
        case Op::Cp: return reg_reg(0x1400, in);
        case Op::Sub: return reg_reg(0x1800, in);
        case Op::Adc: return reg_reg(0x1C00, in);
        case Op::And: return reg_reg(0x2000, in);
        case Op::Eor: return reg_reg(0x2400, in);
        case Op::Or: return reg_reg(0x2800, in);
        case Op::Mov: return reg_reg(0x2C00, in);
        case Op::Mul: return reg_reg(0x9C00, in);
        case Op::Cpi: return reg_imm(0x3000, in);
        case Op::Sbci: return reg_imm(0x4000, in);
        case Op::Subi: return reg_imm(0x5000, in);
        case Op::Ori: return reg_imm(0x6000, in);
        case Op::Andi: return reg_imm(0x7000, in);
        case Op::Ldi: return reg_imm(0xE000, in);
        case Op::Adiw: return wide(0x9600);
        case Op::Sbiw: return wide(0x9700);
        case Op::Com: return reg(0x9400, in);
        case Op::Neg: return reg(0x9401, in);
        case Op::Swap: return reg(0x9402, in);
        case Op::Inc: return reg(0x9403, in);
        case Op::Asr: return reg(0x9405, in);
        case Op::Lsr: return reg(0x9406, in);
        case Op::Ror: return reg(0x9407, in);
        case Op::Dec: return reg(0x940A, in);
        case Op::Bld: return uint16_t(reg(0xF800, in) | in.bit);
        case Op::Bst: return uint16_t(reg(0xFA00, in) | in.bit);
        case Op::Sbrc: return uint16_t(reg(0xFC00, in) | in.bit);
        case Op::Sbrs: return uint16_t(reg(0xFE00, in) | in.bit);
        case Op::Ldd: return displaced(0x8000);
        case Op::Std: return displaced(0x8200);
        case Op::LdX: return reg(0x900C, in);
        case Op::StX: return reg(0x920C, in);
        case Op::LdInc: return uint16_t(reg(0x9000, in) | mode_nibble(in.rr, true));
        case Op::LdDec: return uint16_t(reg(0x9000, in) | mode_nibble(in.rr, false));
        case Op::StInc: return uint16_t(reg(0x9200, in) | mode_nibble(in.rr, true));
        case Op::StDec: return uint16_t(reg(0x9200, in) | mode_nibble(in.rr, false));
        case Op::Lds: return reg(0x9000, in);
        case Op::Sts: return reg(0x9200, in);
        case Op::Pop: return reg(0x900F, in);
        case Op::Push: return reg(0x920F, in);
        case Op::Lpm: return reg(0x9004, in);
        case Op::LpmInc: return reg(0x9005, in);
        case Op::Spm: return 0x95E8;
        case Op::In: return io6(0xB000);
        case Op::Out: return io6(0xB800);
        case Op::Cbi: return io5(0x9800);
        case Op::Sbic: return io5(0x9900);
        case Op::Sbi: return io5(0x9A00);
        case Op::Sbis: return io5(0x9B00);
        case Op::Rjmp: return uint16_t(0xC000 | (in.k & 0x0FFF));
        case Op::Rcall: return uint16_t(0xD000 | (in.k & 0x0FFF));
        case Op::Jmp: return 0x940C;
        case Op::Call: return 0x940E;
        case Op::Ijmp: return 0x9409;
        case Op::Icall: return 0x9509;
        case Op::Ret: return 0x9508;
        case Op::Reti: return 0x9518;
        case Op::Brbs: return uint16_t(0xF000 | ((in.k & 0x7F) << 3) | in.bit);
        case Op::Brbc: return uint16_t(0xF400 | ((in.k & 0x7F) << 3) | in.bit);
        case Op::Bset: return uint16_t(0x9408 | (in.bit << 4));
        case Op::Bclr: return uint16_t(0x9488 | (in.bit << 4));
        case Op::Sleep: return 0x9588;
        case Op::Break: return 0x9598;
        case Op::Wdr: return 0x95A8;
    }
    return 0xFFFF;
}

}  // namespace

Encoding encode(const Insn& in) {
    if (!operands_ok(in)) {
        return {};
    }
    const uint16_t word = first_word(in);
    return Encoding{word, in.k, uint8_t(two_words(word) ? 2 : 1)};
}

std::vector<uint16_t> Assembler::finish() {
    for (const Fixup& f : fixups_) {
        const uint32_t target = labels_.at(f.target);
        if (target == kUnbound) {
            throw std::logic_error("avr assembler: a label was never bound");
        }
        const bool absolute = f.op == Op::Jmp || f.op == Op::Call;
        const Encoding e =
            encode(Insn{.op = f.op, .bit = f.bit, .k = uint16_t(absolute ? target : target - f.at - 1)});
        if (e.words == 0) {
            throw std::logic_error("avr assembler: a branch does not reach its label");
        }
        words_[f.at] = e.word;
        if (absolute) {
            words_[f.at + 1] = e.next;
        }
    }
    fixups_.clear();
    return words_;
}

std::vector<uint8_t> Assembler::image() {
    std::vector<uint8_t> bytes;
    for (const uint16_t w : finish()) {
        bytes.push_back(uint8_t(w));
        bytes.push_back(uint8_t(w >> 8));
    }
    return bytes;
}

}  // namespace sim::avr
