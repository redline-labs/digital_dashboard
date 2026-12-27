// The ARMv7-A instruction set as a Cortex-A9 runs it: decode_arm() and decode_thumb() turn an encoding into one Insn
// that every engine executes with the same execute_insn() (armv7/cpu.h). The two instruction sets decode to the same
// operations wherever ARM and Thumb share a semantics, so the executor has one ADD, one LDR, one VMLA.
//
// Covered: the whole A32 and T32 instruction sets of ARMv7-A with the Security Extensions and the multiprocessing
// extensions, VFPv3-D32 (with the half-precision conversions) and Advanced SIMD. Encodings the A9 does not implement
// (SDIV/UDIV, VFMA, the virtualisation extensions, ARMv8 additions) decode as Undefined, which the core takes as an
// Undefined Instruction exception as the part would.
//
// Insn fields:
//   rd rn rm ra  register numbers (0-15 core; 0-31 for VFP/NEON, already combined with their D/N/M bit)
//   shift        operand 2 / offset shift: type in shift_type (kLsl..kRrx), amount in shift_n or register rs (= ra)
//   imm          an immediate: operand 2 already expanded, a load/store offset (unsigned; U says which way), a
//                branch displacement (signed, from the instruction's PC read value), an MSR mask, a coprocessor's
//                opc1/crn/crm/opc2 packed (see the Mcr/Mrc note below)
//   imm2         a second immediate (bitfield lsb/width, saturate position, NEON shift, VFP immediate as raw bits)
//   reglist      LDM/STM's registers, or the IT instruction's firstcond:mask
//   sub          the sub-operation for the families that share one Op (parallel add/subtract, extends, NEON)
//   size         NEON/VFP element size in bytes (1, 2, 4, 8), or the load/store access size
#pragma once

#include <cstdint>
#include <string>

