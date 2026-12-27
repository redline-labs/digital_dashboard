// The A32 decoder, following the ARMv7-A Architecture Reference Manual's decode tables (A5.1-A5.7) top down.
#include "decode_common.h"

namespace sim::armv7 {

using detail::bit;
using detail::bits;
using detail::byte;
using detail::set_arm_imm;
using detail::set_imm_shift;

namespace detail {

Insn undefined(uint32_t word) {
    Insn in;
    in.op = Op::Undefined;
    in.word = word;
    return in;
}

}  // namespace detail

namespace {

constexpr Op kDataProcessing[16] = {Op::And, Op::Eor, Op::Sub, Op::Rsb, Op::Add, Op::Adc, Op::Sbc, Op::Rsc,
                                    Op::Tst, Op::Teq, Op::Cmp, Op::Cmn, Op::Orr, Op::Mov, Op::Bic, Op::Mvn};

Insn base(uint32_t w) {
    Insn in;
    in.word = w;
    in.cond = byte(w, 31, 28);
    in.length = 4;
    return in;
}

// Data processing, register / register-shifted register / immediate (A5.2.1-A5.2.3).
Insn data_processing(uint32_t w) {
    Insn in = base(w);
    in.op = kDataProcessing[bits(w, 24, 21)];
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 15, 12);
    if (bit(w, 20)) {
        in.flags |= flag::kS;
    }
    if (bit(w, 25)) {
        set_arm_imm(in, bits(w, 11, 0));
    } else if (bit(w, 4)) {
        in.rm = byte(w, 3, 0);
        in.ra = byte(w, 11, 8);
        in.shift_type = byte(w, 6, 5);
        in.flags |= flag::kRegShift;
    } else {
        in.rm = byte(w, 3, 0);
        set_imm_shift(in, bits(w, 6, 5), bits(w, 11, 7));
    }
    return in;
}

// Miscellaneous instructions (A5.2.12).
Insn misc(uint32_t w) {
    Insn in = base(w);
    const uint32_t op2 = bits(w, 6, 4);
    const uint32_t op = bits(w, 22, 21);
    switch (op2) {
        case 0:
            if (bit(w, 9)) {
                return detail::undefined(w);  // banked MRS/MSR: the virtualisation extensions
            }
            if ((op & 1) == 0) {
                in.op = Op::Mrs;
                in.rd = byte(w, 15, 12);
                if (bit(w, 22)) {
                    in.flags |= flag::kSpsr;
                }
                return in;
            }
            in.op = Op::Msr;
            in.rn = byte(w, 3, 0);
            in.imm2 = bits(w, 19, 16);  // the mask: c x s f
            if (bit(w, 22)) {
                in.flags |= flag::kSpsr;
            }
            return in;
        case 1:
            if (op == 1) {
                in.op = Op::Bx;
                in.rm = byte(w, 3, 0);
                return in;
            }
            if (op == 3) {
                in.op = Op::Clz;
                in.rd = byte(w, 15, 12);
                in.rm = byte(w, 3, 0);
                return in;
            }
            return detail::undefined(w);
        case 2:
            if (op == 1) {  // BXJ: no Jazelle, so it is BX
                in.op = Op::Bx;
                in.rm = byte(w, 3, 0);
                return in;
            }
            return detail::undefined(w);
        case 3:
            if (op == 1) {
                in.op = Op::BlxReg;
                in.rm = byte(w, 3, 0);
                return in;
            }
            return detail::undefined(w);
        case 5: {
            constexpr Op kSat[4] = {Op::Qadd, Op::Qsub, Op::Qdadd, Op::Qdsub};
            in.op = kSat[op];
            in.rn = byte(w, 19, 16);
            in.rd = byte(w, 15, 12);
            in.rm = byte(w, 3, 0);
            return in;
        }
        case 7:
            if (op == 1) {
                in.op = Op::Bkpt;
                in.imm = (bits(w, 19, 8) << 4) | bits(w, 3, 0);
                return in;
            }
            if (op == 3) {
                in.op = Op::Smc;
                in.imm = bits(w, 3, 0);
                return in;
            }
            return detail::undefined(w);  // HVC
        default:
            return detail::undefined(w);  // ERET and the unallocated
    }
}

// Halfword multiply and multiply accumulate (A5.2.7).
Insn halfword_multiply(uint32_t w) {
    Insn in = base(w);
    in.rd = byte(w, 19, 16);
    in.ra = byte(w, 15, 12);
    in.rm = byte(w, 11, 8);
    in.rn = byte(w, 3, 0);
    in.sub = byte((bit(w, 5) ? 1u : 0u) | (bit(w, 6) ? 2u : 0u));
    switch (bits(w, 22, 21)) {
        case 0:
            in.op = Op::Smlaxy;
            break;
        case 1:
            in.op = bit(w, 5) ? Op::Smulwy : Op::Smlawy;
            in.sub = byte(bit(w, 6) ? 2u : 0u);
            break;
        case 2:
            in.op = Op::Smlalxy;  // RdHi = rd, RdLo = ra
            break;
        default:
            in.op = Op::Smulxy;
            break;
    }
    return in;
}

// Multiply and multiply accumulate (A5.2.5).
Insn multiply(uint32_t w) {
    Insn in = base(w);
    in.rd = byte(w, 19, 16);
    in.ra = byte(w, 15, 12);
    in.rm = byte(w, 11, 8);
    in.rn = byte(w, 3, 0);
    if (bit(w, 20)) {
        in.flags |= flag::kS;
    }
    switch (bits(w, 23, 21)) {
        case 0: in.op = Op::Mul; break;
        case 1: in.op = Op::Mla; break;
        case 2:
            if (bit(w, 20)) {
                return detail::undefined(w);
            }
            in.op = Op::Umaal;
            break;
        case 3:
            if (bit(w, 20)) {
                return detail::undefined(w);
            }
            in.op = Op::Mls;
            break;
        case 4: in.op = Op::Umull; break;
        case 5: in.op = Op::Umlal; break;
        case 6: in.op = Op::Smull; break;
        default: in.op = Op::Smlal; break;
    }
    return in;
}

// Synchronization primitives (A5.2.10).
Insn synchronization(uint32_t w) {
    Insn in = base(w);
    in.rn = byte(w, 19, 16);
    const uint32_t op = bits(w, 23, 20);
    if ((op & 0xB) == 0) {
        in.op = bit(w, 22) ? Op::Swpb : Op::Swp;
        in.rd = byte(w, 15, 12);
        in.rm = byte(w, 3, 0);
        return in;
    }
    constexpr Op kOps[8] = {Op::Strex, Op::Ldrex, Op::Strexd, Op::Ldrexd,
                            Op::Strexb, Op::Ldrexb, Op::Strexh, Op::Ldrexh};
    if ((op & 0x8) == 0) {
        return detail::undefined(w);
    }
    in.op = kOps[op & 7];
    in.rd = byte(w, 15, 12);  // loads: Rt; stores: Rd, the status
    if ((op & 1) == 0) {
        in.rm = byte(w, 3, 0);  // stores: Rt
    }
    // The doubleword forms take Rt and Rt+1 (ra), as Thumb names explicitly.
    if (in.op == Op::Ldrexd || in.op == Op::Strexd) {
        const uint8_t first = in.op == Op::Ldrexd ? in.rd : in.rm;
        if ((first & 1) != 0) {
            return detail::undefined(w);  // UNPREDICTABLE, and after r15 there is no other
        }
        in.ra = byte(first + 1u);
    }
    return in;
}

// Extra load/store instructions, including the unprivileged ones (A5.2.8, A5.2.9).
Insn extra_load_store(uint32_t w) {
    Insn in = base(w);
    const bool load = bit(w, 20);
    const bool pre = bit(w, 24);
    const bool wb = bit(w, 21);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 15, 12);
    if (pre) {
        in.flags |= flag::kP;
    }
    if (bit(w, 23)) {
        in.flags |= flag::kU;
    }
    if (wb || !pre) {
        in.flags |= flag::kW;
    }
    if (bit(w, 22)) {
        in.flags |= flag::kImm;
        in.imm = (bits(w, 11, 8) << 4) | bits(w, 3, 0);
    } else {
        in.rm = byte(w, 3, 0);
    }
    switch (bits(w, 6, 5)) {
        case 1:
            in.op = load ? Op::Ldrh : Op::Strh;
            break;
        case 2:
            in.op = load ? Op::Ldrsb : Op::Ldrd;
            break;
        default:
            in.op = load ? Op::Ldrsh : Op::Strd;
            break;
    }
    if (!pre && wb) {  // the T forms: a post-indexed access with the User mode's permissions
        if (in.op == Op::Ldrd || in.op == Op::Strd) {
            return detail::undefined(w);
        }
        in.flags |= flag::kUser;
    }
    if (in.op == Op::Ldrd || in.op == Op::Strd) {
        if ((in.rd & 1) != 0) {
            return detail::undefined(w);
        }
        in.ra = byte(in.rd + 1u);
    }
    return in;
}

