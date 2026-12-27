// Advanced SIMD, in its ARM form: data processing (A7.4) and element and structure loads and stores (A7.7). A Thumb
// SIMD encoding is rewritten into this form by the Thumb decoder (111U 1111 -> 1111 001U; 1111 1001 -> 1111 0100).
//
// The decoded Insn: op is the family, sub the NeonOp, rd/rn/rm the D register numbers (0-31), flag::kQuad for Q
// operations, size the element size in bytes, flag::kUnsigned for the U bit. Family-specific immediates are noted at
// each decoder.
#include <algorithm>
#include <array>

#include "armv7/neon.h"
#include "decode_common.h"

namespace sim::armv7::detail {

namespace {

Insn start(uint32_t w, Op op, NeonOp sub) {
    Insn in;
    in.word = w;
    in.length = 4;
    in.op = op;
    in.sub = byte(uint32_t(sub));
    in.rd = byte((bit(w, 22) ? 16u : 0u) | bits(w, 15, 12));
    in.rn = byte((bit(w, 7) ? 16u : 0u) | bits(w, 19, 16));
    in.rm = byte((bit(w, 5) ? 16u : 0u) | bits(w, 3, 0));
    if (bit(w, 24)) {
        in.flags |= flag::kUnsigned;
    }
    return in;
}

// Q forms need even register numbers for the operands that are Q registers (`mask`: 1 d, 2 n, 4 m).
bool quad_ok(const Insn& in, unsigned mask) {
    return ((mask & 1) == 0 || (in.rd & 1) == 0) && ((mask & 2) == 0 || (in.rn & 1) == 0) &&
           ((mask & 4) == 0 || (in.rm & 1) == 0);
}

Insn finish(Insn in, unsigned quad_mask) {
    if (in.has(flag::kQuad) && !quad_ok(in, quad_mask)) {
        return undefined(in.word);
    }
    return in;
}

// Three registers of the same length (A7.4.1).
Insn three_same(uint32_t w) {
    const uint32_t a = bits(w, 11, 8);
    const bool b = bit(w, 4);
    const bool u = bit(w, 24);
    const uint32_t c = bits(w, 21, 20);
    const uint8_t size = byte(1u << c);
    NeonOp op = NeonOp::Vadd;
    bool is_float = false;
    switch (a) {
        case 0x0: op = b ? NeonOp::Vqadd : NeonOp::Vhadd; break;
        case 0x1:
            if (!b) {
                op = NeonOp::Vrhadd;
                break;
            }
            if (!u) {
                constexpr NeonOp k[4] = {NeonOp::Vand, NeonOp::Vbic, NeonOp::Vorr, NeonOp::Vorn};
                op = k[c];
            } else {
                constexpr NeonOp k[4] = {NeonOp::Veor, NeonOp::Vbsl, NeonOp::Vbit, NeonOp::Vbif};
                op = k[c];
            }
            break;
        case 0x2: op = b ? NeonOp::Vqsub : NeonOp::Vhsub; break;
        case 0x3: op = b ? NeonOp::Vcge : NeonOp::Vcgt; break;
        case 0x4: op = b ? NeonOp::Vqshl : NeonOp::Vshl; break;
        case 0x5: op = b ? NeonOp::Vqrshl : NeonOp::Vrshl; break;
        case 0x6: op = b ? NeonOp::Vmin : NeonOp::Vmax; break;
        case 0x7: op = b ? NeonOp::Vaba : NeonOp::Vabd; break;
        case 0x8:
            op = b ? (u ? NeonOp::Vceq : NeonOp::Vtst) : (u ? NeonOp::Vsub : NeonOp::Vadd);
            break;
        case 0x9:
            if (b) {
                op = u ? NeonOp::Vmulp : NeonOp::Vmul;
                if (u && c != 0) {
                    return undefined(w);
                }
            } else {
                op = u ? NeonOp::Vmls : NeonOp::Vmla;
            }
            break;
        case 0xA: op = b ? NeonOp::Vpmin : NeonOp::Vpmax; break;
        case 0xB:
            if (b) {
                if (u) {
                    return undefined(w);
                }
                op = NeonOp::Vpadd;
            } else {
                op = u ? NeonOp::Vqrdmulh : NeonOp::Vqdmulh;
                if (c == 0 || c == 3) {
                    return undefined(w);
                }
            }
            break;
        case 0xD:
            is_float = true;
            if (!b) {
                op = u ? (c & 2 ? NeonOp::VabdF : NeonOp::VpaddF) : (c & 2 ? NeonOp::VsubF : NeonOp::VaddF);
            } else {
                if (u && (c & 2)) {
                    return undefined(w);
                }
                op = u ? NeonOp::VmulF : (c & 2 ? NeonOp::VmlsF : NeonOp::VmlaF);
            }
            break;
        case 0xE:
            is_float = true;
            if (!b) {
                if (!u && (c & 2)) {
                    return undefined(w);
                }
                op = u ? (c & 2 ? NeonOp::VcgtF : NeonOp::VcgeF) : NeonOp::VceqF;
            } else {
                if (!u) {
                    return undefined(w);
                }
                op = c & 2 ? NeonOp::VacgtF : NeonOp::VacgeF;
            }
            break;
        case 0xF:
            is_float = true;
            if (!b) {
                op = u ? (c & 2 ? NeonOp::VpminF : NeonOp::VpmaxF) : (c & 2 ? NeonOp::VminF : NeonOp::VmaxF);
            } else {
                if (u) {
                    return undefined(w);
                }
                op = c & 2 ? NeonOp::VrsqrtsF : NeonOp::VrecpsF;
            }
            break;
        default:
            return undefined(w);  // 0xC: VFMA/VFMS (VFPv4)
    }
    Insn in = start(w, Op::NeonThreeSame, op);
    in.size = is_float ? 4 : size;
    if (is_float && (c & 1) != 0) {
        return undefined(w);  // sz = 1 (half precision) is not in ARMv7 SIMD arithmetic
    }
    if (bit(w, 6)) {
        in.flags |= flag::kQuad;
    }
    // The pairwise operations have no Q form.
    const bool pairwise = op == NeonOp::Vpmax || op == NeonOp::Vpmin || op == NeonOp::Vpadd ||
                          op == NeonOp::VpaddF || op == NeonOp::VpmaxF || op == NeonOp::VpminF;
    if (pairwise && in.has(flag::kQuad)) {
        return undefined(w);
    }
    if (!is_float && c == 3) {
        // 64-bit elements exist only for the saturating adds/subtracts, the shifts, VADD/VSUB and the bitwise
        // operations (whose size field is part of the opcode).
        constexpr NeonOp k64[] = {NeonOp::Vqadd, NeonOp::Vqsub, NeonOp::Vshl, NeonOp::Vqshl, NeonOp::Vrshl,
                                  NeonOp::Vqrshl, NeonOp::Vadd, NeonOp::Vsub, NeonOp::Vand, NeonOp::Vbic,
                                  NeonOp::Vorr, NeonOp::Vorn, NeonOp::Veor, NeonOp::Vbsl, NeonOp::Vbit,
                                  NeonOp::Vbif};
        bool allowed = false;
        for (NeonOp k : k64) {
            allowed = allowed || k == op;
        }
        if (!allowed) {
            return undefined(w);
        }
    }
    return finish(in, 7);
}

// Three registers of different lengths (A7.4.2). Q is implied by the operation (the long operands).
Insn three_diff(uint32_t w) {
    const uint32_t a = bits(w, 11, 8);
    const bool u = bit(w, 24);
    NeonOp op = NeonOp::Vaddl;
    unsigned quad_mask = 0;  // which of d, n are Q registers
    switch (a) {
        case 0x0: op = NeonOp::Vaddl; quad_mask = 1; break;
        case 0x1: op = NeonOp::Vaddw; quad_mask = 3; break;
        case 0x2: op = NeonOp::Vsubl; quad_mask = 1; break;
        case 0x3: op = NeonOp::Vsubw; quad_mask = 3; break;
        case 0x4: op = u ? NeonOp::Vraddhn : NeonOp::Vaddhn; quad_mask = 6; break;
        case 0x5: op = NeonOp::Vabal; quad_mask = 1; break;
        case 0x6: op = u ? NeonOp::Vrsubhn : NeonOp::Vsubhn; quad_mask = 6; break;
        case 0x7: op = NeonOp::Vabdl; quad_mask = 1; break;
        case 0x8: op = NeonOp::Vmlal; quad_mask = 1; break;
        case 0x9: if (u) return undefined(w); op = NeonOp::Vqdmlal; quad_mask = 1; break;
        case 0xA: op = NeonOp::Vmlsl; quad_mask = 1; break;
        case 0xB: if (u) return undefined(w); op = NeonOp::Vqdmlsl; quad_mask = 1; break;
        case 0xC: op = NeonOp::Vmull; quad_mask = 1; break;
        case 0xD: if (u) return undefined(w); op = NeonOp::Vqdmull; quad_mask = 1; break;
        case 0xE: if (u) return undefined(w); op = NeonOp::Vmullp; quad_mask = 1; break;
        default: return undefined(w);
    }
    Insn in = start(w, Op::NeonThreeDiff, op);
    in.size = byte(1u << bits(w, 21, 20));
    if ((op == NeonOp::Vqdmlal || op == NeonOp::Vqdmlsl || op == NeonOp::Vqdmull) && in.size == 1) {
        return undefined(w);
    }
    if (op == NeonOp::Vmullp && in.size != 1) {
        return undefined(w);
    }
    if (!quad_ok(in, quad_mask)) {
        return undefined(w);
    }
    return in;
}

// Two registers and a scalar (A7.4.3). rm is the scalar's D register, imm its index.
Insn scalar(uint32_t w) {
    const uint32_t a = bits(w, 11, 8);
    const bool q = bit(w, 24);  // for the non-long forms, bit 24 is Q
    NeonOp op = NeonOp::VmlaS;
    bool long_form = false;
    bool is_float = false;
    switch (a) {
        case 0x0: op = NeonOp::VmlaS; break;
        case 0x1: op = NeonOp::VmlaSF; is_float = true; break;
        case 0x4: op = NeonOp::VmlsS; break;
        case 0x5: op = NeonOp::VmlsSF; is_float = true; break;
        case 0x2: op = NeonOp::VmlalS; long_form = true; break;
        case 0x3: if (q) return undefined(w); op = NeonOp::VqdmlalS; long_form = true; break;
        case 0x6: op = NeonOp::VmlslS; long_form = true; break;
        case 0x7: if (q) return undefined(w); op = NeonOp::VqdmlslS; long_form = true; break;
        case 0x8: op = NeonOp::VmulS; break;
        case 0x9: op = NeonOp::VmulSF; is_float = true; break;
        case 0xA: op = NeonOp::VmullS; long_form = true; break;
        case 0xB: if (q) return undefined(w); op = NeonOp::VqdmullS; long_form = true; break;
        case 0xC: op = NeonOp::VqdmulhS; break;
        case 0xD: op = NeonOp::VqrdmulhS; break;
        default: return undefined(w);
    }
    Insn in = start(w, Op::NeonScalar, op);
    in.flags &= ~flag::kUnsigned;
    const uint32_t size = bits(w, 21, 20);
    if (size == 1) {
        if (is_float) {
            return undefined(w);
        }
        in.size = 2;
        in.rm = byte(bits(w, 2, 0));
        in.imm = (bit(w, 5) ? 2u : 0u) | (bit(w, 3) ? 1u : 0u);
    } else if (size == 2) {
        in.size = 4;
        in.rm = byte(bits(w, 3, 0));
        in.imm = bit(w, 5) ? 1u : 0u;
    } else {
        return undefined(w);
    }
    if (long_form) {
        if (q) {
            in.flags |= flag::kUnsigned;  // VMLAL/VMLSL/VMULL: bit 24 is U
        }
        return quad_ok(in, 1) ? in : undefined(w);
    }
    if (q) {
        in.flags |= flag::kQuad;
    }
    return finish(in, 3);
}

// Two registers and a shift amount (A7.4.4). imm2 is the shift (right shifts as the positive amount).
Insn shift(uint32_t w) {
    const uint32_t a = bits(w, 11, 8);
    const bool u = bit(w, 24);
    const bool b = bit(w, 6);
    const bool l = bit(w, 7);
    const uint32_t imm6 = bits(w, 21, 16);
    uint32_t esize = 0;
    if (l) {
        esize = 64;
    } else if (imm6 & 0x20) {
        esize = 32;
    } else if (imm6 & 0x10) {
        esize = 16;
    } else if (imm6 & 0x08) {
        esize = 8;
    } else {
        return undefined(w);  // (one register and a modified immediate decodes before this)
    }
    const uint32_t full = l ? 64 + imm6 : imm6;
    const uint32_t right = 2 * esize - full;   // shift right amount (1..esize)
    const uint32_t left = full - esize;         // shift left amount (0..esize-1)
    NeonOp op = NeonOp::Vshr;
    bool narrow = false;
    bool is_right = true;
    switch (a) {
        case 0x0: op = NeonOp::Vshr; break;
        case 0x1: op = NeonOp::Vsra; break;
        case 0x2: op = NeonOp::Vrshr; break;
        case 0x3: op = NeonOp::Vrsra; break;
        case 0x4: if (!u) return undefined(w); op = NeonOp::Vsri; break;
        case 0x5: op = u ? NeonOp::Vsli : NeonOp::VshlI; is_right = false; break;
        case 0x6: if (!u) return undefined(w); op = NeonOp::Vqshlu; is_right = false; break;
        case 0x7: op = NeonOp::VqshlI; is_right = false; break;
        case 0x8:
            narrow = true;
            op = u ? (b ? NeonOp::Vqrshrun : NeonOp::Vqshrun) : (b ? NeonOp::Vrshrn : NeonOp::Vshrn);
            break;
        case 0x9:
            narrow = true;
            op = b ? NeonOp::Vqrshrn : NeonOp::Vqshrn;
            break;
        case 0xA:
            if (b || l) {
                return undefined(w);
            }
            op = NeonOp::Vshll;
            is_right = false;
            break;
        case 0xE:
        case 0xF: {
            if (l || (imm6 & 0x20) == 0) {
                return undefined(w);  // 32-bit elements only
            }
            Insn in = start(w, Op::NeonShift, bit(w, 8) ? NeonOp::VcvtFToFixed : NeonOp::VcvtFixedToF);
            in.size = 4;
            in.imm2 = 64 - imm6;  // fraction bits
            if (b) {
                in.flags |= flag::kQuad;
            }
            return finish(in, 5);
        }
        default:
            return undefined(w);
    }
    Insn in = start(w, Op::NeonShift, op);
    in.size = byte(esize / 8);
    in.imm2 = is_right ? right : left;
    if (narrow || op == NeonOp::Vshll) {
        if (l) {
            return undefined(w);
        }
        // narrowing: d is a D register, m a Q; VSHLL the other way
        if (op == NeonOp::Vshll) {
            return quad_ok(in, 1) ? in : undefined(w);
        }
        in.size = byte(esize / 8);  // the narrow (destination) element size; the source is twice
        return quad_ok(in, 4) ? in : undefined(w);
    }
    if (b) {
        in.flags |= flag::kQuad;
    }
    return finish(in, 5);
}

// Whether a miscellaneous operation has elements of 1 << `size` bytes: some have no other field that says so.
bool has_size(NeonOp op, uint32_t size, bool quad) {
    constexpr std::array kOfBytes{NeonOp::Vrev16, NeonOp::Vcnt, NeonOp::Vmvn, NeonOp::Vswp};
    if (std::ranges::contains(kOfBytes, op)) {
        return size == 0;
    }
    if (op == NeonOp::Vrev32 || ((op == NeonOp::Vuzp || op == NeonOp::Vzip) && !quad)) {
        return size < 2;
    }
    return neon::operation(op).kind == neon::Kind::Float ? size == 2 : size < 3;
}

// Two registers, miscellaneous (A7.4.5).
Insn misc(uint32_t w) {
    const uint32_t a = bits(w, 17, 16);
    const uint32_t b = bits(w, 10, 7);  // B without its Q bit
    const uint32_t size = bits(w, 19, 18);
    const bool f = bit(w, 10);
    NeonOp op = NeonOp::Vrev64;
    bool q_allowed = true;
    unsigned quad_mask = 5;
    switch (a) {
        case 0:
            switch (b) {
                case 0x0: op = NeonOp::Vrev64; break;
                case 0x1: op = NeonOp::Vrev32; break;
                case 0x2: op = NeonOp::Vrev16; break;
                case 0x4: case 0x5: op = NeonOp::Vpaddl; break;
                case 0x8: op = NeonOp::Vcls; break;
                case 0x9: op = NeonOp::Vclz; break;
                case 0xA: op = NeonOp::Vcnt; break;
                case 0xB: op = NeonOp::Vmvn; break;
                case 0xC: case 0xD: op = NeonOp::Vpadal; break;
                case 0xE: op = NeonOp::Vqabs; break;
                case 0xF: op = NeonOp::Vqneg; break;
                default: return undefined(w);
            }
            break;
        case 1:
            switch (b & 7) {
                case 0: op = f ? NeonOp::Vcgt0F : NeonOp::Vcgt0; break;
                case 1: op = f ? NeonOp::Vcge0F : NeonOp::Vcge0; break;
                case 2: op = f ? NeonOp::Vceq0F : NeonOp::Vceq0; break;
                case 3: op = f ? NeonOp::Vcle0F : NeonOp::Vcle0; break;
                case 4: op = f ? NeonOp::Vclt0F : NeonOp::Vclt0; break;
                case 6: op = f ? NeonOp::VabsF : NeonOp::Vabs; break;
                case 7: op = f ? NeonOp::VnegF : NeonOp::Vneg; break;
                default: return undefined(w);
            }
            break;
        case 2:
            switch (b) {
                case 0x0: op = NeonOp::Vswp; break;
                case 0x1: op = NeonOp::Vtrn; break;
                case 0x2: op = NeonOp::Vuzp; break;
                case 0x3: op = NeonOp::Vzip; break;
                case 0x4:
                    op = bit(w, 6) ? NeonOp::Vqmovun : NeonOp::Vmovn;
                    q_allowed = false;
                    quad_mask = 4;
                    break;
                case 0x5:
                    op = NeonOp::Vqmovn;
                    q_allowed = false;
                    quad_mask = 4;
                    break;
                case 0x6:
                    if (bit(w, 6)) {
                        return undefined(w);
                    }
                    op = NeonOp::VshllMax;
                    q_allowed = false;
                    quad_mask = 1;
                    break;
                case 0xC:
                case 0xE:
                    if (bit(w, 6) || size != 1) {
                        return undefined(w);
                    }
                    op = b == 0xC ? NeonOp::VcvtF32ToF16 : NeonOp::VcvtF16ToF32;
                    q_allowed = false;
                    quad_mask = b == 0xC ? 4 : 1;
                    break;
                default:
                    return undefined(w);
            }
            break;
        default:
            if ((b & 0xC) == 0x8) {
                const bool fl = bit(w, 8);
                op = bit(w, 7) ? (fl ? NeonOp::VrsqrteF : NeonOp::Vrsqrte) : (fl ? NeonOp::VrecpeF : NeonOp::Vrecpe);
                if (size != 2) {
                    return undefined(w);
                }
            } else if ((b & 0xC) == 0xC) {
                constexpr NeonOp k[4] = {NeonOp::VcvtSToF, NeonOp::VcvtUToF, NeonOp::VcvtFToS, NeonOp::VcvtFToU};
                op = k[bits(w, 8, 7)];
                if (size != 2) {
                    return undefined(w);
                }
            } else {
                return undefined(w);
            }
            break;
    }
    Insn in = start(w, Op::NeonMisc, op);
    in.flags &= ~flag::kUnsigned;
    in.size = byte(1u << size);
    if (op == NeonOp::Vpaddl || op == NeonOp::Vpadal) {
        if (bit(w, 7)) {
            in.flags |= flag::kUnsigned;
        }
    }
    if (op == NeonOp::Vqmovn && bit(w, 6)) {
        in.flags |= flag::kUnsigned;
    }
    if (!has_size(op, size, bit(w, 6))) {
        return undefined(w);
    }
    if (q_allowed) {
        if (bit(w, 6)) {
            in.flags |= flag::kQuad;
        }
        return finish(in, quad_mask);
    }
    return quad_ok(in, quad_mask) ? in : undefined(w);
}

// AdvSIMDExpandImm: the 64-bit constant a modified immediate names (low word in imm, high in imm2).
bool expand_imm(uint32_t op, uint32_t cmode, uint32_t imm8, uint64_t* out) {
    const uint64_t i = imm8;
    switch (cmode >> 1) {
        case 0: *out = (i << 32) | i; return true;
        case 1: *out = (i << 40) | (i << 8); return true;
        case 2: *out = (i << 48) | (i << 16); return true;
        case 3: *out = (i << 56) | (i << 24); return true;
        case 4: *out = (i << 48) | (i << 32) | (i << 16) | i; return true;
        case 5: *out = (i << 56) | (i << 40) | (i << 24) | (i << 8); return true;
        case 6: {
            const uint64_t v = (cmode & 1) == 0 ? (i << 8) | 0xFF : (i << 16) | 0xFFFF;
            *out = (v << 32) | v;
            return true;
        }
        default:
            if ((cmode & 1) == 0 && op == 0) {
                uint64_t v = 0;
                for (int k = 0; k < 8; ++k) {
                    v |= i << (8 * k);
                }
                *out = v;
                return true;
            }
            if ((cmode & 1) == 0 && op == 1) {
                uint64_t v = 0;
                for (unsigned k = 0; k < 8; ++k) {
                    if ((imm8 >> k) & 1) {
                        v |= uint64_t(0xFF) << (8 * k);
                    }
                }
                *out = v;
                return true;
            }
            if ((cmode & 1) == 1 && op == 0) {
                // a single-precision float, replicated
                const uint32_t b6 = (imm8 >> 6) & 1;
                const uint32_t f = ((imm8 >> 7) << 31) | ((b6 ^ 1u) << 30) | ((b6 ? 0x1Fu : 0u) << 25) |
                                   ((imm8 & 0x3F) << 19);
                *out = (uint64_t(f) << 32) | f;
                return true;
            }
            return false;
    }
}

// One register and a modified immediate (A7.4.6).
Insn modified_imm(uint32_t w) {
    const uint32_t cmode = bits(w, 11, 8);
    const uint32_t op = bit(w, 5) ? 1 : 0;
    const uint32_t imm8 = (bit(w, 24) ? 0x80u : 0u) | (bits(w, 18, 16) << 4) | bits(w, 3, 0);
    NeonOp o = NeonOp::VmovI;
    if (op == 0) {
        o = (cmode & 0x8) == 0 ? ((cmode & 1) ? NeonOp::VorrI : NeonOp::VmovI)
            : (cmode & 0xC) == 0x8 ? ((cmode & 1) ? NeonOp::VorrI : NeonOp::VmovI)
                                   : NeonOp::VmovI;
    } else {
        if ((cmode & 0x8) == 0 || (cmode & 0xC) == 0x8) {
            o = (cmode & 1) ? NeonOp::VbicI : NeonOp::VmvnI;
        } else if ((cmode & 0xE) == 0xC) {
            o = NeonOp::VmvnI;
        } else if (cmode == 0xE) {
            o = NeonOp::VmovI;
        } else {
            return undefined(w);
        }
    }
    uint64_t v = 0;
    if (!expand_imm(op, cmode, imm8, &v)) {
        return undefined(w);
    }
    Insn in = start(w, Op::NeonImm, o);
    in.flags &= ~flag::kUnsigned;
    in.imm = uint32_t(v);
    in.imm2 = uint32_t(v >> 32);
    in.size = 8;
    if (bit(w, 6)) {
        in.flags |= flag::kQuad;
    }
    return finish(in, 1);
}

}  // namespace

Insn decode_neon_dp(uint32_t w) {
    const uint32_t a = bits(w, 23, 19);
    const uint32_t b = bits(w, 11, 8);
    const uint32_t c = bits(w, 7, 4);
    const bool u = bit(w, 24);
    if ((a & 0x10) == 0) {
        return three_same(w);
    }
    if ((c & 0x9) == 0x1) {  // C 0xx1
        if ((a & 0x17) == 0x10) {
            return modified_imm(w);
        }
        return shift(w);
    }
    if ((c & 0x9) == 0x9) {  // C 1xx1
        return shift(w);
    }
    // C xxx0
    if ((a & 0x16) != 0x16) {  // A 1x0xx or 1x10x
        return (c & 0x5) == 0 ? three_diff(w) : (c & 0x5) == 0x4 ? scalar(w) : undefined(w);
    }
    // A 1x11x
    if (!u) {
        Insn in = start(w, Op::NeonExt, NeonOp::Vext);
        in.flags &= ~flag::kUnsigned;
        in.imm = b;
        if (bit(w, 6)) {
            in.flags |= flag::kQuad;
        } else if (b > 7) {
            return undefined(w);
        }
        return finish(in, 7);
    }
    if ((b & 0x8) == 0) {
        return misc(w);
    }
    if ((b & 0xC) == 0x8) {
        Insn in = start(w, Op::NeonTbl, bit(w, 6) ? NeonOp::Vtbx : NeonOp::Vtbl);
        in.flags &= ~flag::kUnsigned;
        in.imm = bits(w, 9, 8) + 1;  // the table's length in registers
        if (in.rn + in.imm > 32) {
            return undefined(w);
        }
        return in;
    }
    if (b == 0xC && (c & 0x9) == 0) {
        Insn in = start(w, Op::NeonDup, NeonOp::VdupScalar);
        in.flags &= ~flag::kUnsigned;
        const uint32_t imm4 = bits(w, 19, 16);
        if (imm4 & 1) {
            in.size = 1;
            in.imm = imm4 >> 1;
        } else if (imm4 & 2) {
            in.size = 2;
            in.imm = imm4 >> 2;
        } else if (imm4 & 4) {
            in.size = 4;
            in.imm = imm4 >> 3;
        } else {
            return undefined(w);
        }
        if (bit(w, 6)) {
            in.flags |= flag::kQuad;
        }
        return finish(in, 1);
    }
    return undefined(w);
}

// Element and structure loads and stores (A7.7). imm packs: n (structures 1-4) | regs << 4 | inc << 8 |
// index << 12 | align (bytes, 0 = none) << 16. rd is the first D register, rn the base, rm the post-index
// register (15: none; 13: by the transfer size).
Insn decode_neon_ldst(uint32_t w) {
    const bool load = bit(w, 21);
    Insn in;
    in.word = w;
    in.length = 4;
    in.sub = byte(uint32_t(load ? NeonOp::Vld : NeonOp::Vst));
    in.rd = byte((bit(w, 22) ? 16u : 0u) | bits(w, 15, 12));
    in.rn = byte(w, 19, 16);
    in.rm = byte(w, 3, 0);
    const uint32_t type = bits(w, 11, 8);
    if (!bit(w, 23)) {
        in.op = Op::NeonLdStMulti;
        uint32_t n = 0;
        uint32_t regs = 0;
        uint32_t inc = 1;
        switch (type) {
            case 0x0: n = 4; regs = 1; inc = 1; break;
            case 0x1: n = 4; regs = 1; inc = 2; break;
            case 0x2: n = 1; regs = 4; break;
            case 0x3: n = 2; regs = 2; inc = 2; break;
            case 0x4: n = 3; regs = 1; inc = 1; break;
            case 0x5: n = 3; regs = 1; inc = 2; break;
            case 0x6: n = 1; regs = 3; break;
            case 0x7: n = 1; regs = 1; break;
            case 0x8: n = 2; regs = 1; inc = 1; break;
            case 0x9: n = 2; regs = 1; inc = 2; break;
            case 0xA: n = 1; regs = 2; break;
            default: return undefined(w);
        }
        in.size = byte(1u << bits(w, 7, 6));
        const uint32_t align = bits(w, 5, 4);
        if (in.size == 8 && n != 1) {
            return undefined(w);
        }
        // as many bytes as there are in one, two or four registers, and no more than it has
        const uint32_t most = n * regs % 2 != 0 ? 1 : n * regs == 2 ? 2 : 3;
        if (align > most) {
            return undefined(w);
        }
        const uint32_t align_bytes = align == 0 ? 0 : 4u << align;
        const uint32_t last = in.rd + (regs - 1) + (n - 1) * inc;
        if (last > 31) {
            return undefined(w);
        }
        in.imm = n | (regs << 4) | (inc << 8) | (align_bytes << 16);
        return in;
    }
    const uint32_t size = bits(w, 11, 10);
    const uint32_t n = bits(w, 9, 8) + 1;
    if (size == 3) {
        // to all lanes
        if (!load) {
            return undefined(w);
        }
        in.op = Op::NeonLdStAll;
        const uint32_t sz = bits(w, 7, 6);
        const bool t = bit(w, 5);
        const bool a = bit(w, 4);
        uint32_t esize = 1u << sz;
        uint32_t align = 0;
        if (n == 4 && sz == 3 && a) {
            esize = 4;
            align = 16;
        } else {
            if (sz == 3) {
                return undefined(w);
            }
            if (a) {
                align = n == 1 ? esize : n == 2 ? 2 * esize : n == 3 ? 0 : (esize == 4 ? 8 : 4 * esize);
                if (n == 3 || (n == 1 && sz == 0)) {
                    return undefined(w);
                }
            }
        }
        in.size = byte(esize);
        const uint32_t regs = (n == 1 && t) ? 2 : 1;
        const uint32_t inc = (n != 1 && t) ? 2 : 1;
        in.imm = n | (regs << 4) | (inc << 8) | (align << 16);
        if (in.rd + (regs - 1) + (n - 1) * inc > 31) {
            return undefined(w);
        }
        return in;
    }
    in.op = Op::NeonLdStLane;
    in.size = byte(1u << size);
    const uint32_t ia = bits(w, 7, 4);
    uint32_t index = 0;
    uint32_t inc = 1;
    uint32_t align = 0;
    switch (size) {
        case 0:
            index = ia >> 1;
            if (n == 1 && (ia & 1)) return undefined(w);
            if (n == 2 && (ia & 1)) align = 2;
            if (n == 3 && (ia & 1)) return undefined(w);
            if (n == 4 && (ia & 1)) align = 4;
            break;
        case 1:
            index = ia >> 2;
            inc = (ia & 2) ? 2 : 1;
            if (n == 1) {
                if (ia & 2) return undefined(w);
                inc = 1;
                if (ia & 1) align = 2;
            }
            if (n == 2 && (ia & 1)) align = 4;
            if (n == 3 && (ia & 1)) return undefined(w);
            if (n == 4 && (ia & 1)) align = 8;
            break;
        default:
            index = ia >> 3;
            inc = (ia & 4) ? 2 : 1;
            if (n == 1) {
                if (ia & 4) return undefined(w);
                inc = 1;
                if ((ia & 3) == 3) align = 4;
                else if ((ia & 3) != 0) return undefined(w);
            }
            if (n == 2 && (ia & 2)) return undefined(w);
            if (n == 2 && (ia & 1)) align = 8;
            if (n == 3 && (ia & 3)) return undefined(w);
            if (n == 4 && (ia & 3) == 3) return undefined(w);
            if (n == 4 && (ia & 3)) align = 4u << (ia & 3);
            break;
    }
    if (in.rd + (n - 1) * inc > 31) {
        return undefined(w);
    }
    in.imm = n | (1u << 4) | (inc << 8) | (index << 12) | (align << 16);
    return in;
}

}  // namespace sim::armv7::detail
