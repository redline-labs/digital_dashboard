// ends_block() and the disassembler. The text follows the ARM ARM's unified syntax closely enough to read against an
// objdump listing; it is for people (the debugger, test failures), and nothing parses it.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>

#include "armv7/isa.h"
#include "armv7/neon.h"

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

std::string hex(uint64_t v) {
    return std::format("{:#x}", v);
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

std::string vreg(const Insn& in, unsigned r) {
    return (in.has(flag::kDouble) ? "d" : "s") + std::to_string(r);
}

// What a transfer moves, from register `first`: {d0-d3}, or {d0, d2} with others between
std::string list_of(char kind, unsigned first, unsigned count, unsigned apart = 1, const std::string& element = "") {
    std::string out = "{";
    for (unsigned k = 0; k < count; ++k) {
        out += (k == 0 ? "" : ", ") + std::string(1, kind) + std::to_string((first + k * apart) & 31) + element;
    }
    return out + "}";
}

std::string simd_register(unsigned n, unsigned bytes) {
    return bytes == 16 ? "q" + std::to_string(n / 2) : "d" + std::to_string(n);
}
// .i32, .u8, and so on: of what is twice as long in the source than in the result, the source's
std::string simd_type(const Insn& in, const neon::Operation& what) {
    using neon::Form;
    using neon::Kind;
    const bool narrows =
        what.form == Form::Narrow || what.form == Form::NarrowShift || what.form == Form::NarrowUnary;
    const std::string bits = std::to_string(in.size * (narrows ? 16 : 8));
    switch (what.kind) {
        case Kind::Bits: return "." + bits;
        case Kind::Integer: return ".i" + bits;
        case Kind::Either: return (in.has(flag::kUnsigned) ? ".u" : ".s") + bits;
        case Kind::Signed: return ".s" + bits;
        case Kind::Float: return ".f" + bits;
        case Kind::Polynomial: return ".p" + bits;
        case Kind::Named: break;
    }
    return "";
}
// By the instruction's cmode, which says how long an element is, too: all of them are the same.
std::string immediate(const Insn& in, const std::string& d) {
    const uint32_t cmode = in.word >> 8 & 0xF;
    const uint64_t all = uint64_t{in.imm2} << 32 | in.imm;
    if (cmode == 0xF) {
        return std::format(".f32 {}, #{}", d, std::bit_cast<float>(in.imm));
    }
    const unsigned bits = cmode == 0xE ? ((in.word & 0x20) != 0 ? 64 : 8) : (cmode & 0xC) == 8 ? 16 : 32;
    return std::format(".i{} {}, #{:#x}", bits, d, all & (~uint64_t{0} >> (64 - bits)));
}
std::string simd(const Insn& in) {
    using neon::Form;
    const auto op = NeonOp(in.sub);
    const neon::Operation what = neon::operation(op);
    const neon::Lengths bytes = neon::lengths(in);
    const std::string d = simd_register(in.rd, bytes.d);
    const std::string n = ", " + simd_register(in.rn, bytes.n);
    const std::string m = ", " + simd_register(in.rm, bytes.m);
    const std::string number = ", #" + std::to_string(neon::number(in));
    const std::string element = "[" + std::to_string(in.imm) + "]";
    const bool bitwise = op >= NeonOp::Vand && op <= NeonOp::Vbif;
    const std::string start = std::string(what.name) + (bitwise || op == NeonOp::Vmvn || op == NeonOp::Vswp
                                                            ? "" : simd_type(in, what)) +
                              (op == NeonOp::VcvtFToFixed ? ".f32 " : " ");
    switch (what.form) {
        case Form::Same: case Form::Long: case Form::Wide: case Form::Narrow:
            return op == NeonOp::Vorr && in.rn == in.rm ? "vmov " + d + m : start + d + n + m;
        case Form::Reversed: return start + d + m + n;
        case Form::Scalar: case Form::LongScalar: return start + d + n + ", d" + std::to_string(in.rm) + element;
        case Form::Shift: case Form::LongShift: case Form::NarrowShift:
            return op == NeonOp::Vshll && in.imm2 == 0 ? "vmovl" + simd_type(in, what) + " " + d + m
                                                       : start + d + m + number;
        case Form::Unary: case Form::LongUnary: case Form::NarrowUnary: case Form::Exchange: return start + d + m;
        case Form::WithZero: return start + d + m + ", #0";
        case Form::Extract: return "vext.8 " + d + n + m + number;
        case Form::Table: return std::string(what.name) + ".8 " + d + ", " + list_of('d', in.rn, in.imm) + m;
        case Form::Immediate: return std::string(what.name) + immediate(in, d);
        case Form::Repeat:
            return op == NeonOp::VdupCore ? start + simd_register(in.rn, bytes.d) + ", " + reg(in.rd)
                                          : start + d + ", d" + std::to_string(in.rm) + element;
        case Form::Structure: break;
    }
    return "?";
}
std::string structures(const Insn& in) {
    const unsigned members = in.imm & 0xF;
    const unsigned count = in.imm >> 4 & 0xF;
    const unsigned apart = in.imm >> 8 & 0xF;
    const unsigned align = in.imm >> 16;
    std::string list;
    if (in.op == Op::NeonLdStMulti) {
        // (of two registers for each member they are all side by side)
        list = list_of('d', in.rd, members * count, count == 1 ? apart : 1);
    } else if (in.op == Op::NeonLdStLane) {
        list = list_of('d', in.rd, members, apart, "[" + std::to_string(in.imm >> 12 & 0xF) + "]");
    } else {
        list = members == 1 ? list_of('d', in.rd, count, 1, "[]") : list_of('d', in.rd, members, apart, "[]");
    }
    return std::string(neon::operation(NeonOp(in.sub)).name) + std::to_string(members) + "." +
           std::to_string(in.size * 8) + " " + list + ", [" + reg(in.rn) +
           (align != 0 ? ":" + std::to_string(8 * align) : "") + "]" +
           (in.rm == 13 ? "!" : in.rm == 15 ? "" : ", " + reg(in.rm));
}

const char* system_register(uint32_t n) {
    switch (n) {
        case 0: return "fpsid";
        case 1: return "fpscr";
        case 6: return "mvfr1";
        case 7: return "mvfr0";
        case 8: return "fpexc";
        default: return "?";
    }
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
            if (is_udf(in)) {
                std::snprintf(b, sizeof b, "udf #%u", udf_number(in));
            } else {
                std::snprintf(b, sizeof b, "undefined (0x%08x)", in.word);
            }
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
            if (in.has(flag::kAlignPc)) {
                const uint32_t base = pc_read & ~3u;
                return m + c + " " + vreg(in, in.rd) + ", [pc] ; " +
                       hex(in.has(flag::kU) ? base + in.imm : base - in.imm);
            }
            return m + c + " " + vreg(in, in.rd) + ", [" + reg(in.rn) + ", #" + (in.has(flag::kU) ? "" : "-") +
                   hex(in.imm) + "]";
        case Op::VLdm: case Op::VStm:
            return m + (in.has(flag::kP) ? "db" : "ia") + c + " " + reg(in.rn) + (in.has(flag::kW) ? "!" : "") +
                   ", {" + vreg(in, in.rd) + (in.reglist == 1 ? "" : "-" + vreg(in, in.rd + in.reglist - 1u)) + "}";
        case Op::VMla: case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd:
        case Op::VSub: case Op::VDiv:
            return m + c + (in.has(flag::kDouble) ? ".f64 " : ".f32 ") + vreg(in, in.rd) + ", " + vreg(in, in.rn) +
                   ", " + vreg(in, in.rm);
        case Op::VMovReg: case Op::VAbs: case Op::VNeg: case Op::VSqrt: case Op::VCmp: case Op::VCmpe:
            return m + c + (in.has(flag::kDouble) ? ".f64 " : ".f32 ") + vreg(in, in.rd) + ", " +
                   (in.has(flag::kCompareZero) ? "#0" : vreg(in, in.rm));
        case Op::VMrs:
            return "vmrs" + c + " " + (in.rd == 15 ? std::string("APSR_nzcv") : reg(in.rd)) + ", " +
                   system_register(in.imm);
        case Op::VMsr:
            return "vmsr" + c + " " + system_register(in.imm) + ", " + reg(in.rd);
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
        case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl: case Op::NeonDup:
            return simd(in);
        case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll: return structures(in);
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
