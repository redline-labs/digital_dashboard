// The CPU12 instruction set as the HCS12 runs it: opcodes, addressing modes, lengths and cycle counts from the S12CPUV2
// Reference Manual (Rev 4.0, tables A-1 to A-6; the HCS12 column where the M68HC12 differs).
//
// decode() turns the bytes at a pc into an Insn that every engine runs. An operation names its register in `r1` instead
// of having an opcode of its own for each (SUBA, SUBB and SUBD are Sub), and ABA is an Add whose operand is B.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace sim::hcs12 {

enum class Op : uint8_t {
    Nop,
    // branches, short and long
    Bra, Brn, Bhi, Bls, Bcc, Bcs, Bne, Beq, Bvc, Bvs, Bpl, Bmi, Bge, Blt, Bgt, Ble,
    Dbeq, Dbne, Tbeq, Tbne, Ibeq, Ibne,
    Brset, Brclr,
    Jmp, Jsr, Bsr, Rts, Call, Rtc,
    // register and memory: r1 and src
    Ld, St, Add, Adc, Sub, Sbc, Cmp, And, Bit, Eor, Or,
    Maxr, Minr,  // MAXA, MINA, EMAXD, EMIND: into the register
    Maxm, Minm,  // MAXM, MINM, EMAXM, EMINM: into memory
    Lea,
    Psh, Pul,
    Tfr, Exg,
    Inr, Der,  // INX, INY, DEX, DEY
    // read-modify-write: src is the byte, a register or in memory
    Neg, Com, Inc, Dec, Lsr, Rol, Ror, Asr, Asl, Clr, Tst,
    Bset, Bclr,
    Lsrd, Asld,
    Mov,  // src to dst; r1 is D for a word
    // arithmetic
    Mul, Emul, Emuls, Idiv, Idivs, Fdiv, Ediv, Edivs, Emacs, Daa, Tbl, Etbl,
    // fuzzy logic
    Mem, Rev, Revw, Wav, Wavr,
    // the machine
    Andcc, Orcc, Rti, Swi, Trap, Wai, Stop, Bgnd,
};

// As the postbytes of TFR, EXG and the loop primitives number them.
enum class Reg : uint8_t { A, B, Ccr, Tmp, D, X, Y, Sp, Pc };

constexpr bool is_wide(Reg r) {
    return r >= Reg::Tmp;
}

enum class Mode : uint8_t {
    None,
    Register,   // base
    Imm8,
    Imm16,
    Direct,     // opr8a: page 0
    Extended,   // opr16a
    Offset,     // value,base (5, 9 or 16 bits)
    PreStep,    // value,-base or value,+base: base changes by `value` first
    PostStep,   // value,base-/+: after
    AddA,       // A,base
    AddB,
    AddD,
    Indirect,   // [value,base]
    IndirectD,  // [D,base]
};

constexpr bool is_indirect(Mode m) {
    return m == Mode::Indirect || m == Mode::IndirectD;
}

struct Operand {
    Mode mode = Mode::None;
    Reg base = Reg::A;
    uint16_t value = 0;
    constexpr bool operator==(const Operand&) const = default;
};

struct Insn {
    Op op = Op::Nop;
    Reg r1 = Reg::A;
    Reg r2 = Reg::A;       // TFR, EXG: the destination
    uint8_t length = 1;
    uint8_t cycles = 1;    // (of a branch, when it is not taken)
    uint8_t taken = 0;     // cycles more when it is
    uint8_t mask = 0;      // of the bit operations; ANDCC, ORCC; CALL's page; TRAP's number
    uint16_t next = 0;     // the address after it
    uint16_t target = 0;   // of a relative branch
    Operand src;           // the operand, or a move's source
    Operand dst;           // a move's destination
    constexpr bool operator==(const Insn&) const = default;
};