namespace sim::armv7 {

enum class Op : uint16_t {
    Undefined,
    // ---- data processing (operand 2 per flag::kImm / kRegShift)
    And, Eor, Sub, Rsb, Add, Adc, Sbc, Rsc, Tst, Teq, Cmp, Cmn, Orr, Mov, Bic, Mvn, Orn,
    Movw, Movt,
    // ---- multiply
    Mul, Mla, Mls, Umull, Umlal, Smull, Smlal, Umaal,
    Smulxy, Smlaxy, Smulwy, Smlawy, Smlalxy,     // sub bit 0: top half of rn (x), bit 1: top half of rm (y)
    Smuad, Smusd, Smlad, Smlsd, Smlald, Smlsld,  // sub bit 0: swap rm's halves (X)
    Smmul, Smmla, Smmls,                         // sub bit 0: round (R)
    // ---- saturating and parallel arithmetic
    Qadd, Qsub, Qdadd, Qdsub, Ssat, Usat, Ssat16, Usat16,
    Parallel,  // sub = ParallelOp
    // ---- other data processing
    Clz, Rev, Rev16, Revsh, Rbit, Sel, Usad8, Usada8, Pkhbt, Pkhtb,
    Sxtb, Sxth, Sxtb16, Uxtb, Uxth, Uxtb16,  // rn = 15: no accumulate (SXTB); else SXTAB rd, rn, rm
    Bfc, Bfi, Sbfx, Ubfx,                    // imm2: lsb | width << 8 (width is msb - lsb + 1)
    // ---- branches
    B, Bl, BlxImm, Bx, BlxReg, Cbz, Cbnz, Tbb, Tbh, It,
    // ---- loads and stores
    Ldr, Ldrb, Ldrh, Ldrsb, Ldrsh, Ldrd, Str, Strb, Strh, Strd,
    Ldm, Stm,
    Ldrex, Ldrexb, Ldrexh, Ldrexd, Strex, Strexb, Strexh, Strexd, Clrex,
    Swp, Swpb, Pld, Pli,
    // ---- status, exceptions, hints, barriers
    Mrs, Msr, Cps, Srs, Rfe, Setend, Svc, Bkpt, Smc,  // Msr: imm2 = the field mask (c x s f); the value is imm
                                                      // with flag::kImm, else rn
    Nop, Yield, Wfe, Wfi, Sev, Dmb, Dsb, Isb,
    // ---- coprocessors (cp14, cp15; cp10/11 are the VFP below). imm packs opc1 | crn << 4 | crm << 8 | opc2 << 12
    //      | coproc << 16 (Mcrr/Mrrc: opc1 | crm << 8 | coproc << 16)
    Mcr, Mrc, Mcrr, Mrrc,
    // ---- VFP (flag::kDouble: double precision; register numbers are S or D indices accordingly)
    VLdr, VStr, VLdm, VStm,
    VMovCoreS,     // flag::kToCore: rd(core) = S[rn]; else S[rn] = rd(core)
    VMovCoreD,     // flag::kToCore: rd, ra (core) = D[rm]; else D[rm] = rd:ra
    VMovCore2S,    // flag::kToCore: rd, ra (core) = S[rm], S[rm+1]; else the other way
    VMovCoreScalar,  // D[rn][index] = rd (index = imm, size = element size)
    VMovScalarCore,  // rd = D[rn][index] (flag::kUnsigned: zero-extend)
    VMrs, VMsr,    // imm: the system register (0 FPSID, 1 FPSCR, 6 MVFR1, 7 MVFR0, 8 FPEXC); VMrs rd = 15 is APSR_nzcv
    VMla, VMls, VNmla, VNmls, VNmul, VMul, VAdd, VSub, VDiv,
    VMovImm, VMovReg, VAbs, VNeg, VSqrt, VCmp, VCmpe,  // VCmp/VCmpe with flag::kCompareZero compare with +0.0
    VCvtFF,        // f32 <-> f64 (flag::kDouble: the SOURCE is double)
    VCvtToFloat,   // integer S[rm] -> float rd (flag::kUnsigned)
    VCvtToInt,     // float rm -> integer S[rd] (flag::kUnsigned; flag::kRoundZero: round toward zero, else FPSCR)
    VCvtFixed,     // fixed <-> float in place: imm2 = fraction bits, size = 2 or 4, flag::kToFixed, kUnsigned
    VCvtHalf,      // VCVTB/VCVTT: flag::kToHalf; flag::kTop: the top half
    // ---- Advanced SIMD (sub = the family's NeonOp; flag::kQuad: Q registers; size: the element size)
    NeonThreeSame, NeonThreeDiff, NeonScalar, NeonShift, NeonMisc, NeonImm, NeonExt, NeonTbl, NeonDup,
    NeonLdStMulti, NeonLdStLane, NeonLdStAll,
    Count_,
};

// The parallel add/subtract family: (prefix * 6 + operation).
enum class ParallelPrefix : uint8_t { S, Q, Sh, U, Uq, Uh };
enum class ParallelOp : uint8_t { Add16, Asx, Sax, Sub16, Add8, Sub8 };

// The Advanced SIMD operations, by family. One list: Insn::sub holds one of these.
enum class NeonOp : uint8_t {
    // three registers of the same length
    Vhadd, Vqadd, Vrhadd, Vand, Vbic, Vorr, Vorn, Veor, Vbsl, Vbit, Vbif, Vhsub, Vqsub, Vcgt, Vcge, Vshl, Vqshl,
    Vrshl, Vqrshl, Vmax, Vmin, Vabd, Vaba, Vadd, Vsub, Vtst, Vceq, Vmla, Vmls, Vmul, Vmulp, Vpmax, Vpmin, Vqdmulh,
    Vqrdmulh, Vpadd,
    VaddF, VsubF, VpaddF, VabdF, VmlaF, VmlsF, VmulF, VceqF, VcgeF, VcgtF, VacgeF, VacgtF, VmaxF, VminF, VpmaxF,
    VpminF, VrecpsF, VrsqrtsF,
    // three registers of different lengths
    Vaddl, Vaddw, Vsubl, Vsubw, Vaddhn, Vraddhn, Vabal, Vsubhn, Vrsubhn, Vabdl, Vmlal, Vmlsl, Vqdmlal, Vqdmlsl,
    Vmull, Vqdmull, Vmullp,
    // two registers and a scalar
    VmlaS, VmlsS, VmlalS, VmlslS, VqdmlalS, VqdmlslS, VmulS, VmullS, VqdmullS, VqdmulhS, VqrdmulhS, VmlaSF, VmlsSF,
    VmulSF,
    // two registers and a shift amount
    Vshr, Vsra, Vrshr, Vrsra, Vsri, VshlI, Vsli, Vqshlu, VqshlI, Vshrn, Vrshrn, Vqshrn, Vqrshrn, Vqshrun, Vqrshrun,
    Vshll, VcvtFixedToF, VcvtFToFixed,
    // two registers, miscellaneous
    Vrev64, Vrev32, Vrev16, Vpaddl, Vcls, Vclz, Vcnt, Vmvn, Vpadal, Vqabs, Vqneg, Vcgt0, Vcge0, Vceq0, Vcle0, Vclt0,
    Vabs, Vneg, Vcgt0F, Vcge0F, Vceq0F, Vcle0F, Vclt0F, VabsF, VnegF, Vswp, Vtrn, Vuzp, Vzip, Vmovn, Vqmovun, Vqmovn,
    VshllMax, VcvtF16ToF32, VcvtF32ToF16, Vrecpe, Vrsqrte, VrecpeF, VrsqrteF, VcvtFToS, VcvtFToU, VcvtSToF,
    VcvtUToF,
    // one register and a modified immediate
    VmovI, VorrI, VmvnI, VbicI,
    // the rest have a family of their own
    Vext, Vtbl, Vtbx, VdupScalar, VdupCore, Vld, Vst,
    Count_,
};

enum ShiftType : uint8_t { kLsl = 0, kLsr = 1, kAsr = 2, kRor = 3, kRrx = 4 };

namespace flag {
inline constexpr uint32_t kS = 1u << 0;           // set the flags
inline constexpr uint32_t kImm = 1u << 1;         // operand 2 / offset is the immediate
inline constexpr uint32_t kRegShift = 1u << 2;    // operand 2 is shifted by register ra
inline constexpr uint32_t kImmCarry = 1u << 3;    // the immediate's expansion sets the carry to its bit 31
inline constexpr uint32_t kSOutsideIt = 1u << 4;  // (16-bit Thumb) set the flags only outside an IT block
inline constexpr uint32_t kP = 1u << 5;           // pre-index / before
inline constexpr uint32_t kU = 1u << 6;           // add / increment
inline constexpr uint32_t kW = 1u << 7;           // write back
inline constexpr uint32_t kUser = 1u << 8;        // LDRT and friends; LDM/STM with ^
inline constexpr uint32_t kSpsr = 1u << 9;        // MRS/MSR on the SPSR
inline constexpr uint32_t kAlignPc = 1u << 10;    // rn = PC reads Align(PC, 4) (Thumb literal loads, ADR)
inline constexpr uint32_t kDouble = 1u << 11;     // VFP: double precision
inline constexpr uint32_t kToCore = 1u << 12;     // VMOV: from the VFP/NEON register to the core register
inline constexpr uint32_t kUnsigned = 1u << 13;
inline constexpr uint32_t kRoundZero = 1u << 14;
inline constexpr uint32_t kToFixed = 1u << 15;
inline constexpr uint32_t kToHalf = 1u << 16;
inline constexpr uint32_t kTop = 1u << 17;
inline constexpr uint32_t kCompareZero = 1u << 18;
inline constexpr uint32_t kQuad = 1u << 19;       // NEON: Q registers
inline constexpr uint32_t kThumb = 1u << 20;      // decoded from Thumb (the PC reads +4, writes are Thumb's rules)
inline constexpr uint32_t kRound = 1u << 21;      // NEON/VCVT: round; SMMUL: R
inline constexpr uint32_t kAccumulate = 1u << 22;
inline constexpr uint32_t kCpsIe = 1u << 23;      // CPS: interrupts enable (else disable)
inline constexpr uint32_t kCpsMode = 1u << 24;    // CPS: change mode to imm2
inline constexpr uint32_t kSpUpdate = 1u << 25;   // reserved
inline constexpr uint32_t kReturn = 1u << 26;     // LDM with the PC and ^: an exception return
}  // namespace flag

struct Insn {
    Op op = Op::Undefined;
    uint8_t cond = 0xE;    // 0xE always; 0xF the unconditional space (ARM)
    uint8_t length = 4;    // 2 or 4 bytes
    uint8_t rd = 0;
    uint8_t rn = 0;
    uint8_t rm = 0;
    uint8_t ra = 0;        // accumulator / rs (register shift) / RdHi / second transfer register
    uint8_t shift_type = kLsl;
    uint8_t shift_n = 0;
    uint8_t sub = 0;
    uint8_t size = 0;
    uint16_t reglist = 0;
    uint32_t flags = 0;
    uint32_t imm = 0;
    uint32_t imm2 = 0;
    uint32_t word = 0;     // the encoding (Thumb 32-bit: first halfword in the high half)