// Load/store word and unsigned byte (A5.3).
Insn load_store_word(uint32_t w) {
    Insn in = base(w);
    const bool load = bit(w, 20);
    const bool byte_access = bit(w, 22);
    const bool pre = bit(w, 24);
    const bool wb = bit(w, 21);
    in.op = load ? (byte_access ? Op::Ldrb : Op::Ldr) : (byte_access ? Op::Strb : Op::Str);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 15, 12);
    if (pre) {
        in.flags |= flag::kP;
    }
    if (bit(w, 23)) {
        in.flags |= flag::kU;
    }
    if (wb || !pre) {
        in.flags |= flag::kW;
    }
    if (!pre && wb) {
        in.flags |= flag::kUser;
    }
    if (!bit(w, 25)) {
        in.flags |= flag::kImm;
        in.imm = bits(w, 11, 0);
    } else {
        in.rm = byte(w, 3, 0);
        set_imm_shift(in, bits(w, 6, 5), bits(w, 11, 7));
    }
    return in;
}

// Parallel addition and subtraction, signed and unsigned (A5.4.1, A5.4.2).
Insn parallel(uint32_t w) {
    Insn in = base(w);
    const uint32_t op1 = bits(w, 21, 20);
    uint32_t op = 0;
    switch (bits(w, 7, 5)) {
        case 0: op = 0; break;
        case 1: op = 1; break;
        case 2: op = 2; break;
        case 3: op = 3; break;
        case 4: op = 4; break;
        case 7: op = 5; break;
        default: return detail::undefined(w);
    }
    if (op1 == 0) {
        return detail::undefined(w);
    }
    const uint32_t prefix = (bit(w, 22) ? 3u : 0u) + (op1 - 1);
    in.op = Op::Parallel;
    in.sub = byte(prefix * 6 + op);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 15, 12);
    in.rm = byte(w, 3, 0);
    return in;
}

