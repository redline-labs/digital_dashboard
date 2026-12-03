// The Thumb decoder: 16-bit encodings (A6.2) and 32-bit ones (A6.3), into the same operations as ARM. Every Insn
// carries flag::kThumb, which the executor needs for the PC's read value (+4), Thumb's rules for writing the PC, and
// the IT block's condition.
#include "decode_common.h"

namespace sim::armv7 {

using detail::bit;
using detail::bits;
using detail::byte;
using detail::set_imm_shift;

namespace {

Insn t16(uint32_t hw, Op op) {
    Insn in;
    in.word = hw;
    in.length = 2;
    in.op = op;
    in.flags = flag::kThumb;
    return in;
}

Insn t32(uint32_t w, Op op) {
    Insn in;
    in.word = w;
    in.length = 4;
    in.op = op;
    in.flags = flag::kThumb;
    return in;
}

Insn undef16(uint32_t hw) {
    Insn in = detail::undefined(hw);
    in.length = 2;
    in.flags = flag::kThumb;
    return in;
}

Insn undef32(uint32_t w) {
    Insn in = detail::undefined(w);
    in.length = 4;
    in.flags = flag::kThumb;
    return in;
}

// ------------------------------------------------------------------------------------------------ 16-bit

// Shift (immediate), add, subtract, move and compare (A6.2.1).
Insn shift_add_sub_mov_cmp(uint32_t hw) {
    const uint32_t op = bits(hw, 13, 9);
    Insn in = t16(hw, Op::Mov);
    in.flags |= flag::kSOutsideIt;
    if (op < 0x0C) {  // LSL/LSR/ASR #imm5: MOV Rd, Rm, <shift>
        in.op = Op::Mov;
        in.rd = byte(hw, 2, 0);
        in.rm = byte(hw, 5, 3);
        set_imm_shift(in, bits(hw, 12, 11), bits(hw, 10, 6));
        return in;
    }
    switch (op) {
        case 0x0C:
        case 0x0D:
            in.op = op == 0x0C ? Op::Add : Op::Sub;
            in.rd = byte(hw, 2, 0);
            in.rn = byte(hw, 5, 3);
            in.rm = byte(hw, 8, 6);
            return in;
        case 0x0E:
        case 0x0F:
            in.op = op == 0x0E ? Op::Add : Op::Sub;
            in.rd = byte(hw, 2, 0);
            in.rn = byte(hw, 5, 3);
            in.imm = bits(hw, 8, 6);
            in.flags |= flag::kImm;
            return in;
        default: {
            constexpr Op kOps[4] = {Op::Mov, Op::Cmp, Op::Add, Op::Sub};
            in.op = kOps[(op >> 2) & 3];
            in.rd = byte(hw, 10, 8);
            in.rn = in.rd;
            in.imm = bits(hw, 7, 0);
            in.flags |= flag::kImm;
            if (in.op == Op::Cmp) {
                in.flags = (in.flags & ~flag::kSOutsideIt) | flag::kS;
            }
            return in;
        }
    }
}

// Data processing (A6.2.2): Rdn = Rdn op Rm.
Insn data_processing16(uint32_t hw) {
    const uint32_t op = bits(hw, 9, 6);
    Insn in = t16(hw, Op::And);
    in.rd = byte(hw, 2, 0);
    in.rn = in.rd;
    in.rm = byte(hw, 5, 3);
    in.flags |= flag::kSOutsideIt;
    auto shift_by_reg = [&](uint8_t type) {
        in.op = Op::Mov;
        in.rm = in.rd;
        in.ra = byte(hw, 5, 3);
        in.shift_type = type;
        in.flags |= flag::kRegShift;
        return in;
    };
    switch (op) {
        case 0x0: in.op = Op::And; return in;
        case 0x1: in.op = Op::Eor; return in;
        case 0x2: return shift_by_reg(kLsl);
        case 0x3: return shift_by_reg(kLsr);
        case 0x4: return shift_by_reg(kAsr);
        case 0x5: in.op = Op::Adc; return in;
        case 0x6: in.op = Op::Sbc; return in;
        case 0x7: return shift_by_reg(kRor);
        case 0x8:
            in.op = Op::Tst;
            in.flags = (in.flags & ~flag::kSOutsideIt) | flag::kS;
            return in;
        case 0x9:  // RSBS Rd, Rn, #0
            in.op = Op::Rsb;
            in.rn = byte(hw, 5, 3);
            in.imm = 0;
            in.flags |= flag::kImm;
            return in;
        case 0xA:
            in.op = Op::Cmp;
            in.flags = (in.flags & ~flag::kSOutsideIt) | flag::kS;
            return in;
        case 0xB:
            in.op = Op::Cmn;
            in.flags = (in.flags & ~flag::kSOutsideIt) | flag::kS;
            return in;
        case 0xC: in.op = Op::Orr; return in;
        case 0xD:  // MULS Rdm, Rn, Rdm
            in.op = Op::Mul;
            in.rn = byte(hw, 5, 3);
            in.rm = in.rd;
            return in;
        case 0xE: in.op = Op::Bic; return in;
        default: in.op = Op::Mvn; return in;
    }
}

// Special data instructions and branch and exchange (A6.2.3).
Insn special16(uint32_t hw) {
    const uint32_t op = bits(hw, 9, 6);
    const uint8_t rdn = byte((bit(hw, 7) ? 8u : 0u) | bits(hw, 2, 0));
    const uint8_t rm = byte(hw, 6, 3);
    Insn in = t16(hw, Op::Add);
    in.rd = rdn;
    in.rn = rdn;
    in.rm = rm;
    if ((op & 0xC) == 0) {
        in.op = Op::Add;
        return in;
    }
    // 0100 (both registers low) is UNPREDICTABLE: it compares like the others.
    if ((op & 0xC) == 0x4) {
        in.op = Op::Cmp;
        in.flags |= flag::kS;
        return in;
    }
    if ((op & 0xC) == 0x8) {
        in.op = Op::Mov;
        return in;
    }
    in.op = (op & 2) ? Op::BlxReg : Op::Bx;
    in.rm = rm;
    return in;
}

// Load/store single data item (A6.2.4).
Insn load_store16(uint32_t hw) {
    const uint32_t op_a = bits(hw, 15, 12);
    const uint32_t op_b = bits(hw, 11, 9);
    Insn in = t16(hw, Op::Ldr);
    in.flags |= flag::kP | flag::kU;
    if (op_a == 0x5) {
        constexpr Op kOps[8] = {Op::Str, Op::Strh, Op::Strb, Op::Ldrsb, Op::Ldr, Op::Ldrh, Op::Ldrb, Op::Ldrsh};
        in.op = kOps[op_b];
        in.rd = byte(hw, 2, 0);
        in.rn = byte(hw, 5, 3);
        in.rm = byte(hw, 8, 6);
        return in;
    }
    const bool load = (op_b & 4) != 0;
    in.flags |= flag::kImm;
    switch (op_a) {
        case 0x6:
            in.op = load ? Op::Ldr : Op::Str;
            in.imm = bits(hw, 10, 6) * 4;
            break;
        case 0x7:
            in.op = load ? Op::Ldrb : Op::Strb;
            in.imm = bits(hw, 10, 6);
            break;
        case 0x8:
            in.op = load ? Op::Ldrh : Op::Strh;
            in.imm = bits(hw, 10, 6) * 2;
            break;
        default:  // SP-relative
            in.op = load ? Op::Ldr : Op::Str;
            in.rd = byte(hw, 10, 8);
            in.rn = 13;
            in.imm = bits(hw, 7, 0) * 4;
            return in;
    }
    in.rd = byte(hw, 2, 0);
    in.rn = byte(hw, 5, 3);
    return in;
}

// Miscellaneous 16-bit instructions (A6.2.5).
Insn misc16(uint32_t hw) {
    const uint32_t op = bits(hw, 11, 5);
    Insn in = t16(hw, Op::Nop);
    if ((op & 0x7C) == 0x00 || (op & 0x7C) == 0x04) {
        in.op = (op & 0x04) ? Op::Sub : Op::Add;
        in.rd = 13;
        in.rn = 13;
        in.imm = bits(hw, 6, 0) * 4;
        in.flags |= flag::kImm;
        return in;
    }
    if ((op & 0x28) == 0x08) {  // CBZ / CBNZ
        in.op = bit(hw, 11) ? Op::Cbnz : Op::Cbz;
        in.rn = byte(hw, 2, 0);
        in.imm = ((bit(hw, 9) ? 32u : 0u) | bits(hw, 7, 3)) * 2;
        return in;
    }
    if ((op & 0x78) == 0x10) {
        constexpr Op kOps[4] = {Op::Sxth, Op::Sxtb, Op::Uxth, Op::Uxtb};
        in.op = kOps[bits(hw, 7, 6)];
        in.rd = byte(hw, 2, 0);
        in.rm = byte(hw, 5, 3);
        in.rn = 15;
        in.shift_type = kRor;
        return in;
    }
    if ((op & 0x70) == 0x20 || (op & 0x70) == 0x60) {  // PUSH / POP
        const bool pop = (op & 0x40) != 0;
        in.op = pop ? Op::Ldm : Op::Stm;
        in.rn = 13;
        in.reglist = static_cast<uint16_t>(bits(hw, 7, 0) | (bit(hw, 8) ? (pop ? 0x8000u : 0x4000u) : 0u));
        in.flags |= flag::kW | (pop ? flag::kU : flag::kP);
        if (in.reglist == 0) {
            return undef16(hw);
        }
        return in;
    }
    if (op == 0x32) {
        in.op = Op::Setend;
        in.imm = bit(hw, 3) ? 1 : 0;
        return in;
    }
    if (op == 0x33) {
        in.op = Op::Cps;
        if (!bit(hw, 4)) {
            in.flags |= flag::kCpsIe;
        }
        in.imm = bits(hw, 2, 0);
        return in;
    }
    if ((op & 0x7E) == 0x50 || (op & 0x7E) == 0x52 || (op & 0x7E) == 0x56) {
        in.op = (op & 0x7E) == 0x50 ? Op::Rev : (op & 0x7E) == 0x52 ? Op::Rev16 : Op::Revsh;
        in.rd = byte(hw, 2, 0);
        in.rm = byte(hw, 5, 3);
        return in;
    }
    if ((op & 0x78) == 0x70) {
        in.op = Op::Bkpt;
        in.imm = bits(hw, 7, 0);
        return in;
    }
    if ((op & 0x78) == 0x78) {
        if (bits(hw, 3, 0) != 0) {
            in.op = Op::It;
            in.reglist = static_cast<uint16_t>(bits(hw, 7, 0));
            if (bits(hw, 7, 4) == 0xF) {
                return undef16(hw);
            }
            return in;
        }
        switch (bits(hw, 7, 4)) {
            case 1: in.op = Op::Yield; return in;
            case 2: in.op = Op::Wfe; return in;
            case 3: in.op = Op::Wfi; return in;
            case 4: in.op = Op::Sev; return in;
            default: in.op = Op::Nop; return in;
        }
    }
    return undef16(hw);
}

Insn decode16(uint32_t hw) {
    const uint32_t op = bits(hw, 15, 10);
    if ((op & 0x30) == 0x00) {
        return shift_add_sub_mov_cmp(hw);
    }
    if (op == 0x10) {
        return data_processing16(hw);
    }
    if (op == 0x11) {
        return special16(hw);
    }
    if ((op & 0x3E) == 0x12) {  // LDR (literal)
        Insn in = t16(hw, Op::Ldr);
        in.rd = byte(hw, 10, 8);
        in.rn = 15;
        in.imm = bits(hw, 7, 0) * 4;
        in.flags |= flag::kImm | flag::kP | flag::kU | flag::kAlignPc;
        return in;
    }
    if ((op & 0x3C) == 0x14 || (op & 0x38) == 0x18 || (op & 0x38) == 0x20) {
        return load_store16(hw);
    }
    if ((op & 0x3E) == 0x28) {  // ADR
        Insn in = t16(hw, Op::Add);
        in.rd = byte(hw, 10, 8);
        in.rn = 15;
        in.imm = bits(hw, 7, 0) * 4;
        in.flags |= flag::kImm | flag::kAlignPc;
        return in;
    }
    if ((op & 0x3E) == 0x2A) {  // ADD Rd, SP, #imm
        Insn in = t16(hw, Op::Add);
        in.rd = byte(hw, 10, 8);
        in.rn = 13;
        in.imm = bits(hw, 7, 0) * 4;
        in.flags |= flag::kImm;
        return in;
    }
    if ((op & 0x3C) == 0x2C) {
        return misc16(hw);
    }
    if ((op & 0x3E) == 0x30 || (op & 0x3E) == 0x32) {  // STM / LDM
        const bool load = (op & 0x02) != 0;
        Insn in = t16(hw, load ? Op::Ldm : Op::Stm);
        in.rn = byte(hw, 10, 8);
        in.reglist = static_cast<uint16_t>(bits(hw, 7, 0));
        in.flags |= flag::kU;
        if (!load || (in.reglist & (1u << in.rn)) == 0) {
            in.flags |= flag::kW;
        }
        if (in.reglist == 0) {
            return undef16(hw);
        }
        return in;
    }
    if ((op & 0x3C) == 0x34) {
        const uint32_t cond = bits(hw, 11, 8);
        if (cond == 0xE) {
            return undef16(hw);  // UDF
        }
        if (cond == 0xF) {
            Insn in = t16(hw, Op::Svc);
            in.imm = bits(hw, 7, 0);
            return in;
        }
        Insn in = t16(hw, Op::B);
        in.cond = byte(cond);
        in.imm = uint32_t(int32_t(bits(hw, 7, 0) << 24) >> 23);
        return in;
    }
    if ((op & 0x3E) == 0x38) {
        Insn in = t16(hw, Op::B);
        in.imm = uint32_t(int32_t(bits(hw, 10, 0) << 21) >> 20);
        return in;
    }
    return undef16(hw);
}

// ------------------------------------------------------------------------------------------------ 32-bit
// `w` holds the first halfword in its high half: hw1 bit n is w bit 16 + n.

// ThumbExpandImm_C (A6.3.2).
void set_thumb_imm(Insn& in, uint32_t imm12) {
    in.flags |= flag::kImm;
    if (bits(imm12, 11, 10) == 0) {
        const uint32_t b = bits(imm12, 7, 0);
        switch (bits(imm12, 9, 8)) {
            case 0: in.imm = b; break;
            case 1: in.imm = (b << 16) | b; break;
            case 2: in.imm = (b << 24) | (b << 8); break;
            default: in.imm = (b << 24) | (b << 16) | (b << 8) | b; break;
        }
        return;
    }
    in.imm = detail::ror32(0x80 | bits(imm12, 6, 0), bits(imm12, 11, 7));
    in.flags |= flag::kImmCarry;
}

uint32_t imm12_of(uint32_t w) {
    return (bit(w, 26) ? 0x800u : 0u) | (bits(w, 14, 12) << 8) | bits(w, 7, 0);
}

// Data processing (modified immediate) (A6.3.1).
Insn dp_modified_imm(uint32_t w) {
    const uint32_t op = bits(w, 24, 21);
    const bool s = bit(w, 20);
    Insn in = t32(w, Op::And);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 11, 8);
    if (s) {
        in.flags |= flag::kS;
    }
    set_thumb_imm(in, imm12_of(w));
    const bool rd_pc = in.rd == 15;
    const bool rn_pc = in.rn == 15;
    switch (op) {
        case 0x0: in.op = rd_pc && s ? Op::Tst : Op::And; break;
        case 0x1: in.op = Op::Bic; break;
        case 0x2: in.op = rn_pc ? Op::Mov : Op::Orr; break;
        case 0x3: in.op = rn_pc ? Op::Mvn : Op::Orn; break;
        case 0x4: in.op = rd_pc && s ? Op::Teq : Op::Eor; break;
        case 0x8: in.op = rd_pc && s ? Op::Cmn : Op::Add; break;
        case 0xA: in.op = Op::Adc; break;
        case 0xB: in.op = Op::Sbc; break;
        case 0xD: in.op = rd_pc && s ? Op::Cmp : Op::Sub; break;
        case 0xE: in.op = Op::Rsb; break;
        default: return undef32(w);
    }
    return in;
}

// Data processing (plain binary immediate) (A6.3.3).
Insn dp_plain_imm(uint32_t w) {
    const uint32_t op = bits(w, 24, 20);
    Insn in = t32(w, Op::Add);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 11, 8);
    const uint32_t imm12 = imm12_of(w);
    const uint32_t lsb = (bits(w, 14, 12) << 2) | bits(w, 7, 6);
    switch (op) {
        case 0x00:
        case 0x0A:
            in.op = op == 0 ? Op::Add : Op::Sub;
            in.imm = imm12;
            in.flags |= flag::kImm;
            if (in.rn == 15) {
                in.flags |= flag::kAlignPc;  // ADR
            }
            return in;
        case 0x04:
        case 0x0C:
            in.op = op == 0x04 ? Op::Movw : Op::Movt;
            in.imm = (bits(w, 19, 16) << 12) | imm12;
            return in;
        case 0x10:
        case 0x12:
        case 0x18:
        case 0x1A: {
            const bool sign = op == 0x10 || op == 0x12;
            const bool sh = bit(w, 21);
            if (sh && lsb == 0) {  // SSAT16 / USAT16
                in.op = sign ? Op::Ssat16 : Op::Usat16;
                in.rm = in.rn;
                in.imm2 = sign ? bits(w, 3, 0) + 1 : bits(w, 3, 0);
                return in;
            }
            in.op = sign ? Op::Ssat : Op::Usat;
            in.rm = in.rn;
            in.imm2 = sign ? bits(w, 4, 0) + 1 : bits(w, 4, 0);
            set_imm_shift(in, sh ? 2u : 0u, lsb);
            return in;
        }
        case 0x14:
        case 0x1C:
            in.op = op == 0x14 ? Op::Sbfx : Op::Ubfx;
            in.imm2 = lsb | ((bits(w, 4, 0) + 1) << 8);
            return in;
        case 0x16: {
            const uint32_t msb = bits(w, 4, 0);
            if (msb < lsb) {
                return undef32(w);
            }
            in.op = in.rn == 15 ? Op::Bfc : Op::Bfi;
            in.imm2 = lsb | ((msb - lsb + 1) << 8);
            return in;
        }
        default:
            return undef32(w);
    }
}