namespace isa_detail {

// How long an instruction takes with its operand in memory.
struct Timing {
    uint8_t direct, extended, idx, idx1, idx2, indirect;
};
inline constexpr Timing kRead{3, 3, 3, 3, 4, 6};
inline constexpr Timing kWrite{2, 3, 2, 3, 3, 4};
inline constexpr Timing kModify{0, 4, 3, 4, 5, 6};
inline constexpr Timing kBits{4, 4, 4, 4, 6, 6};
inline constexpr Timing kBitBranch{4, 5, 4, 5, 6, 6};
inline constexpr Timing kLea{0, 0, 2, 2, 2, 2};
inline constexpr Timing kJump{0, 3, 3, 3, 4, 6};
inline constexpr Timing kCallNear{4, 4, 4, 4, 5, 7};
inline constexpr Timing kCallFar{0, 7, 7, 7, 8, 10};
inline constexpr Timing kExtremeToRegister{0, 0, 4, 4, 5, 7};
inline constexpr Timing kExtremeToMemory{0, 0, 4, 5, 6, 7};

inline constexpr std::array<Op, 16> kBranches{Op::Bra, Op::Brn, Op::Bhi, Op::Bls, Op::Bcc, Op::Bcs, Op::Bne, Op::Beq,
                                              Op::Bvc, Op::Bvs, Op::Bpl, Op::Bmi, Op::Bge, Op::Blt, Op::Bgt, Op::Ble};
inline constexpr std::array<Op, 10> kModifies{Op::Neg, Op::Com, Op::Inc, Op::Dec, Op::Lsr,
                                              Op::Rol, Op::Ror, Op::Asr, Op::Asl, Op::Clr};

struct Row {
    Op op;
    Reg reg;
};
// The columns of rows 8 to F, but for column 7: accumulator A, SP, D, X, Y in 8-B; B and D in C-F.
inline constexpr std::array<Row, 16> kAluA{{{Op::Sub, Reg::A}, {Op::Cmp, Reg::A}, {Op::Sbc, Reg::A}, {Op::Sub, Reg::D},
                                            {Op::And, Reg::A}, {Op::Bit, Reg::A}, {Op::Ld, Reg::A}, {Op::Nop, Reg::A},
                                            {Op::Eor, Reg::A}, {Op::Adc, Reg::A}, {Op::Or, Reg::A}, {Op::Add, Reg::A},
                                            {Op::Cmp, Reg::D}, {Op::Cmp, Reg::Y}, {Op::Cmp, Reg::X}, {Op::Cmp, Reg::Sp}}};
inline constexpr std::array<Row, 16> kAluB{{{Op::Sub, Reg::B}, {Op::Cmp, Reg::B}, {Op::Sbc, Reg::B}, {Op::Add, Reg::D},
                                            {Op::And, Reg::B}, {Op::Bit, Reg::B}, {Op::Ld, Reg::B}, {Op::Nop, Reg::A},
                                            {Op::Eor, Reg::B}, {Op::Adc, Reg::B}, {Op::Or, Reg::B}, {Op::Add, Reg::B},
                                            {Op::Ld, Reg::D}, {Op::Ld, Reg::Y}, {Op::Ld, Reg::X}, {Op::Ld, Reg::Sp}}};
// 5A to 5F, 6A to 6F, 7A to 7F
inline constexpr std::array<Reg, 6> kStored{Reg::A, Reg::B, Reg::D, Reg::Y, Reg::X, Reg::Sp};
// 30 to 3B
inline constexpr std::array<Row, 12> kStack{{{Op::Pul, Reg::X}, {Op::Pul, Reg::Y}, {Op::Pul, Reg::A}, {Op::Pul, Reg::B},
                                             {Op::Psh, Reg::X}, {Op::Psh, Reg::Y}, {Op::Psh, Reg::A}, {Op::Psh, Reg::B},
                                             {Op::Pul, Reg::Ccr}, {Op::Psh, Reg::Ccr}, {Op::Pul, Reg::D}, {Op::Psh, Reg::D}}};
inline constexpr std::array<Reg, 4> kBases{Reg::X, Reg::Y, Reg::Sp, Reg::Pc};

template <class Fetch>
struct Decoder {
    Fetch& fetch;
    uint16_t at;
    Insn in{};

    constexpr uint8_t byte() {
        return fetch(at++);
    }
    constexpr uint16_t word() {
        const uint8_t high = byte();
        return uint16_t((high << 8) | byte());
    }