// Packing, unpacking, saturation and reversal (A5.4.3).
Insn packing(uint32_t w) {
    Insn in = base(w);
    const uint32_t op1 = bits(w, 22, 20);
    const uint32_t op2 = bits(w, 7, 5);
    in.rn = byte(w, 19, 16);
    in.rd = byte(w, 15, 12);
    in.rm = byte(w, 3, 0);
    auto extend = [&](Op op) {
        in.op = op;
        in.shift_type = kRor;
        in.shift_n = byte(8 * bits(w, 11, 10));
        return in;
    };
    if (op1 == 0 && (op2 & 1) == 0) {
        in.op = bit(w, 6) ? Op::Pkhtb : Op::Pkhbt;
        set_imm_shift(in, bit(w, 6) ? 2u : 0u, bits(w, 11, 7));
        return in;
    }
    if ((op1 & 6) == 2 && (op2 & 1) == 0) {
        in.op = Op::Ssat;
        in.imm2 = bits(w, 20, 16) + 1;
        set_imm_shift(in, bit(w, 6) ? 2u : 0u, bits(w, 11, 7));
        return in;
    }
    if ((op1 & 6) == 6 && (op2 & 1) == 0) {
        in.op = Op::Usat;
        in.imm2 = bits(w, 20, 16);
        set_imm_shift(in, bit(w, 6) ? 2u : 0u, bits(w, 11, 7));
        return in;
    }
    switch ((op1 << 3) | op2) {
        case (0 << 3) | 3: return extend(Op::Sxtb16);
        case (0 << 3) | 5:
            in.op = Op::Sel;
            return in;
        case (2 << 3) | 1:
            in.op = Op::Ssat16;
            in.imm2 = bits(w, 19, 16) + 1;
            return in;
        case (2 << 3) | 3: return extend(Op::Sxtb);
        case (3 << 3) | 1:
            in.op = Op::Rev;
            return in;
        case (3 << 3) | 3: return extend(Op::Sxth);
        case (3 << 3) | 5:
            in.op = Op::Rev16;
            return in;
        case (4 << 3) | 3: return extend(Op::Uxtb16);
        case (6 << 3) | 1:
            in.op = Op::Usat16;
            in.imm2 = bits(w, 19, 16);
            return in;
        case (6 << 3) | 3: return extend(Op::Uxtb);
        case (7 << 3) | 1:
            in.op = Op::Rbit;
            return in;
        case (7 << 3) | 3: return extend(Op::Uxth);
        case (7 << 3) | 5:
            in.op = Op::Revsh;
            return in;
        default:
            return detail::undefined(w);
    }
}