// Branches and miscellaneous control (A6.3.4).
Insn branches_misc(uint32_t w) {
    const uint32_t op = bits(w, 26, 20);
    const uint32_t op1 = bits(w, 14, 12);
    const uint32_t s = bit(w, 26) ? 1 : 0;
    const uint32_t j1 = bit(w, 13) ? 1 : 0;
    const uint32_t j2 = bit(w, 11) ? 1 : 0;
    if ((op1 & 0x5) == 0) {
        if ((op & 0x38) != 0x38) {  // B<c> T3
            Insn in = t32(w, Op::B);
            in.cond = byte(w, 25, 22);
            const uint32_t imm = (s << 20) | (j2 << 19) | (j1 << 18) | (bits(w, 21, 16) << 12) | (bits(w, 10, 0) << 1);
            in.imm = uint32_t(int32_t(imm << 11) >> 11);
            return in;
        }
        Insn in = t32(w, Op::Nop);
        switch (op) {
            case 0x38:
            case 0x39:
                in.op = Op::Msr;
                in.rn = byte(w, 19, 16);
                in.imm2 = bits(w, 11, 8);
                if (bit(w, 20)) {
                    in.flags |= flag::kSpsr;
                }
                if (bit(w, 5)) {
                    return undef32(w);  // banked: virtualisation
                }
                return in;
            case 0x3A: {
                const uint32_t h1 = bits(w, 10, 8);
                if (h1 != 0) {
                    in.op = Op::Cps;
                    const uint32_t imod = bits(w, 10, 9);
                    if (imod == 2) {
                        in.flags |= flag::kCpsIe;
                    }
                    if (imod & 2) {
                        in.imm = bits(w, 7, 5);
                    }
                    if (bit(w, 8)) {
                        in.flags |= flag::kCpsMode;
                        in.imm2 = bits(w, 4, 0);
                    }
                    return in;
                }
                switch (bits(w, 7, 0)) {
                    case 1: in.op = Op::Yield; return in;
                    case 2: in.op = Op::Wfe; return in;
                    case 3: in.op = Op::Wfi; return in;
                    case 4: in.op = Op::Sev; return in;
                    default: in.op = Op::Nop; return in;
                }
            }
            case 0x3B:
                switch (bits(w, 7, 4)) {
                    case 2: in.op = Op::Clrex; return in;
                    case 4: in.op = Op::Dsb; return in;
                    case 5: in.op = Op::Dmb; return in;
                    case 6: in.op = Op::Isb; return in;
                    default: return undef32(w);
                }
            case 0x3C:
                in.op = Op::Bx;  // BXJ
                in.rm = byte(w, 19, 16);
                return in;
            case 0x3D:
                // SUBS PC, LR, #imm8: an exception return.
                in.op = Op::Sub;
                in.rd = 15;
                in.rn = 14;
                in.imm = bits(w, 7, 0);
                in.flags |= flag::kImm | flag::kS | flag::kReturn;
                return in;
            case 0x3E:
            case 0x3F:
                in.op = Op::Mrs;
                in.rd = byte(w, 11, 8);
                if (bit(w, 20)) {
                    in.flags |= flag::kSpsr;
                }
                if (bit(w, 5)) {
                    return undef32(w);
                }
                return in;
            default:
                if (op == 0x7F && op1 == 0) {
                    in.op = Op::Smc;
                    in.imm = bits(w, 19, 16);
                    return in;
                }
                return undef32(w);
        }
    }
    if (op1 == 2 && op == 0x7F) {
        return undef32(w);  // UDF
    }
    const uint32_t i1 = (j1 ^ s) ^ 1;
    const uint32_t i2 = (j2 ^ s) ^ 1;
    const uint32_t imm = (s << 24) | (i1 << 23) | (i2 << 22) | (bits(w, 25, 16) << 12) | (bits(w, 10, 0) << 1);
    Insn in = t32(w, Op::B);
    in.imm = uint32_t(int32_t(imm << 7) >> 7);
    if ((op1 & 0x5) == 1) {
        in.op = Op::B;
    } else if ((op1 & 0x5) == 4) {
        if (bit(w, 0)) {
            return undef32(w);
        }
        in.op = Op::BlxImm;
    } else {
        in.op = Op::Bl;
    }
    return in;
}

