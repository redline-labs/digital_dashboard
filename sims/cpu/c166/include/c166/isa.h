// The C166S V2 instruction set (user manual v1.7): one or two words, decoded into an operation and two operands.
//
// An operand is where a value is, as the encoding names it. A `reg` field below F0h is a special function register whose
// address depends on whether an EXTR is in effect, and a 16-bit address goes through a data page pointer unless an
// EXTP or EXTS is; neither is known when an instruction is decoded, so both are left as the encoding has them.
#pragma once

#include <cstdint>
#include <string>

namespace sim::c166 {

enum class Op : uint8_t {
    Illegal,
    Mac,  // the Co* instructions: decoded as one, not modelled
    // ---- a = a op b
    Add, Addc, Sub, Subc, Cmp, Xor, And, Or,
    Mov, MovBz, MovBs,
    Neg, Cpl,
    CmpAdd,  // CMPI1, CMPI2, CMPD1, CMPD2: compare, then a += int8_t(aux)
    Shl, Shr, Rol, Ror, Ashr,
    Mul, Mulu, Div, Divu, Divl, Divlu, Prior,
    // ---- bits: a.(aux & 15), b.(aux >> 4)
    Bclr, Bset, Bmov, Bmovn, Band, Bor, Bxor, Bcmp,
    Bfld,  // a = (a & ~b) | target
    // ---- control
    Jmpr, Jmpa, Jmpi, Jmps, Jb, Jbc, Jnb, Jnbs,
    Calla, Calli, Callr, Calls, Pcall, Trap,
    Ret, Rets, Retp, Reti,
    // ---- the system stack
    Push, Pop, Scxt,
    // ---- system
    Ext,  // ATOMIC, EXTR, EXTP, EXTS, EXTPR, EXTSR
    Nop, Idle, Pwrdn, Srst, Srvwdt, Diswdt, Enwdt, Einit, Sbrk,
};

enum class Mode : uint8_t {
    None,
    Reg,     // r: a word register, or a byte register (RL0, RH0, RL1, ...) of a byte instruction
    Imm,     // v
    Mem,     // the 16-bit address v
    Sfr,     // the short address v (below F0h): FE00h + 2v, or F000h + 2v after EXTR
    BitWord, // the bit-addressable word v (below F0h): FD00h + 2v in RAM, or an SFR
    Ind,     // [Rr]
    IndInc,  // [Rr+]
    IndDec,  // [-Rr]
    IndOff,  // [Rr + v]
};

struct Operand {
    Mode mode = Mode::None;
    uint8_t r = 0;
    uint16_t v = 0;
};

enum class ExtKind : uint8_t { None, Page, Segment };

// Condition codes, as JMPR has them.
namespace cc {
inline constexpr uint8_t kUc = 0x0, kNet = 0x1, kZ = 0x2, kNz = 0x3, kV = 0x4, kNv = 0x5, kN = 0x6, kNn = 0x7, kC = 0x8,
                         kNc = 0x9, kSgt = 0xA, kSle = 0xB, kSlt = 0xC, kSge = 0xD, kUgt = 0xE, kUle = 0xF;
// JMPA and CALLA test the user flags too: these four are past the sixteen above
inline constexpr uint8_t kNusr0 = 0x10, kNusr1 = 0x11, kUsr0 = 0x12, kUsr1 = 0x13;
}  // namespace cc

namespace psw {
inline constexpr uint16_t kN = 0x0001, kC = 0x0002, kV = 0x0004, kZ = 0x0008, kE = 0x0010, kUsr0 = 0x0040,
                          kUsr1 = 0x0080, kBank = 0x0300, kIen = 0x0800, kIlvl = 0xF000;
inline constexpr uint16_t kFlags = kN | kC | kV | kZ | kE;
}  // namespace psw

struct Insn {
    Op op = Op::Illegal;
    bool byte = false;
    uint8_t words = 0;   // 1 or 2; 0: not decoded yet
    uint8_t cc = 0;      // jumps and calls with a condition
    uint8_t aux = 0;     // bit numbers, CmpAdd's step, a trap's number, the instructions an Ext covers, a NOP's cycles
    ExtKind ext = ExtKind::None;
    bool ext_regs = false;  // an Ext that switches `reg` to the ESFRs
    uint8_t segment = 0;    // JMPS, CALLS
    Operand a;
    Operand b;
    uint16_t target = 0;  // the offset a jump or call goes to; Bfld's data
    uint8_t cycles = 1;   // what it costs: code and data without wait states, the pipeline never stalled
};

// `pc` is the instruction's own 24-bit address: relative targets are resolved with it.
Insn decode(uint32_t pc, uint16_t word0, uint16_t word1);

std::string disassemble(const Insn& in, bool ext_regs = false);

// Whether the instruction can go anywhere but to the next one.
bool transfers_control(Op op);

constexpr uint32_t sfr_address(uint16_t short_address, bool ext_regs) {
    return (ext_regs ? 0xF000u : 0xFE00u) + 2u * short_address;
}
constexpr uint32_t bit_word_address(uint16_t offset, bool ext_regs) {
    return offset < 0x80 ? 0xFD00u + 2u * offset : (ext_regs ? 0xF100u : 0xFF00u) + 2u * (offset & 0x7Fu);
}

}  // namespace sim::c166