    constexpr Operand direct(const Timing& t) {
        in.cycles = t.direct;
        return {Mode::Direct, Reg::A, byte()};
    }
    constexpr Operand extended(const Timing& t) {
        in.cycles = t.extended;
        return {Mode::Extended, Reg::A, word()};
    }
    // Table A-3.
    constexpr Operand indexed(const Timing& t) {
        const uint8_t xb = byte();
        in.cycles = t.idx;
        if ((xb & 0x20) == 0) {
            return {Mode::Offset, kBases[xb >> 6], uint16_t((xb & 0x0F) - (xb & 0x10))};
        }
        if ((xb & 0xE0) != 0xE0) {
            const int by = (xb & 0x08) != 0 ? (xb & 0x0F) - 16 : (xb & 0x0F) + 1;
            return {(xb & 0x10) != 0 ? Mode::PostStep : Mode::PreStep, kBases[xb >> 6], uint16_t(by)};
        }
        const Reg base = kBases[(xb >> 3) & 3];
        switch (xb & 7) {
            case 0: case 1:
                in.cycles = t.idx1;
                return {Mode::Offset, base, uint16_t(byte() - ((xb & 1) << 8))};
            case 2:
                in.cycles = t.idx2;
                return {Mode::Offset, base, word()};
            case 3:
                in.cycles = t.indirect;
                return {Mode::Indirect, base, word()};
            case 4: return {Mode::AddA, base, 0};
            case 5: return {Mode::AddB, base, 0};
            case 6: return {Mode::AddD, base, 0};
            default:
                in.cycles = t.indirect;
                return {Mode::IndirectD, base, 0};
        }
    }

    constexpr void relative8() {
        const uint8_t offset = byte();
        in.target = uint16_t(at + int8_t(offset));
    }

    // Table A-6. The manual says nothing of the registers 2 and 3 or of the operations 6 and 7: here the first two count
    // nothing, and the operations are IBEQ and IBNE again.
    constexpr void loop() {
        constexpr std::array<Op, 8> kLoops{Op::Dbeq, Op::Dbne, Op::Tbeq, Op::Tbne, Op::Ibeq, Op::Ibne, Op::Ibeq, Op::Ibne};
        const uint8_t lb = byte();
        in.op = kLoops[lb >> 5];
        in.r1 = (lb & 7) == 2 ? Reg::Tmp : Reg(lb & 7);
        in.cycles = 3;
        const uint8_t offset = byte();
        in.target = uint16_t(at + offset - ((lb & 0x10) << 4));
    }

    constexpr void alu(Row row, uint8_t high) {
        in.op = row.op;
        in.r1 = row.reg;
        switch (high & 3) {
            case 0:
                in.cycles = is_wide(row.reg) ? 2 : 1;
                in.src = is_wide(row.reg) ? Operand{Mode::Imm16, Reg::A, word()} : Operand{Mode::Imm8, Reg::A, byte()};
                break;
            case 1: in.src = direct(kRead); break;
            case 2: in.src = indexed(kRead); break;
            default: in.src = extended(kRead); break;
        }
    }

    // 08 to 0F, 1C to 1F, 4C to 4F: operand, mask, and for the last two an offset
    constexpr void bits(uint8_t opcode) {
        constexpr std::array<Op, 4> kOps{Op::Bset, Op::Bclr, Op::Brset, Op::Brclr};
        in.op = kOps[opcode & 3];
        const bool branches = (opcode & 2) != 0;
        const Timing& t = branches ? kBitBranch : kBits;
        in.src = opcode < 0x10 ? indexed(t) : opcode < 0x20 ? extended(t) : direct(t);
        in.mask = byte();
        if (branches) {
            relative8();
        }
    }

    constexpr void inherent(Op op, uint8_t cycles, Reg reg = Reg::A) {
        in.op = op;
        in.r1 = reg;
        in.cycles = cycles;
    }
    constexpr void on_register(Op op, Reg reg, Reg operand) {  // ABA and its like
        inherent(op, 2, reg);
        in.src = {Mode::Register, operand, 0};
    }

    constexpr void page1(uint8_t opcode) {
        const auto column = uint8_t(opcode & 0x0F);
        switch (opcode >> 4) {
            case 0x0: case 0x1: low_rows(opcode); return;
            case 0x2:
                inherent(kBranches[column], 1);
                in.taken = in.op == Op::Brn ? 0 : 2;
                in.cycles = in.op == Op::Bra ? 3 : 1;
                in.taken = in.op == Op::Bra ? 0 : in.taken;
                relative8();
                return;
            case 0x3:
                if (column < kStack.size()) {
                    inherent(kStack[column].op, kStack[column].op == Op::Psh ? 2 : 3, kStack[column].reg);
                    return;
                }
                switch (column) {
                    case 0xC: inherent(Op::Wavr, 6); return;
                    case 0xD: inherent(Op::Rts, 5); return;
                    case 0xE: inherent(Op::Wai, 8); return;
                    default: inherent(Op::Swi, 9); return;
                }
            case 0x4: case 0x5: case 0x6: case 0x7: modify_rows(opcode); return;
            default: break;
        }
        if (column == 7) {
            switch (opcode) {
                case 0x87: case 0xC7: accumulator(Op::Clr, opcode == 0x87 ? Reg::A : Reg::B); return;
                case 0x97: case 0xD7: accumulator(Op::Tst, opcode == 0x97 ? Reg::A : Reg::B); return;
                case 0xA7: inherent(Op::Nop, 1); return;
                case 0xB7: {
                    const uint8_t eb = byte();
                    inherent((eb & 0x80) != 0 ? Op::Exg : Op::Tfr, 1, Reg((eb >> 4) & 7));
                    in.r2 = Reg(eb & 7);
                    return;
                }
                case 0xE7: inherent(Op::Tst, 0); in.src = indexed(kRead); return;
                default: inherent(Op::Tst, 0); in.src = extended(kRead); return;
            }
        }
        alu((opcode & 0x40) != 0 ? kAluB[column] : kAluA[column], uint8_t(opcode >> 4));
    }
    constexpr void accumulator(Op op, Reg reg) {
        inherent(op, 1);
        in.src = {Mode::Register, reg, 0};
    }