// Load/store multiple, SRS, RFE (A6.3.5 in the manual's ordering: "load/store multiple").
Insn load_store_multiple(uint32_t w) {
    const uint32_t op = bits(w, 24, 23);
    const bool load = bit(w, 20);
    Insn in = t32(w, load ? Op::Ldm : Op::Stm);
    in.rn = byte(w, 19, 16);
    if (bit(w, 21)) {
        in.flags |= flag::kW;
    }
    if (op == 0 || op == 3) {
        if (!load) {
            in.op = Op::Srs;
            in.imm2 = bits(w, 4, 0);
        } else {
            in.op = Op::Rfe;
        }
        in.flags |= op == 3 ? flag::kU : flag::kP;  // IA: increment after; DB: decrement before
        return in;
    }
    in.reglist = static_cast<uint16_t>(bits(w, 15, 0));
    in.flags |= op == 1 ? flag::kU : flag::kP;
    if (in.reglist == 0 || (in.reglist & 0x2000) != 0) {
        return undef32(w);
    }
    return in;
}

// Load/store dual, load/store exclusive, table branch (A6.3.6).
Insn dual_exclusive_tb(uint32_t w) {
    const uint32_t op1 = bits(w, 24, 23);
    const uint32_t op2 = bits(w, 21, 20);
    const uint32_t op3 = bits(w, 7, 4);
    Insn in = t32(w, Op::Ldrd);
    in.rn = byte(w, 19, 16);
    if (op1 == 0 && op2 == 0) {
        in.op = Op::Strex;
        in.rd = byte(w, 11, 8);   // the status
        in.rm = byte(w, 15, 12);  // Rt
        in.imm = bits(w, 7, 0) * 4;
        return in;
    }
    if (op1 == 0 && op2 == 1) {
        in.op = Op::Ldrex;
        in.rd = byte(w, 15, 12);
        in.imm = bits(w, 7, 0) * 4;
        return in;
    }
    if ((op1 & 2) == 0 && (op2 & 2) == 0) {  // op1 01, op2 0x
        if (op2 == 0) {
            switch (op3) {
                case 4: in.op = Op::Strexb; break;
                case 5: in.op = Op::Strexh; break;
                case 7: in.op = Op::Strexd; in.ra = byte(w, 11, 8); break;
                default: return undef32(w);
            }
            in.rd = byte(w, 3, 0);
            in.rm = byte(w, 15, 12);
            return in;
        }
        switch (op3) {
            case 0:
            case 1:
                in.op = op3 == 0 ? Op::Tbb : Op::Tbh;
                in.rm = byte(w, 3, 0);
                return in;
            case 4: in.op = Op::Ldrexb; break;
            case 5: in.op = Op::Ldrexh; break;
            case 7: in.op = Op::Ldrexd; in.ra = byte(w, 11, 8); break;
            default: return undef32(w);
        }
        in.rd = byte(w, 15, 12);
        return in;
    }
    // LDRD / STRD (immediate, literal)
    in.op = bit(w, 20) ? Op::Ldrd : Op::Strd;
    in.rd = byte(w, 15, 12);
    in.ra = byte(w, 11, 8);
    in.imm = bits(w, 7, 0) * 4;
    in.flags |= flag::kImm;
    if (bit(w, 24)) {
        in.flags |= flag::kP;
    }
    if (bit(w, 23)) {
        in.flags |= flag::kU;
    }
    if (bit(w, 21) || !bit(w, 24)) {
        in.flags |= flag::kW;
    }
    if (in.rn == 15) {
        in.flags |= flag::kAlignPc;
    }
    return in;
}

