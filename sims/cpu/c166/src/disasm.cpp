#include <array>

#include <spdlog/fmt/fmt.h>

#include "c166/core.h"
#include "c166/isa.h"

namespace sim::c166 {

namespace {

std::string sfr_name(uint32_t address) {
    switch (address) {
        case sfr::kDpp0: return "DPP0";
        case sfr::kDpp0 + 2: return "DPP1";
        case sfr::kDpp0 + 4: return "DPP2";
        case sfr::kDpp3: return "DPP3";
        case sfr::kCsp: return "CSP";
        case sfr::kMdh: return "MDH";
        case sfr::kMdl: return "MDL";
        case sfr::kCp: return "CP";
        case sfr::kSp: return "SP";
        case sfr::kStkov: return "STKOV";
        case sfr::kStkun: return "STKUN";
        case sfr::kCpucon1: return "CPUCON1";
        case sfr::kCpucon2: return "CPUCON2";
        case sfr::kSpseg: return "SPSEG";
        case sfr::kMdc: return "MDC";
        case sfr::kPsw: return "PSW";
        case sfr::kVecseg: return "VECSEG";
        case sfr::kZeros: return "ZEROS";
        case sfr::kOnes: return "ONES";
        case sfr::kTfr: return "TFR";
        default: return fmt::format("{:04X}h", address);
    }
}

std::string register_name(uint8_t r, bool byte) {
    return byte ? fmt::format("R{}{}", (r & 1) != 0 ? 'H' : 'L', r >> 1) : fmt::format("R{}", r);
}

std::string text(const Operand& o, bool byte, bool ext_regs) {
    switch (o.mode) {
        case Mode::None: return "";
        case Mode::Reg: return register_name(o.r, byte);
        case Mode::Imm: return fmt::format("#{:X}h", o.v);
        case Mode::Mem: return fmt::format("{:04X}h", o.v);
        case Mode::Sfr: return sfr_name(sfr_address(o.v, ext_regs));
        case Mode::BitWord: return sfr_name(bit_word_address(o.v, ext_regs));
        case Mode::Ind: return fmt::format("[R{}]", o.r);
        case Mode::IndInc: return fmt::format("[R{}+]", o.r);
        case Mode::IndDec: return fmt::format("[-R{}]", o.r);
        case Mode::IndOff: return fmt::format("[R{} + #{:X}h]", o.r, o.v);
    }
    return "?";
}

const char* condition_name(uint8_t code) {
    static constexpr std::array<const char*, 20> kNames = {
        "cc_UC",  "cc_NET", "cc_Z",   "cc_NZ",  "cc_V",   "cc_NV",  "cc_N",     "cc_NN",    "cc_C",    "cc_NC",
        "cc_SGT", "cc_SLE", "cc_SLT", "cc_SGE", "cc_UGT", "cc_ULE", "cc_nusr0", "cc_nusr1", "cc_usr0", "cc_usr1"};
    return code < kNames.size() ? kNames[code] : "cc_?";
}

const char* mnemonic(Op op) {
    switch (op) {
        case Op::Illegal: return "???";
        case Op::Mac: return "Co...";
        case Op::Add: return "ADD";
        case Op::Addc: return "ADDC";
        case Op::Sub: return "SUB";
        case Op::Subc: return "SUBC";
        case Op::Cmp: return "CMP";
        case Op::Xor: return "XOR";
        case Op::And: return "AND";
        case Op::Or: return "OR";
        case Op::Mov: return "MOV";
        case Op::MovBz: return "MOVBZ";
        case Op::MovBs: return "MOVBS";
        case Op::Neg: return "NEG";
        case Op::Cpl: return "CPL";
        case Op::CmpAdd: return "CMP";
        case Op::Shl: return "SHL";
        case Op::Shr: return "SHR";
        case Op::Rol: return "ROL";
        case Op::Ror: return "ROR";
        case Op::Ashr: return "ASHR";
        case Op::Mul: return "MUL";
        case Op::Mulu: return "MULU";
        case Op::Div: return "DIV";
        case Op::Divu: return "DIVU";
        case Op::Divl: return "DIVL";
        case Op::Divlu: return "DIVLU";
        case Op::Prior: return "PRIOR";
        case Op::Bclr: return "BCLR";
        case Op::Bset: return "BSET";
        case Op::Bmov: return "BMOV";
        case Op::Bmovn: return "BMOVN";
        case Op::Band: return "BAND";
        case Op::Bor: return "BOR";
        case Op::Bxor: return "BXOR";
        case Op::Bcmp: return "BCMP";
        case Op::Bfld: return "BFLD";
        case Op::Jmpr: return "JMPR";
        case Op::Jmpa: return "JMPA";
        case Op::Jmpi: return "JMPI";
        case Op::Jmps: return "JMPS";
        case Op::Jb: return "JB";
        case Op::Jbc: return "JBC";
        case Op::Jnb: return "JNB";
        case Op::Jnbs: return "JNBS";
        case Op::Calla: return "CALLA";
        case Op::Calli: return "CALLI";
        case Op::Callr: return "CALLR";
        case Op::Calls: return "CALLS";
        case Op::Pcall: return "PCALL";
        case Op::Trap: return "TRAP";
        case Op::Ret: return "RET";
        case Op::Rets: return "RETS";
        case Op::Retp: return "RETP";
        case Op::Reti: return "RETI";
        case Op::Push: return "PUSH";
        case Op::Pop: return "POP";
        case Op::Scxt: return "SCXT";
        case Op::Ext: return "EXT";
        case Op::Nop: return "NOP";
        case Op::Idle: return "IDLE";
        case Op::Pwrdn: return "PWRDN";
        case Op::Srst: return "SRST";
        case Op::Srvwdt: return "SRVWDT";
        case Op::Diswdt: return "DISWDT";
        case Op::Enwdt: return "ENWDT";
        case Op::Einit: return "EINIT";
        case Op::Sbrk: return "SBRK";
    }
    return "?";
}

}  // namespace

std::string disassemble(const Insn& in, bool ext_regs) {
    const std::string name = std::string(mnemonic(in.op)) + (in.byte ? "B" : "");
    const std::string a = text(in.a, in.byte, ext_regs);
    // MOVBZ and MOVBS take a byte whatever they write
    const bool byte_source = in.byte || in.op == Op::MovBz || in.op == Op::MovBs;
    const std::string b = text(in.b, byte_source, ext_regs);
    switch (in.op) {
        case Op::CmpAdd: {
            const int step = int8_t(in.aux);
            return fmt::format("CMP{}{} {}, {}", step > 0 ? 'I' : 'D', step > 0 ? step : -step, a, b);
        }
        case Op::Bclr: case Op::Bset: return fmt::format("{} {}.{}", name, a, in.aux);
        case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp:
            return fmt::format("{} {}.{}, {}.{}", name, a, in.aux & 15, b, in.aux >> 4);
        case Op::Bfld: return fmt::format("{} {}, {}, #{:X}h", name, a, b, in.target);
        case Op::Jb: case Op::Jbc: case Op::Jnb: case Op::Jnbs:
            return fmt::format("{} {}.{}, {:04X}h", name, a, in.aux, in.target);
        case Op::Jmpr: case Op::Jmpa: case Op::Calla:
            return fmt::format("{} {}, {:04X}h", name, condition_name(in.cc), in.target);
        case Op::Jmpi: case Op::Calli: return fmt::format("{} {}, [{}]", name, condition_name(in.cc), b);
        case Op::Jmps: case Op::Calls: return fmt::format("{} {:02X}{:04X}h", name, in.segment, in.target);
        case Op::Callr: return fmt::format("{} {:04X}h", name, in.target);
        case Op::Pcall: return fmt::format("{} {}, {:04X}h", name, a, in.target);
        case Op::Trap: return fmt::format("{} #{:X}h", name, in.aux);
        case Op::Ext:
            if (in.ext == ExtKind::None) {
                return fmt::format("{} #{}", in.ext_regs ? "EXTR" : "ATOMIC", in.aux);
            }
            return fmt::format("EXT{}{} {}, #{}", in.ext == ExtKind::Page ? 'P' : 'S', in.ext_regs ? "R" : "", b, in.aux);
        case Op::Illegal: case Op::Mac: case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp:
        case Op::Xor: case Op::And: case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg: case Op::Cpl:
        case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu: case Op::Div:
        case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior: case Op::Ret: case Op::Rets: case Op::Retp:
        case Op::Reti: case Op::Push: case Op::Pop: case Op::Scxt: case Op::Nop: case Op::Idle: case Op::Pwrdn:
        case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt: case Op::Einit: case Op::Sbrk:
            break;
    }
    if (a.empty()) {
        return b.empty() ? name : name + " " + b;
    }
    return b.empty() ? name + " " + a : name + " " + a + ", " + b;
}

}  // namespace sim::c166