    constexpr void low_rows(uint8_t opcode) {
        switch (opcode) {
            case 0x00: inherent(Op::Bgnd, 5); return;
            case 0x01: inherent(Op::Mem, 5); return;
            case 0x02: inherent(Op::Inr, 1, Reg::Y); return;
            case 0x03: inherent(Op::Der, 1, Reg::Y); return;
            case 0x04: loop(); return;
            case 0x05: in.op = Op::Jmp; in.src = indexed(kJump); return;
            case 0x06: in.op = Op::Jmp; in.src = extended(kJump); return;
            case 0x07: inherent(Op::Bsr, 4); relative8(); return;
            case 0x08: inherent(Op::Inr, 1, Reg::X); return;
            case 0x09: inherent(Op::Der, 1, Reg::X); return;
            case 0x0A: inherent(Op::Rtc, 7); return;
            case 0x0B: inherent(Op::Rti, 8); return;
            case 0x10: inherent(Op::Andcc, 1); in.mask = byte(); return;
            case 0x11: inherent(Op::Ediv, 11); return;
            case 0x12: inherent(Op::Mul, 1); return;
            case 0x13: inherent(Op::Emul, 3); return;
            case 0x14: inherent(Op::Orcc, 1); in.mask = byte(); return;
            case 0x15: in.op = Op::Jsr; in.src = indexed(kCallNear); return;
            case 0x16: in.op = Op::Jsr; in.src = extended(kCallNear); return;
            case 0x17: in.op = Op::Jsr; in.src = direct(kCallNear); return;
            case 0x18: page2(byte()); return;
            case 0x19: case 0x1A: case 0x1B:
                in.op = Op::Lea;
                in.r1 = opcode == 0x19 ? Reg::Y : opcode == 0x1A ? Reg::X : Reg::Sp;
                in.src = indexed(kLea);
                return;
            default: bits(opcode); return;
        }
    }

    constexpr void modify_rows(uint8_t opcode) {
        const auto column = uint8_t(opcode & 0x0F);
        const auto row = uint8_t(opcode >> 4);
        if (opcode == 0x4A || opcode == 0x4B) {
            in.op = Op::Call;
            in.src = opcode == 0x4A ? extended(kCallFar) : indexed(kCallFar);
            in.mask = is_indirect(in.src.mode) ? 0 : byte();  // (the page is in memory behind the address)
        } else if (row == 4 && column >= 0xC) {
            bits(opcode);
        } else if (column >= 0xA) {
            in.op = Op::St;
            in.r1 = kStored[column - 0xAu];
            in.src = row == 5 ? direct(kWrite) : row == 6 ? indexed(kWrite) : extended(kWrite);
        } else if (row >= 6) {
            in.op = kModifies[column];
            const Timing& t = in.op == Op::Clr ? kWrite : kModify;
            in.src = row == 6 ? indexed(t) : extended(t);
        } else if (column == 9) {
            inherent(row == 4 ? Op::Lsrd : Op::Asld, 1);
        } else {
            accumulator(kModifies[column], row == 4 ? Reg::A : Reg::B);
        }
    }

