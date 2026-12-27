#include "e200/isa.h"

#include <array>
#include <cstdio>
#include <string>

namespace sim::e200 {

bool ends_block(const Insn& in) {
    static constexpr Op kEnders[] = {
        Op::B,     Op::Bc,    Op::Bclr,  Op::Bcctr, Op::Sc,    Op::Tw,      Op::Twi,     Op::Mtmsr,
        Op::Wrtee, Op::Wrteei, Op::Rfi,  Op::Rfci,  Op::Rfdi,    Op::Rfmci,   Op::Wait,
        Op::Isync, Op::Tlbwe, Op::Tlbivax, Op::Tlbsync, Op::Illegal, Op::Count_,
    };
    if (in.op == Op::Mtspr) {
        // moves to LR, CTR and XER change nothing a block depends on
        return in.spr != 1 && in.spr != 8 && in.spr != 9;
    }
    for (Op op : kEnders) {
        if (in.op == op) {
            return true;
        }
    }
    return false;
}

namespace {

constexpr std::array<const char*, size_t(Op::Count_)> kNames = {
    "illegal",
    "addi", "addis", "addic", "addic.", "subfic", "mulli",
    "add", "addc", "adde", "addme", "addze", "subf", "subfc", "subfe", "subfme", "subfze", "neg",
    "mullw", "mulhw", "mulhwu", "divw", "divwu",
    "andi.", "andis.", "ori", "oris", "xori", "xoris",
    "and", "andc", "or", "orc", "xor", "nand", "nor", "eqv", "extsb", "extsh", "cntlzw",
    "rlwinm", "rlwnm", "rlwimi", "slw", "srw", "sraw", "srawi",
    "cmp", "cmpi", "cmpl", "cmpli",
    "b", "bc", "bclr", "bcctr",
    "mcrf", "crand", "crandc", "creqv", "crnand", "crnor", "cror", "crorc", "crxor", "mfcr", "mtcrf", "mcrxr",
    "isel",
    "lbz", "lbzu", "lbzx", "lbzux", "lhz", "lhzu", "lhzx", "lhzux", "lha", "lhau", "lhax", "lhaux",
    "lwz", "lwzu", "lwzx", "lwzux",
    "stb", "stbu", "stbx", "stbux", "sth", "sthu", "sthx", "sthux", "stw", "stwu", "stwx", "stwux",
    "lhbrx", "lwbrx", "sthbrx", "stwbrx", "lmw", "stmw", "lwarx", "stwcx.",
    "sc", "tw", "twi", "mfspr", "mtspr", "mfmsr", "mtmsr", "wrtee", "wrteei", "rfi", "rfci", "rfdi", "rfmci", "wait",
    "isync", "msync", "mbar", "dcache", "dcbz",
    "tlbwe", "tlbre", "tlbsx", "tlbivax", "tlbsync",
    "efsadd", "efssub", "efsmul", "efsdiv", "efsabs", "efsnabs", "efsneg",
    "efscmpgt", "efscmplt", "efscmpeq", "efststgt", "efststlt", "efststeq",
    "efscfsi", "efscfui", "efscfsf", "efscfuf", "efsctsi", "efsctui", "efsctsiz", "efsctuiz", "efsctsf", "efsctuf",
};

std::string hex(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%x", v);
    return buf;
}

std::string r(unsigned n) {
    return "r" + std::to_string(n);
}

}  // namespace

const char* mnemonic(const Insn& in) {
    const size_t n = size_t(in.op);
    return n < kNames.size() ? kNames[n] : "?";
}

std::string disassemble(const Insn& in, uint32_t pc) {
    std::string m = mnemonic(in);
    const bool rc = in.has(flag::kRc) && in.op != Op::AddicRc && in.op != Op::AndiRc && in.op != Op::AndisRc &&
                    in.op != Op::StwcxRc;
    if (in.has(flag::kOe)) {
        m += "o";
    }
    if (rc) {
        m += ".";
    }
    const std::string d = std::to_string(in.imm);
    switch (in.op) {
        case Op::Illegal:
        case Op::Count_:
            return ".long " + hex(in.word);
        case Op::Addi:
        case Op::Addis:
        case Op::Addic:
        case Op::AddicRc:
        case Op::Subfic:
        case Op::Mulli:
            return m + " " + r(in.d) + "," + r(in.a) + "," + d;
        case Op::AndiRc:
        case Op::AndisRc:
        case Op::Ori:
        case Op::Oris:
        case Op::Xori:
        case Op::Xoris:
            return m + " " + r(in.a) + "," + r(in.d) + "," + hex(uint32_t(in.imm));
        case Op::Add:
        case Op::Addc:
        case Op::Adde:
        case Op::Subf:
        case Op::Subfc:
        case Op::Subfe:
        case Op::Mullw:
        case Op::Mulhw:
        case Op::Mulhwu:
        case Op::Divw:
        case Op::Divwu:
            return m + " " + r(in.d) + "," + r(in.a) + "," + r(in.b);
        case Op::Addme:
        case Op::Addze:
        case Op::Subfme:
        case Op::Subfze:
        case Op::Neg:
            return m + " " + r(in.d) + "," + r(in.a);
        case Op::And:
        case Op::Andc:
        case Op::Or:
        case Op::Orc:
        case Op::Xor:
        case Op::Nand:
        case Op::Nor:
        case Op::Eqv:
        case Op::Slw:
        case Op::Srw:
        case Op::Sraw:
            return m + " " + r(in.a) + "," + r(in.d) + "," + r(in.b);
        case Op::Extsb:
        case Op::Extsh:
        case Op::Cntlzw:
            return m + " " + r(in.a) + "," + r(in.d);
        case Op::Srawi:
            return m + " " + r(in.a) + "," + r(in.d) + "," + std::to_string(in.b);
        case Op::Rlwinm:
        case Op::Rlwimi:
            return m + " " + r(in.a) + "," + r(in.d) + "," + std::to_string(in.b) + "," + std::to_string(in.c) + "," +
                   std::to_string(in.e);
        case Op::Rlwnm:
            return m + " " + r(in.a) + "," + r(in.d) + "," + r(in.b) + "," + std::to_string(in.c) + "," +
                   std::to_string(in.e);
        case Op::Cmp:
        case Op::Cmpl:
            return m + " cr" + std::to_string(in.d >> 2) + "," + r(in.a) + "," + r(in.b);
        case Op::Cmpi:
        case Op::Cmpli:
            return m + " cr" + std::to_string(in.d >> 2) + "," + r(in.a) + "," + d;
        case Op::B: {
            const uint32_t target = in.has(flag::kAa) ? uint32_t(in.imm) : pc + uint32_t(in.imm);
            return std::string(in.has(flag::kLk) ? "bl" : "b") + (in.has(flag::kAa) ? "a " : " ") + hex(target);
        }
        case Op::Bc: {
            const uint32_t target = in.has(flag::kAa) ? uint32_t(in.imm) : pc + uint32_t(in.imm);
            return std::string(in.has(flag::kLk) ? "bcl " : "bc ") + std::to_string(in.d) + "," +
                   std::to_string(in.a) + "," + hex(target);
        }
        case Op::Bclr:
        case Op::Bcctr:
            return m + (in.has(flag::kLk) ? "l " : " ") + std::to_string(in.d) + "," + std::to_string(in.a);
        case Op::Mcrf:
            return m + " cr" + std::to_string(in.d >> 2) + ",cr" + std::to_string(in.a >> 2);
        case Op::Crand:
        case Op::Crandc:
        case Op::Creqv:
        case Op::Crnand:
        case Op::Crnor:
        case Op::Cror:
        case Op::Crorc:
        case Op::Crxor:
            return m + " " + std::to_string(in.d) + "," + std::to_string(in.a) + "," + std::to_string(in.b);
        case Op::Mfcr:
        case Op::Mfmsr:
        case Op::Mtmsr:
        case Op::Wrtee:
            return m + " " + r(in.d);
        case Op::Mtcrf:
            return m + " " + hex(uint32_t(in.imm)) + "," + r(in.d);
        case Op::Mcrxr:
            return m + " cr" + std::to_string(in.d >> 2);
        case Op::Isel:
            return m + " " + r(in.d) + "," + r(in.a) + "," + r(in.b) + "," + std::to_string(in.c);
        case Op::Lbz:
        case Op::Lbzu:
        case Op::Lhz:
        case Op::Lhzu:
        case Op::Lha:
        case Op::Lhau:
        case Op::Lwz:
        case Op::Lwzu:
        case Op::Stb:
        case Op::Stbu:
        case Op::Sth:
        case Op::Sthu:
        case Op::Stw:
        case Op::Stwu:
        case Op::Lmw:
        case Op::Stmw:
            return m + " " + r(in.d) + "," + d + "(" + r(in.a) + ")";
        case Op::Lbzx:
        case Op::Lbzux:
        case Op::Lhzx:
        case Op::Lhzux:
        case Op::Lhax:
        case Op::Lhaux:
        case Op::Lwzx:
        case Op::Lwzux:
        case Op::Stbx:
        case Op::Stbux:
        case Op::Sthx:
        case Op::Sthux:
        case Op::Stwx:
        case Op::Stwux:
        case Op::Lhbrx:
        case Op::Lwbrx:
        case Op::Sthbrx:
        case Op::Stwbrx:
        case Op::Lwarx:
        case Op::StwcxRc:
            return m + " " + r(in.d) + "," + r(in.a) + "," + r(in.b);
        case Op::Tw:
            return m + " " + std::to_string(in.d) + "," + r(in.a) + "," + r(in.b);
        case Op::Twi:
            return m + " " + std::to_string(in.d) + "," + r(in.a) + "," + d;
        case Op::Mfspr:
            return m + " " + r(in.d) + "," + std::to_string(in.spr);
        case Op::Mtspr:
            return m + " " + std::to_string(in.spr) + "," + r(in.d);
        case Op::Wrteei:
            return m + " " + d;
        case Op::Dcbz:
        case Op::CacheNop:
        case Op::Tlbsx:
        case Op::Tlbivax:
            return m + " " + r(in.a) + "," + r(in.b);
        case Op::Sc:
        case Op::Rfi:
        case Op::Rfci:
        case Op::Rfdi:
        case Op::Rfmci:
        case Op::Wait:
        case Op::Isync:
        case Op::Msync:
        case Op::Mbar:
        case Op::Tlbwe:
        case Op::Tlbre:
        case Op::Tlbsync:
            return m;
        case Op::Efsadd:
        case Op::Efssub:
        case Op::Efsmul:
        case Op::Efsdiv:
            return m + " " + r(in.d) + "," + r(in.a) + "," + r(in.b);
        case Op::Efsabs:
        case Op::Efsnabs:
        case Op::Efsneg:
            return m + " " + r(in.d) + "," + r(in.a);
        case Op::Efscmpgt:
        case Op::Efscmplt:
        case Op::Efscmpeq:
        case Op::Efststgt:
        case Op::Efststlt:
        case Op::Efststeq:
            return m + " cr" + std::to_string(in.d >> 2) + "," + r(in.a) + "," + r(in.b);
        case Op::Efscfsi:
        case Op::Efscfui:
        case Op::Efscfsf:
        case Op::Efscfuf:
        case Op::Efsctsi:
        case Op::Efsctui:
        case Op::Efsctsiz:
        case Op::Efsctuiz:
        case Op::Efsctsf:
        case Op::Efsctuf:
            return m + " " + r(in.d) + "," + r(in.b);
    }
    return m;
}

}  // namespace sim::e200