// Signed multiplies (A5.4.4). The A9 has no SDIV/UDIV.
Insn signed_multiply(uint32_t w) {
    Insn in = base(w);
    const uint32_t op1 = bits(w, 22, 20);
    const uint32_t op2 = bits(w, 7, 5);
    in.rd = byte(w, 19, 16);
    in.ra = byte(w, 15, 12);
    in.rm = byte(w, 11, 8);
    in.rn = byte(w, 3, 0);
    in.sub = byte(bit(w, 5) ? 1u : 0u);
    const bool acc = in.ra != 15;
    switch (op1) {
        case 0:
            if ((op2 & 6) == 0) {
                in.op = acc ? Op::Smlad : Op::Smuad;
                return in;
            }
            if ((op2 & 6) == 2) {
                in.op = acc ? Op::Smlsd : Op::Smusd;
                return in;
            }
            return detail::undefined(w);
        case 4:
            if ((op2 & 6) == 0) {
                in.op = Op::Smlald;  // RdHi = rd, RdLo = ra
                return in;
            }
            if ((op2 & 6) == 2) {
                in.op = Op::Smlsld;
                return in;
            }
            return detail::undefined(w);
        case 5:
            if ((op2 & 6) == 0) {
                in.op = acc ? Op::Smmla : Op::Smmul;
                return in;
            }
            if ((op2 & 6) == 6) {
                in.op = Op::Smmls;
                return in;
            }
            return detail::undefined(w);
        default:
            return detail::undefined(w);
    }
}

// Media instructions (A5.4).
Insn media(uint32_t w) {
    const uint32_t op1 = bits(w, 24, 20);
    const uint32_t op2 = bits(w, 7, 5);
    if ((op1 & 0x18) == 0) {
        return parallel(w);
    }
    if ((op1 & 0x18) == 0x08) {
        return packing(w);
    }
    if ((op1 & 0x18) == 0x10) {
        return signed_multiply(w);
    }
    Insn in = base(w);
    if (op1 == 0x18 && op2 == 0) {
        in.op = bits(w, 15, 12) == 15 ? Op::Usad8 : Op::Usada8;
        in.rd = byte(w, 19, 16);
        in.ra = byte(w, 15, 12);
        in.rm = byte(w, 11, 8);
        in.rn = byte(w, 3, 0);
        return in;
    }
    if ((op1 & 0x1E) == 0x1A && (op2 & 3) == 2) {
        in.op = Op::Sbfx;
        in.rd = byte(w, 15, 12);
        in.rn = byte(w, 3, 0);
        in.imm2 = bits(w, 11, 7) | ((bits(w, 20, 16) + 1) << 8);
        return in;
    }
    if ((op1 & 0x1E) == 0x1C && (op2 & 3) == 0) {
        const uint32_t lsb = bits(w, 11, 7);
        const uint32_t msb = bits(w, 20, 16);
        if (msb < lsb) {
            return detail::undefined(w);
        }
        in.op = bits(w, 3, 0) == 15 ? Op::Bfc : Op::Bfi;
        in.rd = byte(w, 15, 12);
        in.rn = byte(w, 3, 0);
        in.imm2 = lsb | ((msb - lsb + 1) << 8);
        return in;
    }
    if ((op1 & 0x1E) == 0x1E && (op2 & 3) == 2) {
        in.op = Op::Ubfx;
        in.rd = byte(w, 15, 12);
        in.rn = byte(w, 3, 0);
        in.imm2 = bits(w, 11, 7) | ((bits(w, 20, 16) + 1) << 8);
        return in;
    }
    return detail::undefined(w);  // UDF and the unallocated
}

