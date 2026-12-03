// ends_block() and the disassembler. The text follows the ARM ARM's unified syntax closely enough to read against an
// objdump listing; it is for people (the debugger, test failures), and nothing parses it.
#include <bit>
#include <cstdio>
#include <string>

#include "armv7/isa.h"

namespace sim::armv7 {

namespace {

const char* const kCond[16] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                               "hi", "ls", "ge", "lt", "gt", "le", "",   ""};
const char* const kShift[5] = {"lsl", "lsr", "asr", "ror", "rrx"};

std::string reg(unsigned r) {
    switch (r) {
        case 13: return "sp";
        case 14: return "lr";
        case 15: return "pc";
        default: return "r" + std::to_string(r);
    }
}

std::string hex(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%x", v);
    return b;
}

std::string reglist(uint16_t list) {
    std::string s = "{";
    bool first = true;
    for (unsigned i = 0; i < 16; ++i) {
        if (list & (1u << i)) {
            if (!first) {
                s += ", ";
            }
            s += reg(i);
            first = false;
        }
    }
    return s + "}";
}

std::string op2(const Insn& in) {
    if (in.has(flag::kImm)) {
        return "#" + hex(in.imm);
    }
    std::string s = reg(in.rm);
    if (in.has(flag::kRegShift)) {
        return s + ", " + kShift[in.shift_type] + " " + reg(in.ra);
    }
    if (in.shift_type == kRrx) {
        return s + ", rrx";
    }
    if (in.shift_n != 0) {
        s += std::string(", ") + kShift[in.shift_type] + " #" + std::to_string(in.shift_n);
    }
    return s;
}

std::string address(const Insn& in) {
    const bool p = in.has(flag::kP);
    const bool u = in.has(flag::kU);
    const bool w = in.has(flag::kW);
    std::string off;
    if (in.has(flag::kImm)) {
        if (in.imm != 0 || !p) {
            off = std::string("#") + (u ? "" : "-") + hex(in.imm);
        }
    } else {
        off = std::string(u ? "" : "-") + reg(in.rm);
        if (in.shift_type == kRrx) {
            off += ", rrx";
        } else if (in.shift_n != 0) {
            off += std::string(", ") + kShift[in.shift_type] + " #" + std::to_string(in.shift_n);
        }
    }
    if (!p) {
        return "[" + reg(in.rn) + "], " + off;
    }
    std::string s = "[" + reg(in.rn) + (off.empty() ? "" : ", " + off) + "]";
    return w ? s + "!" : s;
}

const char* name(Op op) {
    switch (op) {
        case Op::Undefined: return "udf";
        case Op::And: return "and"; case Op::Eor: return "eor"; case Op::Sub: return "sub"; case Op::Rsb: return "rsb";
        case Op::Add: return "add"; case Op::Adc: return "adc"; case Op::Sbc: return "sbc"; case Op::Rsc: return "rsc";
        case Op::Tst: return "tst"; case Op::Teq: return "teq"; case Op::Cmp: return "cmp"; case Op::Cmn: return "cmn";
        case Op::Orr: return "orr"; case Op::Mov: return "mov"; case Op::Bic: return "bic"; case Op::Mvn: return "mvn";
        case Op::Orn: return "orn"; case Op::Movw: return "movw"; case Op::Movt: return "movt";
        case Op::Mul: return "mul"; case Op::Mla: return "mla"; case Op::Mls: return "mls"; case Op::Umull: return "umull";
        case Op::Umlal: return "umlal"; case Op::Smull: return "smull"; case Op::Smlal: return "smlal";
        case Op::Umaal: return "umaal"; case Op::Smulxy: return "smul"; case Op::Smlaxy: return "smla";
        case Op::Smulwy: return "smulw"; case Op::Smlawy: return "smlaw"; case Op::Smlalxy: return "smlal";
        case Op::Smuad: return "smuad"; case Op::Smusd: return "smusd"; case Op::Smlad: return "smlad";
        case Op::Smlsd: return "smlsd"; case Op::Smlald: return "smlald"; case Op::Smlsld: return "smlsld";
        case Op::Smmul: return "smmul"; case Op::Smmla: return "smmla"; case Op::Smmls: return "smmls";
        case Op::Qadd: return "qadd"; case Op::Qsub: return "qsub"; case Op::Qdadd: return "qdadd";
        case Op::Qdsub: return "qdsub"; case Op::Ssat: return "ssat"; case Op::Usat: return "usat";
        case Op::Ssat16: return "ssat16"; case Op::Usat16: return "usat16"; case Op::Parallel: return "parallel";
        case Op::Clz: return "clz"; case Op::Rev: return "rev"; case Op::Rev16: return "rev16";
        case Op::Revsh: return "revsh"; case Op::Rbit: return "rbit"; case Op::Sel: return "sel";
        case Op::Usad8: return "usad8"; case Op::Usada8: return "usada8"; case Op::Pkhbt: return "pkhbt";
        case Op::Pkhtb: return "pkhtb"; case Op::Sxtb: return "sxtb"; case Op::Sxth: return "sxth";
        case Op::Sxtb16: return "sxtb16"; case Op::Uxtb: return "uxtb"; case Op::Uxth: return "uxth";
        case Op::Uxtb16: return "uxtb16"; case Op::Bfc: return "bfc"; case Op::Bfi: return "bfi";
        case Op::Sbfx: return "sbfx"; case Op::Ubfx: return "ubfx";
        case Op::B: return "b"; case Op::Bl: return "bl"; case Op::BlxImm: return "blx"; case Op::Bx: return "bx";
        case Op::BlxReg: return "blx"; case Op::Cbz: return "cbz"; case Op::Cbnz: return "cbnz";
        case Op::Tbb: return "tbb"; case Op::Tbh: return "tbh"; case Op::It: return "it";
        case Op::Ldr: return "ldr"; case Op::Ldrb: return "ldrb"; case Op::Ldrh: return "ldrh";
        case Op::Ldrsb: return "ldrsb"; case Op::Ldrsh: return "ldrsh"; case Op::Ldrd: return "ldrd";
        case Op::Str: return "str"; case Op::Strb: return "strb"; case Op::Strh: return "strh";
        case Op::Strd: return "strd"; case Op::Ldm: return "ldm"; case Op::Stm: return "stm";
        case Op::Ldrex: return "ldrex"; case Op::Ldrexb: return "ldrexb"; case Op::Ldrexh: return "ldrexh";
        case Op::Ldrexd: return "ldrexd"; case Op::Strex: return "strex"; case Op::Strexb: return "strexb";
        case Op::Strexh: return "strexh"; case Op::Strexd: return "strexd"; case Op::Clrex: return "clrex";
        case Op::Swp: return "swp"; case Op::Swpb: return "swpb"; case Op::Pld: return "pld"; case Op::Pli: return "pli";
        case Op::Mrs: return "mrs"; case Op::Msr: return "msr"; case Op::Cps: return "cps"; case Op::Srs: return "srs";
        case Op::Rfe: return "rfe"; case Op::Setend: return "setend"; case Op::Svc: return "svc";
        case Op::Bkpt: return "bkpt"; case Op::Smc: return "smc"; case Op::Nop: return "nop";
        case Op::Yield: return "yield"; case Op::Wfe: return "wfe"; case Op::Wfi: return "wfi"; case Op::Sev: return "sev";
        case Op::Dmb: return "dmb"; case Op::Dsb: return "dsb"; case Op::Isb: return "isb";
        case Op::Mcr: return "mcr"; case Op::Mrc: return "mrc"; case Op::Mcrr: return "mcrr"; case Op::Mrrc: return "mrrc";
        case Op::VLdr: return "vldr"; case Op::VStr: return "vstr"; case Op::VLdm: return "vldm";
        case Op::VStm: return "vstm"; case Op::VMovCoreS: return "vmov"; case Op::VMovCoreD: return "vmov";
        case Op::VMovCore2S: return "vmov"; case Op::VMovCoreScalar: return "vmov";
        case Op::VMovScalarCore: return "vmov"; case Op::VMrs: return "vmrs"; case Op::VMsr: return "vmsr";
        case Op::VMla: return "vmla"; case Op::VMls: return "vmls"; case Op::VNmla: return "vnmla";
        case Op::VNmls: return "vnmls"; case Op::VNmul: return "vnmul"; case Op::VMul: return "vmul";
        case Op::VAdd: return "vadd"; case Op::VSub: return "vsub"; case Op::VDiv: return "vdiv";
        case Op::VMovImm: return "vmov"; case Op::VMovReg: return "vmov"; case Op::VAbs: return "vabs";
        case Op::VNeg: return "vneg"; case Op::VSqrt: return "vsqrt"; case Op::VCmp: return "vcmp";
        case Op::VCmpe: return "vcmpe"; case Op::VCvtFF: return "vcvt"; case Op::VCvtToFloat: return "vcvt";
        case Op::VCvtToInt: return "vcvt"; case Op::VCvtFixed: return "vcvt"; case Op::VCvtHalf: return "vcvt";
        case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift:
        case Op::NeonMisc: case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl: case Op::NeonDup:
        case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll:
            return "neon";
        case Op::Count_: return "?";
    }
    return "?";
}

const char* neon_name(NeonOp op) {
    switch (op) {
        case NeonOp::Vhadd: return "vhadd"; case NeonOp::Vqadd: return "vqadd"; case NeonOp::Vrhadd: return "vrhadd";
        case NeonOp::Vand: return "vand"; case NeonOp::Vbic: return "vbic"; case NeonOp::Vorr: return "vorr";
        case NeonOp::Vorn: return "vorn"; case NeonOp::Veor: return "veor"; case NeonOp::Vbsl: return "vbsl";
        case NeonOp::Vbit: return "vbit"; case NeonOp::Vbif: return "vbif"; case NeonOp::Vhsub: return "vhsub";
        case NeonOp::Vqsub: return "vqsub"; case NeonOp::Vcgt: return "vcgt"; case NeonOp::Vcge: return "vcge";
        case NeonOp::Vshl: return "vshl"; case NeonOp::Vqshl: return "vqshl"; case NeonOp::Vrshl: return "vrshl";
        case NeonOp::Vqrshl: return "vqrshl"; case NeonOp::Vmax: return "vmax"; case NeonOp::Vmin: return "vmin";
        case NeonOp::Vabd: return "vabd"; case NeonOp::Vaba: return "vaba"; case NeonOp::Vadd: return "vadd";
        case NeonOp::Vsub: return "vsub"; case NeonOp::Vtst: return "vtst"; case NeonOp::Vceq: return "vceq";
        case NeonOp::Vmla: return "vmla"; case NeonOp::Vmls: return "vmls"; case NeonOp::Vmul: return "vmul";
        case NeonOp::Vmulp: return "vmul.p"; case NeonOp::Vpmax: return "vpmax"; case NeonOp::Vpmin: return "vpmin";
        case NeonOp::Vqdmulh: return "vqdmulh"; case NeonOp::Vqrdmulh: return "vqrdmulh";
        case NeonOp::Vpadd: return "vpadd"; case NeonOp::VaddF: return "vadd.f"; case NeonOp::VsubF: return "vsub.f";
        case NeonOp::VpaddF: return "vpadd.f"; case NeonOp::VabdF: return "vabd.f"; case NeonOp::VmlaF: return "vmla.f";
        case NeonOp::VmlsF: return "vmls.f"; case NeonOp::VmulF: return "vmul.f"; case NeonOp::VceqF: return "vceq.f";
        case NeonOp::VcgeF: return "vcge.f"; case NeonOp::VcgtF: return "vcgt.f"; case NeonOp::VacgeF: return "vacge.f";
        case NeonOp::VacgtF: return "vacgt.f"; case NeonOp::VmaxF: return "vmax.f"; case NeonOp::VminF: return "vmin.f";
        case NeonOp::VpmaxF: return "vpmax.f"; case NeonOp::VpminF: return "vpmin.f";
        case NeonOp::VrecpsF: return "vrecps.f"; case NeonOp::VrsqrtsF: return "vrsqrts.f";
        case NeonOp::Vaddl: return "vaddl"; case NeonOp::Vaddw: return "vaddw"; case NeonOp::Vsubl: return "vsubl";
        case NeonOp::Vsubw: return "vsubw"; case NeonOp::Vaddhn: return "vaddhn"; case NeonOp::Vraddhn: return "vraddhn";
        case NeonOp::Vabal: return "vabal"; case NeonOp::Vsubhn: return "vsubhn"; case NeonOp::Vrsubhn: return "vrsubhn";
        case NeonOp::Vabdl: return "vabdl"; case NeonOp::Vmlal: return "vmlal"; case NeonOp::Vmlsl: return "vmlsl";
        case NeonOp::Vqdmlal: return "vqdmlal"; case NeonOp::Vqdmlsl: return "vqdmlsl"; case NeonOp::Vmull: return "vmull";
        case NeonOp::Vqdmull: return "vqdmull"; case NeonOp::Vmullp: return "vmull.p";
        case NeonOp::VmlaS: return "vmla"; case NeonOp::VmlsS: return "vmls"; case NeonOp::VmlalS: return "vmlal";
        case NeonOp::VmlslS: return "vmlsl"; case NeonOp::VqdmlalS: return "vqdmlal"; case NeonOp::VqdmlslS: return "vqdmlsl";
        case NeonOp::VmulS: return "vmul"; case NeonOp::VmullS: return "vmull"; case NeonOp::VqdmullS: return "vqdmull";
        case NeonOp::VqdmulhS: return "vqdmulh"; case NeonOp::VqrdmulhS: return "vqrdmulh";
        case NeonOp::VmlaSF: return "vmla.f"; case NeonOp::VmlsSF: return "vmls.f"; case NeonOp::VmulSF: return "vmul.f";
        case NeonOp::Vshr: return "vshr"; case NeonOp::Vsra: return "vsra"; case NeonOp::Vrshr: return "vrshr";
        case NeonOp::Vrsra: return "vrsra"; case NeonOp::Vsri: return "vsri"; case NeonOp::VshlI: return "vshl";
        case NeonOp::Vsli: return "vsli"; case NeonOp::Vqshlu: return "vqshlu"; case NeonOp::VqshlI: return "vqshl";
        case NeonOp::Vshrn: return "vshrn"; case NeonOp::Vrshrn: return "vrshrn"; case NeonOp::Vqshrn: return "vqshrn";
        case NeonOp::Vqrshrn: return "vqrshrn"; case NeonOp::Vqshrun: return "vqshrun";
        case NeonOp::Vqrshrun: return "vqrshrun"; case NeonOp::Vshll: return "vshll";
        case NeonOp::VcvtFixedToF: return "vcvt.f32.x"; case NeonOp::VcvtFToFixed: return "vcvt.x.f32";
        case NeonOp::Vrev64: return "vrev64"; case NeonOp::Vrev32: return "vrev32"; case NeonOp::Vrev16: return "vrev16";
        case NeonOp::Vpaddl: return "vpaddl"; case NeonOp::Vcls: return "vcls"; case NeonOp::Vclz: return "vclz";
        case NeonOp::Vcnt: return "vcnt"; case NeonOp::Vmvn: return "vmvn"; case NeonOp::Vpadal: return "vpadal";
        case NeonOp::Vqabs: return "vqabs"; case NeonOp::Vqneg: return "vqneg"; case NeonOp::Vcgt0: return "vcgt #0";
        case NeonOp::Vcge0: return "vcge #0"; case NeonOp::Vceq0: return "vceq #0"; case NeonOp::Vcle0: return "vcle #0";
        case NeonOp::Vclt0: return "vclt #0"; case NeonOp::Vabs: return "vabs"; case NeonOp::Vneg: return "vneg";
        case NeonOp::Vcgt0F: return "vcgt.f #0"; case NeonOp::Vcge0F: return "vcge.f #0";
        case NeonOp::Vceq0F: return "vceq.f #0"; case NeonOp::Vcle0F: return "vcle.f #0";
        case NeonOp::Vclt0F: return "vclt.f #0"; case NeonOp::VabsF: return "vabs.f"; case NeonOp::VnegF: return "vneg.f";
        case NeonOp::Vswp: return "vswp"; case NeonOp::Vtrn: return "vtrn"; case NeonOp::Vuzp: return "vuzp";
        case NeonOp::Vzip: return "vzip"; case NeonOp::Vmovn: return "vmovn"; case NeonOp::Vqmovun: return "vqmovun";
        case NeonOp::Vqmovn: return "vqmovn"; case NeonOp::VshllMax: return "vshll";
        case NeonOp::VcvtF16ToF32: return "vcvt.f32.f16"; case NeonOp::VcvtF32ToF16: return "vcvt.f16.f32";
        case NeonOp::Vrecpe: return "vrecpe.u32"; case NeonOp::Vrsqrte: return "vrsqrte.u32";
        case NeonOp::VrecpeF: return "vrecpe.f32"; case NeonOp::VrsqrteF: return "vrsqrte.f32";
        case NeonOp::VcvtFToS: return "vcvt.s32.f32"; case NeonOp::VcvtFToU: return "vcvt.u32.f32";
        case NeonOp::VcvtSToF: return "vcvt.f32.s32"; case NeonOp::VcvtUToF: return "vcvt.f32.u32";
        case NeonOp::VmovI: return "vmov"; case NeonOp::VorrI: return "vorr"; case NeonOp::VmvnI: return "vmvn";
        case NeonOp::VbicI: return "vbic"; case NeonOp::Vext: return "vext"; case NeonOp::Vtbl: return "vtbl";
        case NeonOp::Vtbx: return "vtbx"; case NeonOp::VdupScalar: return "vdup"; case NeonOp::VdupCore: return "vdup";
        case NeonOp::Vld: return "vld"; case NeonOp::Vst: return "vst"; case NeonOp::Count_: return "?";
    }
    return "?";
}

std::string vreg(const Insn& in, unsigned r) {
    return (in.has(flag::kDouble) ? "d" : "s") + std::to_string(r);
}

std::string simd_reg(const Insn& in, unsigned r) {
    return in.has(flag::kQuad) ? "q" + std::to_string(r / 2) : "d" + std::to_string(r);
}

}  // namespace

