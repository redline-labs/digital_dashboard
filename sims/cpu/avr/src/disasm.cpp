#include <array>
#include <string_view>

#include <spdlog/fmt/fmt.h>

#include "avr/core.h"
#include "avr/isa.h"

namespace sim::avr {

namespace {

char pointer_name(uint8_t low) {
    return low == kX ? 'X' : low == kY ? 'Y' : 'Z';
}

}  // namespace

std::string disassemble(const Insn& in, uint16_t pc) {
    using namespace std::string_view_literals;
    const unsigned rd = in.rd;
    const unsigned rr = in.rr;
    const unsigned k = in.k;
    const unsigned bit = in.bit;
    const auto two = [&](std::string_view name) { return fmt::format("{} r{},r{}", name, rd, rr); };
    const auto imm = [&](std::string_view name) { return fmt::format("{} r{},0x{:02X}", name, rd, k); };
    const auto one = [&](std::string_view name) { return fmt::format("{} r{}", name, rd); };
    const auto rbit = [&](std::string_view name) { return fmt::format("{} r{},{}", name, rd, bit); };
    const auto io = [&](std::string_view name) { return fmt::format("{} 0x{:02X},{}", name, k - kIoBase, bit); };
    const auto relative = [&](std::string_view name) {
        return fmt::format("{} 0x{:04X}", name, 2 * ((pc + 1u + k) & kPcMask));
    };
    const char p = pointer_name(in.rr);

    switch (in.op) {
        case Op::Illegal: return fmt::format(".word 0x{:04X}", in.raw);
        case Op::Nop: return "nop";
        case Op::Movw: return two("movw");
        case Op::Muls: return two("muls");
        case Op::Mulsu: return two("mulsu");
        case Op::Fmul: return two("fmul");
        case Op::Fmuls: return two("fmuls");
        case Op::Fmulsu: return two("fmulsu");
        case Op::Mul: return two("mul");
        case Op::Cpc: return two("cpc");
        case Op::Sbc: return two("sbc");
        case Op::Add: return rd == rr ? one("lsl") : two("add");
        case Op::Cpse: return two("cpse");
        case Op::Cp: return two("cp");
        case Op::Sub: return two("sub");
        case Op::Adc: return rd == rr ? one("rol") : two("adc");
        case Op::And: return rd == rr ? one("tst") : two("and");
        case Op::Eor: return rd == rr ? one("clr") : two("eor");
        case Op::Or: return two("or");
        case Op::Mov: return two("mov");
        case Op::Cpi: return imm("cpi");
        case Op::Sbci: return imm("sbci");
        case Op::Subi: return imm("subi");
        case Op::Ori: return imm("ori");
        case Op::Andi: return imm("andi");
        case Op::Ldi: return imm("ldi");
        case Op::Adiw: return imm("adiw");
        case Op::Sbiw: return imm("sbiw");
        case Op::Com: return one("com");
        case Op::Neg: return one("neg");
        case Op::Swap: return one("swap");
        case Op::Inc: return one("inc");
        case Op::Asr: return one("asr");
        case Op::Lsr: return one("lsr");
        case Op::Ror: return one("ror");
        case Op::Dec: return one("dec");
        case Op::Bld: return rbit("bld");
        case Op::Bst: return rbit("bst");
        case Op::Sbrc: return rbit("sbrc");
        case Op::Sbrs: return rbit("sbrs");
        case Op::Ldd: return k == 0 ? fmt::format("ld r{},{}", rd, p) : fmt::format("ldd r{},{}+{}", rd, p, k);
        case Op::Std: return k == 0 ? fmt::format("st {},r{}", p, rd) : fmt::format("std {}+{},r{}", p, k, rd);
        case Op::LdX: return fmt::format("ld r{},{}", rd, p);
        case Op::LdInc: return fmt::format("ld r{},{}+", rd, p);
        case Op::LdDec: return fmt::format("ld r{},-{}", rd, p);
        case Op::StX: return fmt::format("st {},r{}", p, rd);
        case Op::StInc: return fmt::format("st {}+,r{}", p, rd);
        case Op::StDec: return fmt::format("st -{},r{}", p, rd);
        case Op::Lds: return fmt::format("lds r{},0x{:04X}", rd, k);
        case Op::Sts: return fmt::format("sts 0x{:04X},r{}", k, rd);
        case Op::Push: return one("push");
        case Op::Pop: return one("pop");
        case Op::Lpm: return fmt::format("lpm r{},Z", rd);
        case Op::LpmInc: return fmt::format("lpm r{},Z+", rd);
        case Op::Spm: return "spm";
        case Op::In: return fmt::format("in r{},0x{:02X}", rd, k - kIoBase);
        case Op::Out: return fmt::format("out 0x{:02X},r{}", k - kIoBase, rd);
        case Op::Sbi: return io("sbi");
        case Op::Cbi: return io("cbi");
        case Op::Sbic: return io("sbic");
        case Op::Sbis: return io("sbis");
        case Op::Rjmp: return relative("rjmp");
        case Op::Rcall: return relative("rcall");
        case Op::Jmp: return fmt::format("jmp 0x{:04X}", 2 * (k & kPcMask));
        case Op::Call: return fmt::format("call 0x{:04X}", 2 * (k & kPcMask));
        case Op::Ijmp: return "ijmp";
        case Op::Icall: return "icall";
        case Op::Ret: return "ret";
        case Op::Reti: return "reti";
        case Op::Brbs: {
            constexpr std::array kNames = {"brcs"sv, "breq"sv, "brmi"sv, "brvs"sv, "brlt"sv, "brhs"sv, "brts"sv, "brie"sv};
            return relative(kNames[bit & 7]);
        }
        case Op::Brbc: {
            constexpr std::array kNames = {"brcc"sv, "brne"sv, "brpl"sv, "brvc"sv, "brge"sv, "brhc"sv, "brtc"sv, "brid"sv};
            return relative(kNames[bit & 7]);
        }
        case Op::Bset: return fmt::format("se{}", "cznvshti"[bit & 7]);
        case Op::Bclr: return fmt::format("cl{}", "cznvshti"[bit & 7]);
        case Op::Sleep: return "sleep";
        case Op::Break: return "break";
        case Op::Wdr: return "wdr";
    }
    return "?";
}

}  // namespace sim::avr