    constexpr bool has(uint32_t f) const {
        return (flags & f) != 0;
    }
};

// UDF, which is undefined for good: a compiler puts one where nothing may come. Of the rest nobody knows what they are.
constexpr bool is_udf(const Insn& in) {
    return in.op == Op::Undefined &&
           (in.length == 2 ? (in.word & 0xFF00) == 0xDE00
                           : (in.word & 0xFFF000F0) == 0xE7F000F0 || (in.word & 0xFFF0F000) == 0xF7F0A000);
}
constexpr uint32_t udf_number(const Insn& in) {
    if (in.length == 2) {
        return in.word & 0xFF;
    }
    const bool thumb = in.word >> 28 == 0xF;
    return thumb ? (in.word >> 4 & 0xF000) | (in.word & 0xFFF) : (in.word >> 4 & 0xFFF0) | (in.word & 0xF);
}

// An ARM (A32) instruction.
Insn decode_arm(uint32_t word);
// A Thumb instruction from its first halfword and the one after it (used only when the first starts a 32-bit
// encoding: Insn::length says which).
Insn decode_thumb(uint16_t first, uint16_t second);
// True when `first` starts a 32-bit Thumb encoding.
constexpr bool thumb_is_32bit(uint16_t first) {
    return (first & 0xE000) == 0xE000 && (first & 0x1800) != 0;
}

// True for the instructions after which a block must end: anything that may write the PC, change the mode, the
// CPSR's T/I/F bits or the translation (CP15), sleep, or raise an exception by itself.
bool ends_block(const Insn& insn);

// "add r0, r1, #4", "bl 0x100840", "vmla.f64 d0, d1, d2" (branch targets as addresses, for `pc`).
std::string disassemble(const Insn& insn, uint32_t pc);

}  // namespace sim::armv7