// Data processing (shifted register) (A6.3.11).
Insn dp_shifted_reg(uint32_t w) {
    const uint32_t op = bits(w, 24, 21);
    const bool s = bit(w, 20);
    Insn in = t32(w, Op::And);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 11, 8);
    in.rm = byte(w, 3, 0);
    if (s) {
        in.flags |= flag::kS;
    }
    set_imm_shift(in, bits(w, 5, 4), (bits(w, 14, 12) << 2) | bits(w, 7, 6));
    const bool rd_pc = in.rd == 15;
    const bool rn_pc = in.rn == 15;
    switch (op) {
        case 0x0: in.op = rd_pc && s ? Op::Tst : Op::And; break;
        case 0x1: in.op = Op::Bic; break;
        case 0x2: in.op = rn_pc ? Op::Mov : Op::Orr; break;
        case 0x3: in.op = rn_pc ? Op::Mvn : Op::Orn; break;
        case 0x4: in.op = rd_pc && s ? Op::Teq : Op::Eor; break;
        case 0x6:
            if (s) {
                return undef32(w);
            }
            in.op = bit(w, 5) ? Op::Pkhtb : Op::Pkhbt;
            break;
        case 0x8: in.op = rd_pc && s ? Op::Cmn : Op::Add; break;
        case 0xA: in.op = Op::Adc; break;
        case 0xB: in.op = Op::Sbc; break;
        case 0xD: in.op = rd_pc && s ? Op::Cmp : Op::Sub; break;
        case 0xE: in.op = Op::Rsb; break;
        default: return undef32(w);
    }
    return in;
}

