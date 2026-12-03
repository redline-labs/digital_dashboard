// The coprocessor space (A5.6): CP14/CP15 register transfers, and for coprocessors 10 and 11 the VFP -- its data
// processing (A7.5), its loads and stores (A7.6) and its register transfers (A7.8). ARM and Thumb encode all of it
// identically in bits 27:0.
#include "decode_common.h"

namespace sim::armv7::detail {

namespace {

Insn start(uint32_t w, bool thumb) {
    Insn in;
    in.word = w;
    in.length = 4;
    if (thumb) {
        in.flags |= flag::kThumb;
    }
    return in;
}

// Vd:D / D:Vd and friends: the register numbers of single (5-bit Vx:X) or double (X:Vx) precision.
uint8_t vreg(uint32_t w, bool dbl, unsigned hi, unsigned lo, unsigned extra) {
    const uint32_t v = bits(w, hi, lo);
    const uint32_t x = bit(w, extra) ? 1u : 0u;
    return byte(dbl ? (x << 4) | v : (v << 1) | x);
}
uint8_t vd(uint32_t w, bool dbl) {
    return vreg(w, dbl, 15, 12, 22);
}
uint8_t vn(uint32_t w, bool dbl) {
    return vreg(w, dbl, 19, 16, 7);
}
uint8_t vm(uint32_t w, bool dbl) {
    return vreg(w, dbl, 3, 0, 5);
}

// VFPExpandImm: the 8-bit VMOV immediate as the single or double precision bit pattern (imm2 low word; a double's
// high word in imm).
void vfp_expand_imm(Insn& in, uint32_t imm8, bool dbl) {
    const uint32_t sign = (imm8 >> 7) & 1;
    const uint32_t b6 = (imm8 >> 6) & 1;
    const uint32_t low6 = imm8 & 0x3F;
    if (dbl) {
        // sign : NOT(b6) : Replicate(b6, 8) : imm8<5:0> : Zeros(48)
        const uint32_t hi = (sign << 31) | ((b6 ^ 1u) << 30) | ((b6 ? 0xFFu : 0u) << 22) | (low6 << 16);
        in.imm = hi;
        in.imm2 = 0;
    } else {
        // sign : NOT(b6) : Replicate(b6, 5) : imm8<5:0> : Zeros(19)
        in.imm2 = (sign << 31) | ((b6 ^ 1u) << 30) | ((b6 ? 0x1Fu : 0u) << 25) | (low6 << 19);
        in.imm = 0;
    }
}

// VFP data-processing instructions (A7.5).
Insn vfp_data_processing(uint32_t w, bool thumb) {
    Insn in = start(w, thumb);
    const bool dbl = bit(w, 8);
    if (dbl) {
        in.flags |= flag::kDouble;
    }
    const uint32_t opc1 = bits(w, 23, 20) & 0xB;
    const uint32_t opc2 = bits(w, 19, 16);
    const uint32_t opc3 = bits(w, 7, 6);
    in.rd = vd(w, dbl);
    in.rn = vn(w, dbl);
    in.rm = vm(w, dbl);
    switch (opc1) {
        case 0x0:
            in.op = bit(w, 6) ? Op::VMls : Op::VMla;
            return in;
        case 0x1:
            in.op = bit(w, 6) ? Op::VNmla : Op::VNmls;
            return in;
        case 0x2:
            in.op = bit(w, 6) ? Op::VNmul : Op::VMul;
            return in;
        case 0x3:
            in.op = bit(w, 6) ? Op::VSub : Op::VAdd;
            return in;
        case 0x8:
            if (bit(w, 6)) {
                return undefined(w);
            }
            in.op = Op::VDiv;
            return in;
        case 0xB:
            break;
        default:
            return undefined(w);  // VFNMA/VFNMS/VFMA/VFMS: VFPv4, which the A9 does not have
    }
    if ((opc3 & 1) == 0) {
        in.op = Op::VMovImm;
        vfp_expand_imm(in, (bits(w, 19, 16) << 4) | bits(w, 3, 0), dbl);
        return in;
    }
    switch (opc2) {
        case 0x0:
            in.op = opc3 == 1 ? Op::VMovReg : Op::VAbs;
            return in;
        case 0x1:
            in.op = opc3 == 1 ? Op::VNeg : Op::VSqrt;
            return in;
        case 0x2:
        case 0x3:
            // VCVTB/VCVTT between half and single: the operands are single-precision registers whatever sz says.
            if (dbl) {
                return undefined(w);
            }
            in.op = Op::VCvtHalf;
            if (bit(w, 16)) {
                in.flags |= flag::kToHalf;
            }
            if (bit(w, 7)) {
                in.flags |= flag::kTop;
            }
            return in;
        case 0x4:
        case 0x5:
            in.op = bit(w, 7) ? Op::VCmpe : Op::VCmp;
            if (bit(w, 16)) {
                in.flags |= flag::kCompareZero;
            }
            return in;
        case 0x7:
            if (opc3 != 3) {
                return undefined(w);
            }
            in.op = Op::VCvtFF;
            // The destination is the other precision.
            in.rd = vd(w, !dbl);
            return in;
        case 0x8:
            in.op = Op::VCvtToFloat;
            in.rm = vm(w, false);  // the integer is in a single register
            if (!bit(w, 7)) {
                in.flags |= flag::kUnsigned;
            }
            return in;
        case 0xA:
        case 0xB:
        case 0xE:
        case 0xF: {
            in.op = Op::VCvtFixed;
            const uint32_t size = bit(w, 7) ? 32 : 16;
            const uint32_t imm = (bits(w, 3, 0) << 1) | (bit(w, 5) ? 1u : 0u);
            if (imm > size) {
                return undefined(w);
            }
            in.imm2 = size - imm;          // fraction bits
            in.size = byte(size / 8);
            in.rm = in.rd;                 // in place
            if (bit(w, 18)) {
                in.flags |= flag::kToFixed;
            }
            if (bit(w, 16)) {
                in.flags |= flag::kUnsigned;
            }
            return in;
        }
        case 0xC:
        case 0xD:
            in.op = Op::VCvtToInt;
            in.rd = vd(w, false);  // the integer goes to a single register
            if (!bit(w, 16)) {
                in.flags |= flag::kUnsigned;
            }
            if (bit(w, 7)) {
                in.flags |= flag::kRoundZero;
            }
            return in;
        default:
            return undefined(w);
    }
}

// Extension register load/store instructions (A7.6).
Insn vfp_load_store(uint32_t w, bool thumb) {
    Insn in = start(w, thumb);
    const bool dbl = bit(w, 8);
    if (dbl) {
        in.flags |= flag::kDouble;
    }
    in.rn = byte(w, 19, 16);
    in.rd = vd(w, dbl);
    const uint32_t opcode = bits(w, 24, 20);
    const uint32_t imm8 = bits(w, 7, 0);
    if ((opcode & 0x12) == 0x10) {  // 1xx0x: VSTR / VLDR
        in.op = bit(w, 20) ? Op::VLdr : Op::VStr;
        in.imm = imm8 * 4;
        if (bit(w, 23)) {
            in.flags |= flag::kU;
        }
        if (in.rn == 15) {
            in.flags |= flag::kAlignPc;
        }
        return in;
    }
    // VLDM / VSTM: P U W from bits 24, 23, 21. P == U is not one of these (it was VSTR/VLDR or 64-bit transfers).
    const bool p = bit(w, 24);
    const bool u = bit(w, 23);
    const bool wb = bit(w, 21);
    if (p == u || (p && !wb)) {
        return undefined(w);
    }
    in.op = bit(w, 20) ? Op::VLdm : Op::VStm;
    if (p) {
        in.flags |= flag::kP;
    }
    if (u) {
        in.flags |= flag::kU;
    }
    if (wb) {
        in.flags |= flag::kW;
    }
    // FLDMX/FSTMX (imm8 odd with doubles) transfer imm8/2 registers, as VLDM does.
    uint32_t count = dbl ? imm8 / 2 : imm8;
    if (count == 0 || in.rd + count > 32 || (dbl && count > 16)) {
        return undefined(w);
    }
    in.reglist = static_cast<uint16_t>(count);
    in.imm = imm8 * 4;  // the bytes the address moves by
    return in;
}

// 8, 16 and 32-bit transfers between core and extension registers (A7.8).
Insn vfp_transfer(uint32_t w, bool thumb) {
    Insn in = start(w, thumb);
    const bool load = bit(w, 20);  // to the core register
    const bool c = bit(w, 8);
    const uint32_t a = bits(w, 23, 21);
    in.rd = byte(w, 15, 12);  // the core register
    if (!c) {
        if (a == 0) {
            in.op = Op::VMovCoreS;
            in.rn = vreg(w, false, 19, 16, 7);
            if (load) {
                in.flags |= flag::kToCore;
            }
            return in;
        }
        if (a == 7) {
            in.op = load ? Op::VMrs : Op::VMsr;
            in.imm = bits(w, 19, 16);
            return in;
        }
        return undefined(w);
    }
    // Scalars: D[n] (N:Vn) and an element index.
    in.rn = vreg(w, true, 19, 16, 7);
    const uint32_t opc1 = bits(w, 22, 21);
    const uint32_t opc2 = bits(w, 6, 5);
    if (!load && (a & 4) != 0) {
        // VDUP (ARM core register): B (22) E (5) give the size; Q (21).
        if (bit(w, 6)) {
            return undefined(w);
        }
        in.op = Op::NeonDup;
        in.sub = byte(uint32_t(NeonOp::VdupCore));
        const uint32_t be = ((bit(w, 22) ? 2u : 0u) | (bit(w, 5) ? 1u : 0u));
        in.size = be == 0 ? 4 : be == 1 ? 2 : be == 2 ? 1 : 0;
        if (in.size == 0) {
            return undefined(w);
        }
        if (bit(w, 21)) {
            in.flags |= flag::kQuad;
            if ((in.rn & 1) != 0) {
                return undefined(w);
            }
        }
        return in;
    }
    const uint32_t sel = (opc1 << 2) | opc2;
    if (load) {
        if (bit(w, 23)) {
            in.flags |= flag::kUnsigned;
        }
    } else if (bit(w, 23)) {
        return undefined(w);
    }
    if ((sel & 0x8) != 0) {
        in.size = 1;
        in.imm = sel & 7;
    } else if ((sel & 0x1) != 0) {
        in.size = 2;
        in.imm = (sel >> 1) & 3;
    } else if ((sel & 0x3) == 0) {
        if (load && bit(w, 23)) {
            return undefined(w);
        }
        in.size = 4;
        in.imm = (sel >> 2) & 1;
    } else {
        return undefined(w);
    }
    in.op = load ? Op::VMovScalarCore : Op::VMovCoreScalar;
    return in;
}

// 64-bit transfers between core and extension registers (A7.9): MCRR/MRRC on coprocessors 10 and 11.
Insn vfp_transfer64(uint32_t w, bool thumb) {
    Insn in = start(w, thumb);
    if ((bits(w, 7, 4) & 0xD) != 1) {
        return undefined(w);
    }
    in.rd = byte(w, 15, 12);  // Rt
    in.ra = byte(w, 19, 16);  // Rt2
    if (bit(w, 20)) {
        in.flags |= flag::kToCore;
    }
    if (bit(w, 8)) {
        in.op = Op::VMovCoreD;
        in.rm = vreg(w, true, 3, 0, 5);
        in.flags |= flag::kDouble;
    } else {
        in.op = Op::VMovCore2S;
        in.rm = vreg(w, false, 3, 0, 5);
        if (in.rm == 31) {
            return undefined(w);
        }
    }
    return in;
}

}  // namespace

Insn decode_coproc(uint32_t w, bool thumb) {
    const uint32_t op1 = bits(w, 25, 20);
    const uint32_t coproc = bits(w, 11, 8);
    const bool vfp = (coproc & 0xE) == 0xA;
    if ((op1 & 0x30) == 0x30) {
        Insn in = start(w, thumb);
        in.op = Op::Svc;
        in.imm = bits(w, 23, 0);
        return in;
    }
    if ((op1 & 0x3E) == 0) {
        return undefined(w);
    }
    if (op1 == 0x04 || op1 == 0x05) {
        if (vfp) {
            return vfp_transfer64(w, thumb);
        }
        Insn in = start(w, thumb);
        in.op = op1 == 0x05 ? Op::Mrrc : Op::Mcrr;
        in.rd = byte(w, 15, 12);
        in.ra = byte(w, 19, 16);
        in.imm = bits(w, 7, 4) | (bits(w, 3, 0) << 8) | (coproc << 16);
        return in;
    }
    if ((op1 & 0x20) == 0) {
        return vfp ? vfp_load_store(w, thumb) : undefined(w);  // LDC/STC: only the VFP's
    }
    // op1 10xxxx
    if (!bit(w, 4)) {
        return vfp ? vfp_data_processing(w, thumb) : undefined(w);  // CDP
    }
    if (vfp) {
        return vfp_transfer(w, thumb);
    }
    Insn in = start(w, thumb);
    in.op = bit(w, 20) ? Op::Mrc : Op::Mcr;
    in.rd = byte(w, 15, 12);
    in.imm = bits(w, 23, 21) | (bits(w, 19, 16) << 4) | (bits(w, 3, 0) << 8) | (bits(w, 7, 5) << 12) | (coproc << 16);
    return in;
}

}  // namespace sim::armv7::detail