bool ends_block(const Insn& in) {
    switch (in.op) {
        case Op::B: case Op::Bl: case Op::BlxImm: case Op::Bx: case Op::BlxReg: case Op::Cbz: case Op::Cbnz:
        case Op::Tbb: case Op::Tbh: case Op::It:
        case Op::Msr: case Op::Cps: case Op::Srs: case Op::Rfe: case Op::Setend: case Op::Svc: case Op::Bkpt:
        case Op::Smc: case Op::Wfe: case Op::Wfi: case Op::Sev: case Op::Yield: case Op::Isb:
        case Op::Mcr: case Op::Mcrr: case Op::VMsr: case Op::Undefined:
        case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh: case Op::Ldrexd:
        case Op::Strex: case Op::Strexb: case Op::Strexh: case Op::Strexd:
            return true;
        case Op::Ldm:
            return (in.reglist & 0x8000) != 0;
        case Op::Ldr:
            return in.rd == 15;
        // An ALU write to the PC.
        case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc:
        case Op::Rsc: case Op::Orr: case Op::Mov: case Op::Bic: case Op::Mvn: case Op::Orn:
            return in.rd == 15;
        case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Movw: case Op::Movt:
        case Op::Mul: case Op::Mla: case Op::Mls: case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal:
        case Op::Umaal: case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy:
        case Op::Smuad: case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smlald: case Op::Smlsld:
        case Op::Smmul: case Op::Smmla: case Op::Smmls: case Op::Qadd: case Op::Qsub: case Op::Qdadd:
        case Op::Qdsub: case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16: case Op::Parallel:
        case Op::Clz: case Op::Rev: case Op::Rev16: case Op::Revsh: case Op::Rbit: case Op::Sel: case Op::Usad8:
        case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb: case Op::Sxth: case Op::Sxtb16:
        case Op::Uxtb: case Op::Uxth: case Op::Uxtb16: case Op::Bfc: case Op::Bfi: case Op::Sbfx: case Op::Ubfx:
        case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Ldrd: case Op::Str: case Op::Strb:
        case Op::Strh: case Op::Strd: case Op::Stm: case Op::Clrex: case Op::Swp: case Op::Swpb: case Op::Pld:
        case Op::Pli: case Op::Mrs: case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Mrc: case Op::Mrrc:
        case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm: case Op::VMovCoreS: case Op::VMovCoreD:
        case Op::VMovCore2S: case Op::VMovCoreScalar: case Op::VMovScalarCore: case Op::VMrs: case Op::VMla:
        case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd: case Op::VSub:
        case Op::VDiv: case Op::VMovImm: case Op::VMovReg: case Op::VAbs: case Op::VNeg: case Op::VSqrt:
        case Op::VCmp: case Op::VCmpe: case Op::VCvtFF: case Op::VCvtToFloat: case Op::VCvtToInt:
        case Op::VCvtFixed: case Op::VCvtHalf: case Op::NeonThreeSame: case Op::NeonThreeDiff:
        case Op::NeonScalar: case Op::NeonShift: case Op::NeonMisc: case Op::NeonImm: case Op::NeonExt:
        case Op::NeonTbl: case Op::NeonDup: case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll:
        case Op::Count_:
            return false;
    }
    return true;
}

