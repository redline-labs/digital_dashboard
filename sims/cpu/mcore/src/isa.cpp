#include "mcore/isa.h"

#include <array>
#include <format>

#include "mcore/decode.h"

namespace sim::mcore {

namespace {

// In the order of Op.
constexpr std::array<std::string_view, size_t(Op::Count_)> kNames{
    "?", "?", "bkpt", "sync", "rte", "rfi", "stop", "wait", "doze", "idly4", "trap", "mvc", "mvcv", "ldq", "stq",
    "ldm", "stm", "dect", "decf", "inct", "incf", "jmp", "jsr", "ff1", "brev", "dispatch", "xtrb", "zextb", "sextb",
    "zexth", "sexth", "declt", "tstnbz", "decgt", "decne", "clrt", "clrf", "abs", "not", "movt", "mult", "subu",
    "addc", "subc", "movf", "lsr", "cmphs", "cmplt", "tst", "cmpne", "mfcr", "psrclr", "psrset", "mov", "bgenr",
    "rsub", "ixw", "and", "xor", "mtcr", "asr", "lsl", "addu", "ixh", "or", "andn", "addi", "cmplti", "subi",
    "rsubi", "cmpnei", "bmaski", "divu", "andi", "bclri", "bgeni", "divs", "bseti", "btsti", "xsr", "rotli", "asrc",
    "asri", "lslc", "lsli", "lsrc", "lsri", "movi", "mulsh", "loopt", "lrw",
    "jmpi", "jsri", "bt", "bf", "br", "bsr", "ld", "st", "ldb", "stb", "ldh", "sth"};
static_assert(kNames[size_t(Op::Sth)] == "sth" && kNames[size_t(Op::Addi)] == "addi" &&
              kNames[size_t(Op::Loopt)] == "loopt" && kNames[size_t(Op::Movt)] == "movt" &&
              kNames[size_t(Op::Xtrb)] == "xtrb");

constexpr std::array<std::string_view, control::kCount> kControlNames{
    "psr", "vbr", "epsr", "fpsr", "epc", "fpc", "ss0", "ss1", "ss2", "ss3", "ss4", "gcr", "gsr"};

std::string flags(uint32_t which) {
    if (which == 0) {
        return "af";
    }
    std::string text;
    for (uint32_t bit = 0; const std::string_view name : {"ie", "fe", "ee"}) {
        if ((which & (1u << bit++)) != 0) {
            text += (text.empty() ? "" : ",") + std::string(name);
        }
    }
    return text;
}

}  // namespace

std::string_view op_name(Op op) {
    return op < Op::Count_ ? kNames[size_t(op)] : "?";
}

std::string_view control_register_name(uint32_t n) {
    return n < kControlNames.size() ? kControlNames[n] : "?";
}

std::string disassemble(uint16_t word, uint32_t pc) {
    const Insn in = decode(word, pc);
    const std::string_view name = op_name(in.op);
    switch (in.op) {
        case Op::Undecoded: case Op::Unsupported: case Op::Count_: return {};
        case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi: case Op::Stop: case Op::Wait: case Op::Doze:
        case Op::Idly4:
            return std::string(name);
        case Op::Trap: return std::format("trap {}", in.imm);
        case Op::Dispatch: return std::format(".short 0x{:04x}", word);  // no assembler has a name for it
        case Op::Ldq: case Op::Stq: return std::format("{} r4-r7, (r{})", name, in.y);
        case Op::Ldm: case Op::Stm: return std::format("{} r{}-r15, (r0)", name, in.imm);
        case Op::Xtrb: return std::format("xtrb{} r1, r{}", in.imm, in.y);
        case Op::Mfcr: case Op::Mtcr: return std::format("{} r{}, {}", name, in.x, control_register_name(in.imm));
        case Op::Psrset: case Op::Psrclr: return std::format("{} {}", name, flags(in.imm));
        case Op::Ld: case Op::St: case Op::Ldb: case Op::Stb: case Op::Ldh: case Op::Sth:
            return std::format("{} r{}, (r{}, {})", name, in.x, in.y, in.imm);
        case Op::Loopt: return std::format("loopt r{}, 0x{:06x}", in.x, in.imm);
        case Op::Lrw: return std::format("lrw r{}, [0x{:06x}]", in.x, in.imm);
        case Op::Jmpi: case Op::Jsri: return std::format("{} [0x{:06x}]", name, in.imm);
        case Op::Bt: case Op::Bf: case Op::Br: case Op::Bsr: return std::format("{} 0x{:06x}", name, in.imm);
        case Op::Mvc: case Op::Mvcv: case Op::Dect: case Op::Decf: case Op::Inct: case Op::Incf: case Op::Jmp:
        case Op::Jsr: case Op::Ff1: case Op::Brev: case Op::Zextb: case Op::Sextb: case Op::Zexth: case Op::Sexth:
        case Op::Declt: case Op::Tstnbz: case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs:
        case Op::Not: case Op::Xsr: case Op::Asrc: case Op::Lslc: case Op::Lsrc:
            return std::format("{} r{}", name, in.x);
        case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Andi:
        case Op::Bclri: case Op::Bgeni: case Op::Bseti: case Op::Btsti: case Op::Rotli: case Op::Asri: case Op::Lsli:
        case Op::Lsri: case Op::Movi:
            return std::format("{} r{}, {}", name, in.x, in.imm);
        case Op::Movt: case Op::Mult: case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr:
        case Op::Cmphs: case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mov: case Op::Bgenr: case Op::Rsub:
        case Op::Ixw: case Op::And: case Op::Xor: case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or:
        case Op::Andn: case Op::Divu: case Op::Divs: case Op::Mulsh:
            return std::format("{} r{}, r{}", name, in.x, in.y);
    }
    return {};
}

}  // namespace sim::mcore