// Loads and stores of a single data item (A6.3.7-A6.3.10): byte, halfword and word, signed or not.
Insn load_store_single(uint32_t w) {
    const bool sign = bit(w, 24);
    const uint32_t size = bits(w, 22, 21);
    const bool load = bit(w, 20);
    if (size == 3 || (!load && sign)) {
        return undef32(w);
    }
    Op op = Op::Ldr;
    if (load) {
        op = size == 0 ? (sign ? Op::Ldrsb : Op::Ldrb) : size == 1 ? (sign ? Op::Ldrsh : Op::Ldrh) : Op::Ldr;
        if (size == 2 && sign) {
            return undef32(w);
        }
    } else {
        op = size == 0 ? Op::Strb : size == 1 ? Op::Strh : Op::Str;
    }
    Insn in = t32(w, op);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 15, 12);
    if (in.rn == 15) {
        if (!load) {
            return undef32(w);
        }
        in.flags |= flag::kImm | flag::kP | flag::kAlignPc;
        if (bit(w, 23)) {
            in.flags |= flag::kU;
        }
        in.imm = bits(w, 11, 0);
    } else if (bit(w, 23)) {
        in.flags |= flag::kImm | flag::kP | flag::kU;
        in.imm = bits(w, 11, 0);
    } else if (bit(w, 11)) {
        in.flags |= flag::kImm;
        in.imm = bits(w, 7, 0);
        const bool p = bit(w, 10);
        const bool u = bit(w, 9);
        const bool wb = bit(w, 8);
        if (p) {
            in.flags |= flag::kP;
        }
        if (u) {
            in.flags |= flag::kU;
        }
        if (wb) {
            in.flags |= flag::kW;
        }
        if (p && u && !wb) {
            in.flags |= flag::kUser;  // LDRT and friends
        } else if (!p && !wb) {
            return undef32(w);
        }
    } else if (bits(w, 10, 6) == 0) {
        in.flags |= flag::kP | flag::kU;
        in.rm = byte(w, 3, 0);
        in.shift_type = kLsl;
        in.shift_n = byte(w, 5, 4);
    } else {
        return undef32(w);
    }
    // A load of a byte or halfword to the PC is a memory hint (PLD/PLI): no effect.
    if (load && in.rd == 15 && size != 2) {
        in.op = Op::Pld;
    }
    return in;
}