// MSR (immediate) and the hints (A5.2.11).
Insn msr_and_hints(uint32_t w) {
    Insn in = base(w);
    const uint32_t mask = bits(w, 19, 16);
    if (!bit(w, 22) && mask == 0) {
        switch (bits(w, 7, 0)) {
            case 0: in.op = Op::Nop; return in;
            case 1: in.op = Op::Yield; return in;
            case 2: in.op = Op::Wfe; return in;
            case 3: in.op = Op::Wfi; return in;
            case 4: in.op = Op::Sev; return in;
            default:
                in.op = Op::Nop;  // DBG and the unallocated hints execute as NOP
                return in;
        }
    }
    in.op = Op::Msr;
    set_arm_imm(in, bits(w, 11, 0));
    in.imm2 = mask;
    in.flags &= ~flag::kImmCarry;
    if (bit(w, 22)) {
        in.flags |= flag::kSpsr;
    }
    return in;
}

// Data-processing and miscellaneous instructions (A5.2).
Insn data_processing_and_misc(uint32_t w) {
    const uint32_t op1 = bits(w, 24, 20);
    const uint32_t op2 = bits(w, 7, 4);
    if (!bit(w, 25)) {
        // 10xx0 is the miscellaneous and halfword-multiply space only for op2 0xxx and 1xx0; with op2 1xx1 it is
        // the extra loads and stores below like every other op1 (STRD [rn, #-imm] lands here).
        if ((op1 & 0x19) == 0x10 && (op2 & 0x8) == 0) {
            return misc(w);
        }
        if ((op1 & 0x19) == 0x10 && (op2 & 0x9) == 0x8) {
            return halfword_multiply(w);
        }
        if (op2 == 0x9) {
            return (op1 & 0x10) == 0 ? multiply(w) : synchronization(w);
        }
        if (op2 == 0xB || (op2 & 0xD) == 0xD) {
            return extra_load_store(w);
        }
        if ((op2 & 1) == 0 || (op2 & 0x9) == 1) {
            return data_processing(w);
        }
        return detail::undefined(w);
    }
    if ((op1 & 0x19) != 0x10) {
        return data_processing(w);
    }
    Insn in = base(w);
    if (op1 == 0x10 || op1 == 0x14) {
        in.op = op1 == 0x10 ? Op::Movw : Op::Movt;
        in.rd = byte(w, 15, 12);
        in.imm = (bits(w, 19, 16) << 12) | bits(w, 11, 0);
        return in;
    }
    return msr_and_hints(w);
}

// Branch, branch with link, and block data transfer (A5.5).
Insn branch_and_block(uint32_t w) {
    Insn in = base(w);
    if (bit(w, 25)) {
        in.op = bit(w, 24) ? Op::Bl : Op::B;
        // imm24:'00', sign-extended: from the PC read value (the instruction + 8).
        in.imm = uint32_t(int32_t(bits(w, 23, 0) << 8) >> 6);
        return in;
    }
    in.op = bit(w, 20) ? Op::Ldm : Op::Stm;
    in.rn = byte(w, 19, 16);
    in.reglist = static_cast<uint16_t>(bits(w, 15, 0));
    if (bit(w, 24)) {
        in.flags |= flag::kP;
    }
    if (bit(w, 23)) {
        in.flags |= flag::kU;
    }
    if (bit(w, 21)) {
        in.flags |= flag::kW;
    }
    if (bit(w, 22)) {
        if (in.op == Op::Ldm && bit(w, 15)) {
            in.flags |= flag::kReturn;  // LDM (exception return): CPSR = SPSR
        } else {
            in.flags |= flag::kUser;    // the User mode's registers
        }
    }
    if (in.reglist == 0) {
        return detail::undefined(w);
    }
    return in;
}