std::string disassemble(const Insn& in, uint32_t pc) {
    const bool thumb = in.has(flag::kThumb);
    const uint32_t pc_read = pc + (thumb ? 4 : 8);
    std::string m = name(in.op);
    const std::string c = in.cond < 14 ? kCond[in.cond] : "";
    const std::string s = in.has(flag::kS) ? "s" : "";
    switch (in.op) {
        case Op::Undefined: {
            char b[32];
            std::snprintf(b, sizeof b, "udf (0x%08x)", in.word);
            return b;
        }
        case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc:
        case Op::Rsc: case Op::Orr: case Op::Bic: case Op::Orn:
            if (in.has(flag::kAlignPc)) {
                return "adr" + c + " " + reg(in.rd) + ", " + hex(((pc_read & ~3u) + (in.op == Op::Sub ? -in.imm : in.imm)));
            }
            return m + s + c + " " + reg(in.rd) + ", " + reg(in.rn) + ", " + op2(in);
        case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn:
            return m + c + " " + reg(in.rn) + ", " + op2(in);
        case Op::Mov: case Op::Mvn:
            return m + s + c + " " + reg(in.rd) + ", " + op2(in);
        case Op::Movw: case Op::Movt:
            return m + c + " " + reg(in.rd) + ", #" + hex(in.imm);
        case Op::B: case Op::Bl: {
            return m + c + " " + hex(pc_read + in.imm);
        }
        case Op::BlxImm:
            return m + " " + hex(((thumb ? pc_read & ~3u : pc_read)) + in.imm);
        case Op::Cbz: case Op::Cbnz:
            return m + " " + reg(in.rn) + ", " + hex(pc_read + in.imm);
        case Op::Bx: case Op::BlxReg:
            return m + c + " " + reg(in.rm);
        case Op::Tbb: case Op::Tbh:
            return m + " [" + reg(in.rn) + ", " + reg(in.rm) + (in.op == Op::Tbh ? ", lsl #1]" : "]");
        case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Str: case Op::Strb:
        case Op::Strh:
            if (in.has(flag::kAlignPc)) {
                const uint32_t base = pc_read & ~3u;
                return m + c + " " + reg(in.rd) + ", [pc] ; " + hex(in.has(flag::kU) ? base + in.imm : base - in.imm);
            }
            return m + (in.has(flag::kUser) ? "t" : "") + c + " " + reg(in.rd) + ", " + address(in);
        case Op::Ldrd: case Op::Strd:
            return m + c + " " + reg(in.rd) + ", " + reg(in.ra) + ", " + address(in);
        case Op::Ldm: case Op::Stm: {
            const char* mode = in.has(flag::kU) ? (in.has(flag::kP) ? "ib" : "") : (in.has(flag::kP) ? "db" : "da");
            return m + mode + c + " " + reg(in.rn) + (in.has(flag::kW) ? "!" : "") + ", " + reglist(in.reglist) +
                   (in.has(flag::kUser) || in.has(flag::kReturn) ? "^" : "");
        }
        case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh:
            return m + c + " " + reg(in.rd) + ", [" + reg(in.rn) + "]";
        case Op::Ldrexd:
            return m + c + " " + reg(in.rd) + ", " + reg(in.ra) + ", [" + reg(in.rn) + "]";
        case Op::Strex: case Op::Strexb: case Op::Strexh:
            return m + c + " " + reg(in.rd) + ", " + reg(in.rm) + ", [" + reg(in.rn) + "]";
        case Op::Strexd:
            return m + c + " " + reg(in.rd) + ", " + reg(in.rm) + ", " + reg(in.ra) + ", [" + reg(in.rn) + "]";
        case Op::Mrs:
            return m + c + " " + reg(in.rd) + (in.has(flag::kSpsr) ? ", spsr" : ", cpsr");
        case Op::Msr:
            return m + c + (in.has(flag::kSpsr) ? " spsr_" : " cpsr_") + std::to_string(in.imm2) + ", " +
                   (in.has(flag::kImm) ? "#" + hex(in.imm) : reg(in.rn));
        case Op::Svc: case Op::Bkpt: case Op::Smc:
            return m + c + " #" + hex(in.imm);
        case Op::Mcr: case Op::Mrc: {
            char b[96];
            std::snprintf(b, sizeof b, "%s%s p%u, %u, %s, c%u, c%u, %u", m.c_str(), c.c_str(), (in.imm >> 16) & 15,
                          in.imm & 7, reg(in.rd).c_str(), (in.imm >> 4) & 15, (in.imm >> 8) & 15, (in.imm >> 12) & 7);
            return b;
        }
        case Op::Mcrr: case Op::Mrrc: {
            char b[96];
            std::snprintf(b, sizeof b, "%s%s p%u, %u, %s, %s, c%u", m.c_str(), c.c_str(), (in.imm >> 16) & 15,
                          in.imm & 15, reg(in.rd).c_str(), reg(in.ra).c_str(), (in.imm >> 8) & 15);
            return b;
        }
        case Op::Mul: case Op::Mla: case Op::Mls:
            return m + s + c + " " + reg(in.rd) + ", " + reg(in.rn) + ", " + reg(in.rm) +
                   (in.op == Op::Mul ? "" : ", " + reg(in.ra));
        case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal:
            return m + s + c + " " + reg(in.ra) + ", " + reg(in.rd) + ", " + reg(in.rn) + ", " + reg(in.rm);
        case Op::It:
            return "it " + std::string(kCond[(in.reglist >> 4) & 0xF]);
        case Op::VLdr: case Op::VStr:
            return m + c + " " + vreg(in, in.rd) + ", [" + reg(in.rn) + ", #" + (in.has(flag::kU) ? "" : "-") +
                   hex(in.imm) + "]";
        case Op::VLdm: case Op::VStm:
            return m + (in.has(flag::kP) ? "db" : "ia") + c + " " + reg(in.rn) + (in.has(flag::kW) ? "!" : "") +
                   ", {" + vreg(in, in.rd) + "-" + vreg(in, in.rd + in.reglist - 1u) + "}";
        case Op::VMla: case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd:
        case Op::VSub: case Op::VDiv:
            return m + c + (in.has(flag::kDouble) ? ".f64 " : ".f32 ") + vreg(in, in.rd) + ", " + vreg(in, in.rn) +
                   ", " + vreg(in, in.rm);
        case Op::VMovReg: case Op::VAbs: case Op::VNeg: case Op::VSqrt: case Op::VCmp: case Op::VCmpe:
            return m + c + (in.has(flag::kDouble) ? ".f64 " : ".f32 ") + vreg(in, in.rd) + ", " +
                   (in.has(flag::kCompareZero) ? "#0" : vreg(in, in.rm));
        case Op::VMrs:
            return "vmrs" + c + " " + (in.rd == 15 ? std::string("APSR_nzcv") : reg(in.rd)) + ", fpscr";
        case Op::VMsr:
            return "vmsr" + c + " fpscr, " + reg(in.rd);
        case Op::VMovCoreS: {
            const std::string sn = "s" + std::to_string(in.rn);
            return m + c + " " + (in.has(flag::kToCore) ? reg(in.rd) + ", " + sn : sn + ", " + reg(in.rd));
        }
        case Op::VMovCoreD: {
            const std::string core = reg(in.rd) + ", " + reg(in.ra), dm = "d" + std::to_string(in.rm);
            return m + c + " " + (in.has(flag::kToCore) ? core + ", " + dm : dm + ", " + core);
        }
        case Op::VMovCore2S: {
            const std::string core = reg(in.rd) + ", " + reg(in.ra);
            const std::string ss = "s" + std::to_string(in.rm) + ", s" + std::to_string(in.rm + 1u);
            return m + c + " " + (in.has(flag::kToCore) ? core + ", " + ss : ss + ", " + core);
        }
        case Op::VMovCoreScalar:
            return m + c + "." + std::to_string(in.size * 8) + " d" + std::to_string(in.rn) + "[" +
                   std::to_string(in.imm) + "], " + reg(in.rd);
        case Op::VMovScalarCore: {
            const std::string type = in.size == 4 ? "" : (in.has(flag::kUnsigned) ? "u" : "s");
            return m + c + "." + type + std::to_string(in.size * 8) + " " + reg(in.rd) + ", d" + std::to_string(in.rn) +
                   "[" + std::to_string(in.imm) + "]";
        }
        case Op::VMovImm: {
            char b[48];
            const double v = in.has(flag::kDouble) ? std::bit_cast<double>(uint64_t(in.imm) << 32)
                                                   : double(std::bit_cast<float>(in.imm2));
            std::snprintf(b, sizeof b, "#%g", v);
            return m + c + (in.has(flag::kDouble) ? ".f64 " : ".f32 ") + vreg(in, in.rd) + ", " + b;
        }
        case Op::VCvtFF:
            // flag::kDouble names the source's precision
            return m + c + (in.has(flag::kDouble) ? ".f32.f64 s" : ".f64.f32 d") + std::to_string(in.rd) + ", " +
                   vreg(in, in.rm);
        case Op::VCvtToFloat:
            return m + c + (in.has(flag::kDouble) ? ".f64" : ".f32") + (in.has(flag::kUnsigned) ? ".u32 " : ".s32 ") +
                   vreg(in, in.rd) + ", s" + std::to_string(in.rm);
        case Op::VCvtToInt:
            return m + (in.has(flag::kRoundZero) ? "" : "r") + c + (in.has(flag::kUnsigned) ? ".u32" : ".s32") +
                   (in.has(flag::kDouble) ? ".f64 s" : ".f32 s") + std::to_string(in.rd) + ", " + vreg(in, in.rm);
        case Op::VCvtFixed: {
            const std::string fixed = (in.has(flag::kUnsigned) ? ".u" : ".s") + std::to_string(in.size * 8);
            const std::string fl = in.has(flag::kDouble) ? ".f64" : ".f32";
            return m + c + (in.has(flag::kToFixed) ? fixed + fl : fl + fixed) + " " + vreg(in, in.rd) + ", " +
                   vreg(in, in.rd) + ", #" + std::to_string(in.imm2);
        }
        case Op::VCvtHalf:
            return m + (in.has(flag::kTop) ? "t" : "b") + c + (in.has(flag::kToHalf) ? ".f16.f32 s" : ".f32.f16 s") +
                   std::to_string(in.rd) + ", s" + std::to_string(in.rm);
        case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift: case Op::NeonMisc:
        case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl: case Op::NeonDup: {
            const auto op = static_cast<NeonOp>(in.sub);
            return std::string(neon_name(op)) + "." + std::to_string(in.size * 8) + " " + simd_reg(in, in.rd) + ", " +
                   simd_reg(in, in.rn) + ", " + simd_reg(in, in.rm);
        }
        case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll: {
            const auto op = static_cast<NeonOp>(in.sub);
            return std::string(neon_name(op)) + std::to_string(in.imm & 0xF) + "." + std::to_string(in.size * 8) +
                   " {d" + std::to_string(in.rd) + "...}, [" + reg(in.rn) + "]" +
                   (in.rm == 13 ? "!" : in.rm == 15 ? "" : ", " + reg(in.rm));
        }
        // The rest read well enough as "op rd, rn, rm".
        case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy: case Op::Smuad:
        case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smlald: case Op::Smlsld: case Op::Smmul:
        case Op::Smmla: case Op::Smmls: case Op::Qadd: case Op::Qsub: case Op::Qdadd: case Op::Qdsub:
        case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16: case Op::Parallel: case Op::Clz:
        case Op::Rev: case Op::Rev16: case Op::Revsh: case Op::Rbit: case Op::Sel: case Op::Usad8:
        case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb: case Op::Sxth: case Op::Sxtb16:
        case Op::Uxtb: case Op::Uxth: case Op::Uxtb16: case Op::Bfc: case Op::Bfi: case Op::Sbfx: case Op::Ubfx:
        case Op::Clrex: case Op::Swp: case Op::Swpb: case Op::Pld: case Op::Pli: case Op::Cps: case Op::Srs:
        case Op::Rfe: case Op::Setend: case Op::Nop: case Op::Yield: case Op::Wfe: case Op::Wfi: case Op::Sev:
        case Op::Dmb: case Op::Dsb: case Op::Isb: case Op::Count_:
            break;
    }
    return m + s + c + " " + reg(in.rd) + ", " + reg(in.rn) + ", " + reg(in.rm);
}

}  // namespace sim::armv7