// Data processing (register) (A6.3.12) and its subtables: parallel add/subtract (A6.3.13, A6.3.14) and the
// miscellaneous operations (A6.3.15).
Insn dp_register(uint32_t w) {
    const uint32_t op1 = bits(w, 23, 20);
    const uint32_t op2 = bits(w, 7, 4);
    Insn in = t32(w, Op::Mov);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 11, 8);
    in.rm = byte(w, 3, 0);
    if ((op1 & 0x8) == 0 && op2 == 0) {  // LSL/LSR/ASR/ROR (register)
        in.op = Op::Mov;
        in.rm = byte(w, 19, 16);
        in.ra = byte(w, 3, 0);
        in.shift_type = byte(w, 22, 21);
        in.flags |= flag::kRegShift;
        if (bit(w, 20)) {
            in.flags |= flag::kS;
        }
        return in;
    }
    if ((op1 & 0x8) == 0 && (op2 & 0x8) != 0) {  // extends
        constexpr Op kOps[6] = {Op::Sxth, Op::Uxth, Op::Sxtb16, Op::Uxtb16, Op::Sxtb, Op::Uxtb};
        if (op1 > 5) {
            return undef32(w);
        }
        in.op = kOps[op1];
        in.shift_type = kRor;
        in.shift_n = byte(8 * bits(w, 5, 4));
        return in;
    }
    if ((op1 & 0x8) != 0 && (op2 & 0x8) == 0) {  // parallel add/subtract
        uint32_t op = 0;
        switch (bits(w, 22, 20)) {
            case 1: op = 0; break;  // ADD16
            case 2: op = 1; break;  // ASX
            case 6: op = 2; break;  // SAX
            case 5: op = 3; break;  // SUB16
            case 0: op = 4; break;  // ADD8
            case 4: op = 5; break;  // SUB8
            default: return undef32(w);
        }
        const uint32_t kind = bits(w, 5, 4);
        if (kind == 3) {
            return undef32(w);
        }
        const uint32_t prefix = (bit(w, 6) ? 3u : 0u) + kind;
        in.op = Op::Parallel;
        in.sub = byte(prefix * 6 + op);
        return in;
    }
    if ((op1 & 0xC) == 0x8 && (op2 & 0xC) == 0x8) {  // miscellaneous
        const uint32_t a = bits(w, 21, 20);
        const uint32_t b = bits(w, 5, 4);
        switch ((a << 2) | b) {
            case 0x0: in.op = Op::Qadd; return in;
            case 0x1: in.op = Op::Qdadd; return in;
            case 0x2: in.op = Op::Qsub; return in;
            case 0x3: in.op = Op::Qdsub; return in;
            case 0x4: in.op = Op::Rev; return in;
            case 0x5: in.op = Op::Rev16; return in;
            case 0x6: in.op = Op::Rbit; return in;
            case 0x7: in.op = Op::Revsh; return in;
            case 0x8: in.op = Op::Sel; return in;
            case 0xC: in.op = Op::Clz; return in;
            default: return undef32(w);
        }
    }
    return undef32(w);
}

