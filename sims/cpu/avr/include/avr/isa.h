// The AVR instruction set as the ATmega parts with up to 128 KB of flash have it (AVRe+: MUL, MOVW, JMP/CALL, LPM Rd,Z;
// a 16-bit program counter, so no EIJMP/EICALL/ELPM), from the AVR Instruction Set Manual.
//
// decode() turns one or two flash words into an Insn: the operation, its operands already extracted, its length and
// its cycles. Every engine, the disassembler and the JIT read Insns, so the encodings are written down once.
#pragma once

#include <cstdint>
#include <string>

namespace sim::avr {

// SREG bits
namespace sreg {
inline constexpr uint8_t kC = 0x01;
inline constexpr uint8_t kZ = 0x02;
inline constexpr uint8_t kN = 0x04;
inline constexpr uint8_t kV = 0x08;
inline constexpr uint8_t kS = 0x10;
inline constexpr uint8_t kH = 0x20;
inline constexpr uint8_t kT = 0x40;
inline constexpr uint8_t kI = 0x80;
inline constexpr uint8_t kArithmetic = 0x3F;  // what an ALU operation may change
}  // namespace sreg

enum class Op : uint8_t {
    Illegal,
    Nop,
    // register, register
    Movw, Muls, Mulsu, Fmul, Fmuls, Fmulsu, Mul, Cpc, Sbc, Add, Cpse, Cp, Sub, Adc, And, Eor, Or, Mov,
    // register, immediate
    Cpi, Sbci, Subi, Ori, Andi, Ldi, Adiw, Sbiw,
    // one register
    Com, Neg, Swap, Inc, Asr, Lsr, Ror, Dec, Bld, Bst,
    // data space: Ldd/Std through Y or Z with a displacement; the others by addressing mode
    Ldd, Std, LdX, LdInc, LdDec, StX, StInc, StDec, Lds, Sts, Push, Pop,
    // program memory
    Lpm, LpmInc, Spm,
    // I/O space
    In, Out, Sbi, Cbi, Sbic, Sbis,
    // control flow
    Rjmp, Rcall, Jmp, Call, Ijmp, Icall, Ret, Reti, Brbs, Brbc, Sbrc, Sbrs,
    // the machine
    Bset, Bclr, Sleep, Break, Wdr,
};

struct Insn {
    Op op = Op::Illegal;
    uint8_t rd = 0;      // destination (or the only) register; Out/Sts/St*/Push: the source
    uint8_t rr = 0;      // source register; the pointer's low register for LD/ST (26 X, 28 Y, 30 Z)
    uint8_t bit = 0;     // Bld/Bst/Sbrc/Sbrs/Sbi/...: the bit; Brbs/Brbc/Bset/Bclr: the SREG bit
    uint8_t words = 1;   // 1 or 2
    uint8_t cycles = 1;  // not taken / not skipped; a taken branch costs 1 more, a skip the words it skips
    // an immediate, a displacement, a data address (I/O operands are already data addresses), or a branch's target as
    // an offset in words from the next instruction (Rjmp, Rcall, Brbs, Brbc) or an absolute word (Jmp, Call)
    uint16_t k = 0;
    uint16_t raw = 0;
};

inline constexpr uint8_t kX = 26;
inline constexpr uint8_t kY = 28;
inline constexpr uint8_t kZ = 30;
inline constexpr uint16_t kIoBase = 0x20;  // an I/O address in the data space

// Whether the first word is that of a two-word instruction (LDS, STS, JMP, CALL): what a skip must step over.
constexpr bool two_words(uint16_t w) {
    return (w & 0xFC0F) == 0x9000 || (w & 0xFE0C) == 0x940C;
}

constexpr Insn decode(uint16_t w, uint16_t next) {
    Insn in;
    in.raw = w;
    const auto d5 = uint8_t((w >> 4) & 0x1F);
    const auto r5 = uint8_t((w & 0x0F) | ((w >> 5) & 0x10));
    const auto d4 = uint8_t(16 + ((w >> 4) & 0x0F));
    const auto k8 = uint16_t((w & 0x0F) | ((w >> 4) & 0xF0));

    const auto set = [&in](Op op, uint8_t rd, uint8_t rr, uint16_t k, uint8_t cycles) {
        in.op = op;
        in.rd = rd;
        in.rr = rr;
        in.k = k;
        in.cycles = cycles;
        return in;
    };
    const auto rr = [&](Op op) { return set(op, d5, r5, 0, 1); };
    const auto imm = [&](Op op) { return set(op, d4, 0, k8, 1); };

    switch (w >> 12) {
        case 0x0:
            switch ((w >> 10) & 3) {
                case 1: return rr(Op::Cpc);
                case 2: return rr(Op::Sbc);
                case 3: return rr(Op::Add);
                default: break;
            }
            switch ((w >> 8) & 3) {
                case 0: return w == 0 ? set(Op::Nop, 0, 0, 0, 1) : in;
                case 1: return set(Op::Movw, uint8_t(((w >> 4) & 0x0F) * 2), uint8_t((w & 0x0F) * 2), 0, 1);
                case 2: return set(Op::Muls, d4, uint8_t(16 + (w & 0x0F)), 0, 2);
                default: break;
            }
            {
                constexpr Op kOps[4] = {Op::Mulsu, Op::Fmul, Op::Fmuls, Op::Fmulsu};
                return set(kOps[((w >> 6) & 2) | ((w >> 3) & 1)], uint8_t(16 + ((w >> 4) & 7)), uint8_t(16 + (w & 7)),
                           0, 2);
            }
        case 0x1: {
            constexpr Op kOps[4] = {Op::Cpse, Op::Cp, Op::Sub, Op::Adc};
            return rr(kOps[(w >> 10) & 3]);
        }
        case 0x2: {
            constexpr Op kOps[4] = {Op::And, Op::Eor, Op::Or, Op::Mov};
            return rr(kOps[(w >> 10) & 3]);
        }
        case 0x3: return imm(Op::Cpi);
        case 0x4: return imm(Op::Sbci);
        case 0x5: return imm(Op::Subi);
        case 0x6: return imm(Op::Ori);
        case 0x7: return imm(Op::Andi);
        case 0x8:
        case 0xA: {
            const auto q = uint16_t((w & 7) | ((w >> 7) & 0x18) | ((w >> 8) & 0x20));
            return set((w & 0x0200) ? Op::Std : Op::Ldd, d5, (w & 8) ? kY : kZ, q, 2);
        }
        case 0x9: break;
        case 0xB: {
            const auto a = uint16_t(kIoBase + ((w & 0x0F) | ((w >> 5) & 0x30)));
            return set((w & 0x0800) ? Op::Out : Op::In, d5, 0, a, 1);
        }
        case 0xC:
        case 0xD: {
            const auto offset = uint16_t((w & 0x0800) ? (w | 0xF000) : (w & 0x0FFF));
            return (w & 0x1000) ? set(Op::Rcall, 0, 0, offset, 3) : set(Op::Rjmp, 0, 0, offset, 2);
        }
        case 0xE: return imm(Op::Ldi);
        default: {  // 0xF
            in.bit = uint8_t(w & 7);
            if (!(w & 0x0800)) {
                const auto offset = uint16_t(((w >> 3) & 0x7F) | ((w & 0x0200) ? 0xFF80 : 0));
                return set((w & 0x0400) ? Op::Brbc : Op::Brbs, 0, 0, offset, 1);
            }
            if (w & 8) {
                return in;
            }
            constexpr Op kOps[4] = {Op::Bld, Op::Bst, Op::Sbrc, Op::Sbrs};
            return set(kOps[(w >> 9) & 3], d5, 0, 0, 1);
        }
    }

    // 1001 ....
    switch ((w >> 9) & 7) {
        case 0:  // loads
        case 1:  // stores
        {
            const bool store = (w & 0x0200) != 0;
            const Op x = store ? Op::StX : Op::LdX;
            const Op inc = store ? Op::StInc : Op::LdInc;
            const Op dec = store ? Op::StDec : Op::LdDec;
            switch (w & 0x0F) {
                case 0x0:
                    in.words = 2;
                    return set(store ? Op::Sts : Op::Lds, d5, 0, next, 2);
                case 0x1: return set(inc, d5, kZ, 0, 2);
                case 0x2: return set(dec, d5, kZ, 0, 2);
                case 0x4: return store ? in : set(Op::Lpm, d5, kZ, 0, 3);
                case 0x5: return store ? in : set(Op::LpmInc, d5, kZ, 0, 3);
                case 0x9: return set(inc, d5, kY, 0, 2);
                case 0xA: return set(dec, d5, kY, 0, 2);
                case 0xC: return set(x, d5, kX, 0, 2);
                case 0xD: return set(inc, d5, kX, 0, 2);
                case 0xE: return set(dec, d5, kX, 0, 2);
                case 0xF: return set(store ? Op::Push : Op::Pop, d5, 0, 0, 2);
                default: return in;
            }
        }
        case 2:
            switch (w & 0x0F) {
                case 0x0: return set(Op::Com, d5, 0, 0, 1);
                case 0x1: return set(Op::Neg, d5, 0, 0, 1);
                case 0x2: return set(Op::Swap, d5, 0, 0, 1);
                case 0x3: return set(Op::Inc, d5, 0, 0, 1);
                case 0x5: return set(Op::Asr, d5, 0, 0, 1);
                case 0x6: return set(Op::Lsr, d5, 0, 0, 1);
                case 0x7: return set(Op::Ror, d5, 0, 0, 1);
                case 0xA: return set(Op::Dec, d5, 0, 0, 1);
                case 0xC:
                case 0xD:
                case 0xE:
                case 0xF:
                    // the high address bits are for parts with more flash than a 16-bit pc reaches
                    in.words = 2;
                    return (w & 2) ? set(Op::Call, 0, 0, next, 4) : set(Op::Jmp, 0, 0, next, 3);
                case 0x8:
                    if (!(w & 0x0100)) {
                        in.bit = uint8_t((w >> 4) & 7);
                        return set((w & 0x80) ? Op::Bclr : Op::Bset, 0, 0, 0, 1);
                    }
                    switch ((w >> 4) & 0x0F) {
                        case 0x0: return set(Op::Ret, 0, 0, 0, 4);
                        case 0x1: return set(Op::Reti, 0, 0, 0, 4);
                        case 0x8: return set(Op::Sleep, 0, 0, 0, 1);
                        case 0x9: return set(Op::Break, 0, 0, 0, 1);
                        case 0xA: return set(Op::Wdr, 0, 0, 0, 1);
                        case 0xC: return set(Op::Lpm, 0, kZ, 0, 3);
                        case 0xE: return set(Op::Spm, 0, kZ, 0, 1);
                        default: return in;
                    }
                case 0x9:
                    return w == 0x9409 ? set(Op::Ijmp, 0, kZ, 0, 2) : w == 0x9509 ? set(Op::Icall, 0, kZ, 0, 3) : in;
                default: return in;
            }
        case 3: {
            const auto d = uint8_t(24 + ((w >> 3) & 6));
            const auto k6 = uint16_t((w & 0x0F) | ((w >> 2) & 0x30));
            return set((w & 0x0100) ? Op::Sbiw : Op::Adiw, d, 0, k6, 2);
        }
        case 4:
        case 5: {
            constexpr Op kOps[4] = {Op::Cbi, Op::Sbic, Op::Sbi, Op::Sbis};
            const Op op = kOps[(w >> 8) & 3];
            in.bit = uint8_t(w & 7);
            return set(op, 0, 0, uint16_t(kIoBase + ((w >> 3) & 0x1F)), (op == Op::Cbi || op == Op::Sbi) ? 2 : 1);
        }
        default: return set(Op::Mul, d5, r5, 0, 2);  // 6, 7
    }
}

// "ldd r24,Z+3"; branch targets as byte addresses, as avr-objdump prints them. `pc` is the instruction's word address.
std::string disassemble(const Insn& in, uint16_t pc);

}  // namespace sim::avr