// Memory hints, Advanced SIMD, and the other unconditional instructions (A5.7, A5.7.1).
Insn unconditional(uint32_t w) {
    Insn in = base(w);
    in.cond = 0xE;
    const uint32_t op1 = bits(w, 27, 20);
    if ((op1 & 0x80) == 0) {
        const uint32_t o = bits(w, 26, 20);
        if (o == 0x10) {
            if (bit(w, 16)) {
                if (bits(w, 7, 4) == 0) {
                    in.op = Op::Setend;
                    in.imm = bit(w, 9) ? 1 : 0;
                    return in;
                }
                return detail::undefined(w);
            }
            in.op = Op::Cps;
            const uint32_t imod = bits(w, 19, 18);
            if (imod == 2) {
                in.flags |= flag::kCpsIe;
            }
            if (imod & 2) {
                in.imm = bits(w, 8, 6);  // A I F
            }
            if (bit(w, 17)) {
                in.flags |= flag::kCpsMode;
                in.imm2 = bits(w, 4, 0);
            }
            return in;
        }
        if ((o & 0x60) == 0x20) {
            return detail::decode_neon_dp(w);
        }
        if ((o & 0x71) == 0x40) {
            return detail::decode_neon_ldst(w);
        }
        if (o == 0x57) {
            switch (bits(w, 7, 4)) {
                case 1: in.op = Op::Clrex; return in;
                case 4: in.op = Op::Dsb; return in;
                case 5: in.op = Op::Dmb; return in;
                case 6: in.op = Op::Isb; return in;
                default: return detail::undefined(w);
            }
        }
        // PLD, PLDW and PLI in their immediate, literal and register forms: hints, no effect on state.
        if ((o & 0x77) == 0x45 || (o & 0x77) == 0x55 || (o & 0x77) == 0x51) {
            in.op = (o & 0x77) == 0x45 ? Op::Pli : Op::Pld;
            return in;
        }
        if (((o & 0x77) == 0x65 || (o & 0x77) == 0x75 || (o & 0x77) == 0x71) && !bit(w, 4)) {
            in.op = (o & 0x77) == 0x65 ? Op::Pli : Op::Pld;
            return in;
        }
        if ((o & 0x77) == 0x41 || ((o & 0x77) == 0x61 && !bit(w, 4))) {
            in.op = Op::Nop;  // unallocated memory hints execute as NOP
            return in;
        }
        return detail::undefined(w);
    }
    if ((op1 & 0xE5) == 0x84) {
        in.op = Op::Srs;
        in.imm2 = bits(w, 4, 0);
        if (bit(w, 24)) {
            in.flags |= flag::kP;
        }
        if (bit(w, 23)) {
            in.flags |= flag::kU;
        }
        if (bit(w, 21)) {
            in.flags |= flag::kW;
        }
        return in;
    }
    if ((op1 & 0xE5) == 0x81) {
        in.op = Op::Rfe;
        in.rn = byte(w, 19, 16);
        if (bit(w, 24)) {
            in.flags |= flag::kP;
        }
        if (bit(w, 23)) {
            in.flags |= flag::kU;
        }
        if (bit(w, 21)) {
            in.flags |= flag::kW;
        }
        return in;
    }
    if ((op1 & 0xE0) == 0xA0) {
        in.op = Op::BlxImm;
        in.imm = uint32_t(int32_t(bits(w, 23, 0) << 8) >> 6) | (bit(w, 24) ? 2u : 0u);
        return in;
    }
    return detail::undefined(w);  // the "2" coprocessor forms: nothing on the A9 answers them
}

}  // namespace

namespace {

Insn decode_conditional(uint32_t w) {
    switch (bits(w, 27, 25)) {
        case 0:
        case 1:
            return data_processing_and_misc(w);
        case 2:
            return load_store_word(w);
        case 3:
            return bit(w, 4) ? media(w) : load_store_word(w);
        case 4:
        case 5:
            return branch_and_block(w);
        default:
            return detail::decode_coproc(w, false);
    }
}

}  // namespace

Insn decode_arm(uint32_t w) {
    if (bits(w, 31, 28) == 0xF) {
        return unconditional(w);
    }
    Insn in = decode_conditional(w);
    // An UNDEFINED encoding keeps its condition: whether one whose condition fails traps is the implementation's
    // choice, and this one (as QEMU does) lets it pass as a NOP.
    in.cond = byte(w, 31, 28);
    return in;
}

}  // namespace sim::armv7