// Multiply, multiply accumulate and absolute difference (A6.3.16).
Insn multiply32(uint32_t w) {
    const uint32_t op1 = bits(w, 22, 20);
    const uint32_t op2 = bits(w, 5, 4);
    Insn in = t32(w, Op::Mul);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 11, 8);
    in.rm = byte(w, 3, 0);
    in.ra = byte(w, 15, 12);
    const bool acc = in.ra != 15;
    switch (op1) {
        case 0:
            if (op2 == 0) {
                in.op = acc ? Op::Mla : Op::Mul;
                return in;
            }
            if (op2 == 1) {
                in.op = Op::Mls;
                return in;
            }
            return undef32(w);
        case 1:
            in.op = acc ? Op::Smlaxy : Op::Smulxy;
            in.sub = byte((bit(w, 5) ? 1u : 0u) | (bit(w, 4) ? 2u : 0u));
            return in;
        case 2:
            if (op2 & 2) return undef32(w);
            in.op = acc ? Op::Smlad : Op::Smuad;
            in.sub = byte(op2 & 1);
            return in;
        case 3:
            if (op2 & 2) return undef32(w);
            in.op = acc ? Op::Smlawy : Op::Smulwy;
            in.sub = byte(bit(w, 4) ? 2u : 0u);
            return in;
        case 4:
            if (op2 & 2) return undef32(w);
            in.op = acc ? Op::Smlsd : Op::Smusd;
            in.sub = byte(op2 & 1);
            return in;
        case 5:
            if (op2 & 2) return undef32(w);
            in.op = acc ? Op::Smmla : Op::Smmul;
            in.sub = byte(op2 & 1);
            return in;
        case 6:
            if (op2 & 2) return undef32(w);
            in.op = Op::Smmls;
            in.sub = byte(op2 & 1);
            return in;
        default:
            if (op2 != 0) return undef32(w);
            in.op = acc ? Op::Usada8 : Op::Usad8;
            return in;
    }
}