    constexpr void page2(uint8_t opcode) {
        if (opcode >= 0x40 || (opcode >= 0x30 && opcode < 0x3A)) {
            inherent(Op::Trap, 10);
            in.mask = opcode;
            return;
        }
        const auto column = uint8_t(opcode & 0x0F);
        if (opcode >= 0x30) {
            switch (column) {
                case 0xA: inherent(Op::Rev, 3); return;  // (and what its list takes)
                case 0xB: inherent(Op::Revw, 3); return;
                case 0xC: inherent(Op::Wav, 3); return;
                case 0xD: in.op = Op::Tbl; in.src = indexed(kRead); in.cycles = 6; return;
                case 0xE: inherent(Op::Stop, 2); return;
                default: in.op = Op::Etbl; in.src = indexed(kRead); in.cycles = 10; return;
            }
        }
        if (opcode >= 0x20) {
            inherent(kBranches[column], in_long(column));
            in.taken = in.op == Op::Bra || in.op == Op::Brn ? 0 : 1;
            const uint16_t offset = word();
            in.target = uint16_t(at + offset);
            return;
        }
        if (opcode >= 0x18) {
            const bool wide = (opcode & 2) != 0;
            const bool to_memory = (opcode & 4) != 0;
            in.op = (opcode & 1) != 0 ? (to_memory ? Op::Minm : Op::Minr) : (to_memory ? Op::Maxm : Op::Maxr);
            in.r1 = wide ? Reg::D : Reg::A;
            in.src = indexed(to_memory ? kExtremeToMemory : kExtremeToRegister);
            return;
        }
        switch (opcode) {
            case 0x06: on_register(Op::Add, Reg::A, Reg::B); return;  // ABA
            case 0x07: inherent(Op::Daa, 3); return;
            case 0x0E: on_register(Op::Ld, Reg::B, Reg::A); return;   // TAB
            case 0x0F: on_register(Op::Ld, Reg::A, Reg::B); return;   // TBA
            case 0x10: inherent(Op::Idiv, 12); return;
            case 0x11: inherent(Op::Fdiv, 12); return;
            case 0x12: inherent(Op::Emacs, 13); in.src = {Mode::Extended, Reg::A, word()}; return;
            case 0x13: inherent(Op::Emuls, 3); return;
            case 0x14: inherent(Op::Edivs, 12); return;
            case 0x15: inherent(Op::Idivs, 12); return;
            case 0x16: on_register(Op::Sub, Reg::A, Reg::B); return;  // SBA
            case 0x17: on_register(Op::Cmp, Reg::A, Reg::B); return;  // CBA
            default: move(opcode); return;
        }
    }
    static constexpr uint8_t in_long(uint8_t column) {
        return column == 0 ? 4 : 3;
    }

    // An index's postbyte comes before an immediate or an address.
    constexpr void move(uint8_t opcode) {
        const bool wide = opcode < 8;
        inherent(Op::Mov, 0, wide ? Reg::D : Reg::A);
        const auto immediate = [&] {
            return wide ? Operand{Mode::Imm16, Reg::A, word()} : Operand{Mode::Imm8, Reg::A, byte()};
        };
        switch (opcode & 7) {
            case 0: in.dst = indexed(kRead); in.src = immediate(); in.cycles = 4; return;
            case 1: in.dst = indexed(kRead); in.src = extended(kRead); in.cycles = 5; return;
            case 2: in.src = indexed(kRead); in.dst = indexed(kRead); in.cycles = 5; return;
            case 3: in.src = immediate(); in.dst = extended(kRead); in.cycles = wide ? 5 : 4; return;
            case 4: in.src = extended(kRead); in.dst = extended(kRead); in.cycles = 6; return;
            default: in.src = indexed(kRead); in.dst = extended(kRead); in.cycles = 5; return;
        }
    }
};

}  // namespace isa_detail

// The longest the manual has are 6 bytes. A move whose indexes both have 16-bit offsets is not one of its forms, but bytes
// can say it.
inline constexpr unsigned kMaxLength = 8;

// The instruction at `pc`: `fetch(address)` reads a code byte.
template <class Fetch>
constexpr Insn decode(uint16_t pc, Fetch&& fetch) {
    isa_detail::Decoder<std::remove_reference_t<Fetch>> d{fetch, pc};
    d.page1(d.byte());
    d.in.length = uint8_t(d.at - pc);
    d.in.next = d.at;
    return d.in;
}

// Whether there is a JSR or BSR in front of `pc`, going by its bytes.
template <class Fetch>
constexpr bool is_after_call(uint16_t pc, Fetch&& fetch) {
    for (const int length : {2, 3, 4}) {
        const Insn in = decode(uint16_t(pc - length), fetch);
        if (in.length == length && (in.op == Op::Jsr || in.op == Op::Bsr)) {
            return true;
        }
    }
    return false;
}

std::string_view register_name(Reg r);

}  // namespace sim::hcs12
