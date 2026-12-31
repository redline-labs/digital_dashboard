#include "hcs12/disasm.h"

#include <format>
#include <string_view>

namespace sim::hcs12 {

namespace {

// The part of the name before the register's.
std::string_view stem(Op op) {
    switch (op) {
        case Op::Nop: return "nop";
        case Op::Bra: return "bra";
        case Op::Brn: return "brn";
        case Op::Bhi: return "bhi";
        case Op::Bls: return "bls";
        case Op::Bcc: return "bcc";
        case Op::Bcs: return "bcs";
        case Op::Bne: return "bne";
        case Op::Beq: return "beq";
        case Op::Bvc: return "bvc";
        case Op::Bvs: return "bvs";
        case Op::Bpl: return "bpl";
        case Op::Bmi: return "bmi";
        case Op::Bge: return "bge";
        case Op::Blt: return "blt";
        case Op::Bgt: return "bgt";
        case Op::Ble: return "ble";
        case Op::Dbeq: return "dbeq";
        case Op::Dbne: return "dbne";
        case Op::Tbeq: return "tbeq";
        case Op::Tbne: return "tbne";
        case Op::Ibeq: return "ibeq";
        case Op::Ibne: return "ibne";
        case Op::Brset: return "brset";
        case Op::Brclr: return "brclr";
        case Op::Jmp: return "jmp";
        case Op::Jsr: return "jsr";
        case Op::Bsr: return "bsr";
        case Op::Rts: return "rts";
        case Op::Call: return "call";
        case Op::Rtc: return "rtc";
        case Op::Ld: return "ld";
        case Op::St: return "st";
        case Op::Add: return "add";
        case Op::Adc: return "adc";
        case Op::Sub: return "sub";
        case Op::Sbc: return "sbc";
        case Op::Cmp: return "cmp";
        case Op::And: return "and";
        case Op::Bit: return "bit";
        case Op::Eor: return "eor";
        case Op::Or: return "ora";
        case Op::Maxr: return "max";
        case Op::Minr: return "min";
        case Op::Maxm: return "max";
        case Op::Minm: return "min";
        case Op::Lea: return "lea";
        case Op::Psh: return "psh";
        case Op::Pul: return "pul";
        case Op::Tfr: return "tfr";
        case Op::Exg: return "exg";
        case Op::Inr: return "in";
        case Op::Der: return "de";
        case Op::Neg: return "neg";
        case Op::Com: return "com";
        case Op::Inc: return "inc";
        case Op::Dec: return "dec";
        case Op::Lsr: return "lsr";
        case Op::Rol: return "rol";
        case Op::Ror: return "ror";
        case Op::Asr: return "asr";
        case Op::Asl: return "asl";
        case Op::Clr: return "clr";
        case Op::Tst: return "tst";
        case Op::Bset: return "bset";
        case Op::Bclr: return "bclr";
        case Op::Lsrd: return "lsrd";
        case Op::Asld: return "asld";
        case Op::Mov: return "mov";
        case Op::Mul: return "mul";
        case Op::Emul: return "emul";
        case Op::Emuls: return "emuls";
        case Op::Idiv: return "idiv";
        case Op::Idivs: return "idivs";
        case Op::Fdiv: return "fdiv";
        case Op::Ediv: return "ediv";
        case Op::Edivs: return "edivs";
        case Op::Emacs: return "emacs";
        case Op::Daa: return "daa";
        case Op::Tbl: return "tbl";
        case Op::Etbl: return "etbl";
        case Op::Mem: return "mem";
        case Op::Rev: return "rev";
        case Op::Revw: return "revw";
        case Op::Wav: return "wav";
        case Op::Wavr: return "wavr";
        case Op::Andcc: return "andcc";
        case Op::Orcc: return "orcc";
        case Op::Rti: return "rti";
        case Op::Swi: return "swi";
        case Op::Trap: return "trap";
        case Op::Wai: return "wai";
        case Op::Stop: return "stop";
        case Op::Bgnd: return "bgnd";
    }
    return "?";
}

// In a mnemonic: LDAA, LDS, PSHC.
char letter(Reg r) {
    switch (r) {
        case Reg::A: return 'a';
        case Reg::B: return 'b';
        case Reg::Ccr: return 'c';
        case Reg::D: return 'd';
        case Reg::X: return 'x';
        case Reg::Y: return 'y';
        case Reg::Sp: return 's';
        case Reg::Tmp: case Reg::Pc: break;
    }
    return '?';
}

std::string text(const Insn& in, const Operand& o) {
    const auto base = register_name(o.base);
    const int by = int16_t(o.value);
    switch (o.mode) {
        case Mode::None: case Mode::Register: return "";
        case Mode::Imm8: return std::format("#${:02x}", o.value);
        case Mode::Imm16: return std::format("#${:04x}", o.value);
        case Mode::Direct: return std::format("${:02x}", o.value);
        case Mode::Extended: return std::format("${:04x}", o.value);
        case Mode::Offset:
            return o.base == Reg::Pc ? std::format("${:04x},pcr", uint16_t(in.next + o.value)) : std::format("{},{}", by, base);
        case Mode::PreStep: return std::format("{},{}{}", by < 0 ? -by : by, by < 0 ? '-' : '+', base);
        case Mode::PostStep: return std::format("{},{}{}", by < 0 ? -by : by, base, by < 0 ? '-' : '+');
        case Mode::AddA: return std::format("a,{}", base);
        case Mode::AddB: return std::format("b,{}", base);
        case Mode::AddD: return std::format("d,{}", base);
        case Mode::Indirect: return std::format("[{},{}]", by, base);
        case Mode::IndirectD: return std::format("[d,{}]", base);
    }
    return "";
}

}  // namespace

std::string_view register_name(Reg r) {
    switch (r) {
        case Reg::A: return "a";
        case Reg::B: return "b";
        case Reg::Ccr: return "ccr";
        case Reg::Tmp: return "tmp";
        case Reg::D: return "d";
        case Reg::X: return "x";
        case Reg::Y: return "y";
        case Reg::Sp: return "sp";
        case Reg::Pc: return "pc";
    }
    return "?";
}

std::string mnemonic(const Insn& in) {
    std::string m(stem(in.op));
    if (in.src.mode == Mode::Register) {  // ABA and its like, or one of A and B
        if (in.op == Op::Add) {
            return "aba";
        }
        if (in.op == Op::Sub) {
            return "sba";
        }
        if (in.op == Op::Cmp) {
            return "cba";
        }
        if (in.op == Op::Ld) {
            return in.r1 == Reg::B ? "tab" : "tba";
        }
        return m + letter(in.src.base);
    }
    switch (in.op) {
        case Op::Ld: case Op::St:
            return m + (is_wide(in.r1) ? "" : "a") + letter(in.r1);
        case Op::Cmp: return is_wide(in.r1) ? std::string("cp") + letter(in.r1) : m + letter(in.r1);
        case Op::Or:
        case Op::Add: case Op::Adc: case Op::Sub: case Op::Sbc: case Op::And: case Op::Bit: case Op::Eor: case Op::Lea:
        case Op::Psh: case Op::Pul: case Op::Inr: case Op::Der:
            return m + letter(in.r1);
        case Op::Maxr: case Op::Minr: return is_wide(in.r1) ? "e" + m + "d" : m + "a";
        case Op::Maxm: case Op::Minm: return is_wide(in.r1) ? "e" + m + "m" : m + "m";
        case Op::Mov: return m + (is_wide(in.r1) ? "w" : "b");
        case Op::Tfr: return !is_wide(in.r1) && is_wide(in.r2) ? "sex" : m;
        case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne: case Op::Beq:
        case Op::Bvc: case Op::Bvs: case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt: case Op::Ble:
            return in.length == 4 ? "l" + m : m;
        case Op::Nop: case Op::Dbeq: case Op::Dbne: case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne:
        case Op::Brset: case Op::Brclr: case Op::Jmp: case Op::Jsr: case Op::Bsr: case Op::Rts: case Op::Call: case Op::Rtc:
        case Op::Exg: case Op::Neg: case Op::Com: case Op::Inc: case Op::Dec: case Op::Lsr: case Op::Rol: case Op::Ror:
        case Op::Asr: case Op::Asl: case Op::Clr: case Op::Tst: case Op::Bset: case Op::Bclr: case Op::Lsrd: case Op::Asld:
        case Op::Mul: case Op::Emul: case Op::Emuls: case Op::Idiv: case Op::Idivs: case Op::Fdiv: case Op::Ediv:
        case Op::Edivs: case Op::Emacs: case Op::Daa: case Op::Tbl: case Op::Etbl: case Op::Mem: case Op::Rev: case Op::Revw:
        case Op::Wav: case Op::Wavr: case Op::Andcc: case Op::Orcc: case Op::Rti: case Op::Swi: case Op::Trap: case Op::Wai:
        case Op::Stop: case Op::Bgnd:
            break;
    }
    return m;
}

std::string disassemble(const Insn& in) {
    std::string out = mnemonic(in);
    auto add = [&, first = true](const std::string& operand) mutable {
        if (!operand.empty()) {
            out += (first ? " " : ",") + operand;
            first = false;
        }
    };
    const std::string target = std::format("${:04x}", in.target);
    switch (in.op) {
        case Op::Tfr: case Op::Exg:
            add(std::string(register_name(in.r1)));
            add(std::string(register_name(in.r2)));
            return out;
        case Op::Dbeq: case Op::Dbne: case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne:
            add(std::string(register_name(in.r1)));
            add(target);
            return out;
        case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne: case Op::Beq:
        case Op::Bvc: case Op::Bvs: case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt: case Op::Ble:
        case Op::Bsr:
            add(target);
            return out;
        case Op::Bset: case Op::Bclr: case Op::Brset: case Op::Brclr:
            add(text(in, in.src));
            add(std::format("#${:02x}", in.mask));
            if (in.op == Op::Brset || in.op == Op::Brclr) {
                add(target);
            }
            return out;
        case Op::Andcc: case Op::Orcc: case Op::Trap: add(std::format("#${:02x}", in.mask)); return out;
        case Op::Call:
            add(text(in, in.src));
            add(is_indirect(in.src.mode) ? "" : std::format("${:02x}", in.mask));
            return out;
        case Op::Nop: case Op::Jmp: case Op::Jsr: case Op::Rts: case Op::Rtc: case Op::Ld: case Op::St: case Op::Add:
        case Op::Adc: case Op::Sub: case Op::Sbc: case Op::Cmp: case Op::And: case Op::Bit: case Op::Eor: case Op::Or:
        case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm: case Op::Lea: case Op::Psh: case Op::Pul: case Op::Inr:
        case Op::Der: case Op::Neg: case Op::Com: case Op::Inc: case Op::Dec: case Op::Lsr: case Op::Rol: case Op::Ror:
        case Op::Asr: case Op::Asl: case Op::Clr: case Op::Tst: case Op::Lsrd: case Op::Asld: case Op::Mov: case Op::Mul:
        case Op::Emul: case Op::Emuls: case Op::Idiv: case Op::Idivs: case Op::Fdiv: case Op::Ediv: case Op::Edivs:
        case Op::Emacs: case Op::Daa: case Op::Tbl: case Op::Etbl: case Op::Mem: case Op::Rev: case Op::Revw: case Op::Wav:
        case Op::Wavr: case Op::Rti: case Op::Swi: case Op::Wai: case Op::Stop: case Op::Bgnd:
            break;
    }
    add(text(in, in.src));
    add(text(in, in.dst));
    return out;
}

}  // namespace sim::hcs12