// Long multiply, long multiply accumulate, and divide (A6.3.17). The A9 has no divide.
Insn long_multiply(uint32_t w) {
    const uint32_t op1 = bits(w, 22, 20);
    const uint32_t op2 = bits(w, 7, 4);
    Insn in = t32(w, Op::Smull);
    in.rn = byte(w, 19, 16);
    in.ra = byte(w, 15, 12);  // RdLo
    in.rd = byte(w, 11, 8);   // RdHi
    in.rm = byte(w, 3, 0);
    switch (op1) {
        case 0: if (op2 != 0) return undef32(w); in.op = Op::Smull; return in;
        case 2: if (op2 != 0) return undef32(w); in.op = Op::Umull; return in;
        case 4:
            if (op2 == 0) {
                in.op = Op::Smlal;
                return in;
            }
            if ((op2 & 0xC) == 0x8) {
                in.op = Op::Smlalxy;
                in.sub = byte((bit(w, 5) ? 1u : 0u) | (bit(w, 4) ? 2u : 0u));
                return in;
            }
            if ((op2 & 0xE) == 0xC) {
                in.op = Op::Smlald;
                in.sub = byte(op2 & 1);
                return in;
            }
            return undef32(w);
        case 5:
            if ((op2 & 0xE) == 0xC) {
                in.op = Op::Smlsld;
                in.sub = byte(op2 & 1);
                return in;
            }
            return undef32(w);
        case 6:
            if (op2 == 0) {
                in.op = Op::Umlal;
                return in;
            }
            if (op2 == 6) {
                in.op = Op::Umaal;
                return in;
            }
            return undef32(w);
        default:
            return undef32(w);  // SDIV/UDIV and the unallocated
    }
}

Insn decode32(uint32_t w) {
    const uint32_t op1 = bits(w, 28, 27);
    const uint32_t op2 = bits(w, 26, 20);
    const bool op = bit(w, 15);
    // The coprocessor, VFP and Advanced SIMD space: 111x 11xx (op1 = 01 or 11, op2 1xxxxxx).
    if ((op1 == 1 || op1 == 3) && (op2 & 0x40) != 0) {
        if (bits(w, 27, 24) == 0xF) {  // 111U 1111: Advanced SIMD data processing
            const uint32_t u = bit(w, 28) ? 1u : 0u;
            Insn in = detail::decode_neon_dp(0xF2000000u | (u << 24) | (w & 0x00FFFFFF));
            in.word = w;
            in.flags |= flag::kThumb;
            in.cond = 0xE;
            return in;
        }
        if (bit(w, 28)) {
            return undef32(w);  // the "2" coprocessor forms
        }
        Insn in = detail::decode_coproc(w, true);
        in.cond = 0xE;
        in.length = 4;
        return in;
    }
    if (op1 == 1) {
        if ((op2 & 0x64) == 0x00) {
            return load_store_multiple(w);
        }
        if ((op2 & 0x64) == 0x04) {
            return dual_exclusive_tb(w);
        }
        if ((op2 & 0x60) == 0x20) {
            return dp_shifted_reg(w);
        }
        return undef32(w);
    }
    if (op1 == 2) {
        if (op) {
            return branches_misc(w);
        }
        return (op2 & 0x20) == 0 ? dp_modified_imm(w) : dp_plain_imm(w);
    }
    // op1 == 3
    if ((op2 & 0x71) == 0x10) {  // 001xxx0: Advanced SIMD element or structure load/store
        Insn in = detail::decode_neon_ldst(0xF4000000u | (w & 0x00FFFFFF));
        in.word = w;
        in.flags |= flag::kThumb;
        return in;
    }
    if ((op2 & 0x60) == 0x00) {
        return load_store_single(w);
    }
    if ((op2 & 0x70) == 0x20) {
        return dp_register(w);
    }
    if ((op2 & 0x78) == 0x30) {
        return multiply32(w);
    }
    if ((op2 & 0x78) == 0x38) {
        return long_multiply(w);
    }
    return undef32(w);
}

}  // namespace

Insn decode_thumb(uint16_t first, uint16_t second) {
    if (!thumb_is_32bit(first)) {
        return decode16(first);
    }
    return decode32((uint32_t(first) << 16) | second);
}

}  // namespace sim::armv7
