// The M·CORE M340's instruction set: 16-bit words, decoded into a form the engines run (decode.h), and as the GNU
// assembler writes them (disassemble()).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace sim::mcore {

// The order matters: is_pc_relative() tests a range.
enum class Op : uint8_t {
    Undecoded,    // not decoded yet: an empty slot of a decode cache
    Unsupported,  // a word the core does not have

    // no operand, or one register
    Bkpt, Sync, Rte, Rfi, Stop, Wait, Doze, Idly4, Trap, Mvc, Mvcv, Ldq, Stq, Ldm, Stm, Dect, Decf, Inct, Incf, Jmp,
    Jsr, Ff1, Brev,
    Dispatch,  // 0x000C and 0x000D, in no manual: a jump into a table of 32-byte entries (measured)
    Xtrb, Zextb, Sextb, Zexth, Sexth, Declt, Tstnbz, Decgt, Decne, Clrt, Clrf, Abs, Not,

    // two registers
    Movt, Mult, Subu, Addc, Subc, Movf, Lsr, Cmphs, Cmplt, Tst, Cmpne, Mfcr, Psrclr, Psrset, Mov, Bgenr, Rsub, Ixw, And,
    Xor, Mtcr, Asr, Lsl, Addu, Ixh, Or, Andn,

    // a register and an immediate
    Addi, Cmplti, Subi, Rsubi, Cmpnei, Bmaski, Divu, Andi, Bclri, Bgeni, Divs, Bseti, Btsti, Xsr, Rotli, Asrc, Asri,
    Lslc, Lsli, Lsrc, Lsri, Movi, Mulsh,

    // relative to the pc
    Loopt, Lrw, Jmpi, Jsri, Bt, Bf, Br, Bsr,

    // loads and stores
    Ld, St, Ldb, Stb, Ldh, Sth,

    Count_,
};

constexpr bool is_pc_relative(Op op) {
    return op >= Op::Loopt && op <= Op::Bsr;
}

// One decoded instruction.
struct Insn {
    Op op = Op::Undecoded;
    uint8_t x = 0;     // the first register: the destination, or what is stored
    uint8_t y = 0;     // the second: a load's or store's base, and ldq's and stq's
    uint8_t size = 0;  // of a load or store, in bytes
    // An immediate, the displacement in bytes, a control register, a bit's number, xtrb's byte (0: the highest), a
    // trap's number, the flags of psrset and psrclr (0: AF), ldm's and stm's first register, Dispatch's table in its 16
    // KB block (0 or 0x2000). Relative to the pc: the absolute address, of the target or the literal.
    uint32_t imm = 0;

    bool operator==(const Insn&) const = default;
};
static_assert(sizeof(Insn) == 8);

inline constexpr uint32_t kInstructionSize = 2;
inline constexpr unsigned kRegisters = 16;
inline constexpr unsigned kStackPointer = 0;  // by the ABI, and ldm's and stm's base
inline constexpr unsigned kLinkRegister = 15;
inline constexpr unsigned kExtractedByte = 1;  // xtrb writes r1, and divu and divs divide by it

// The words ldm and stm move from `first` on: up to r15; from r15, which no assembler writes, r15 and then r0 to r15
// (measured).
constexpr uint32_t register_list_words(uint32_t first) {
    return first == kLinkRegister ? 17 : kRegisters - first;
}

// The words of the hardware accelerator interface: without an accelerator the core takes vector 12 at them (measured).
constexpr bool is_accelerator_word(uint16_t word) {
    return (word >> 11) == 0x8;
}

// The control registers that mfcr and mtcr reach
namespace control {
inline constexpr uint32_t kPsr = 0;
inline constexpr uint32_t kVbr = 1;   // the vector table
inline constexpr uint32_t kEpsr = 2;  // the PSR that an exception saved
inline constexpr uint32_t kFpsr = 3;  // and a fast interrupt
inline constexpr uint32_t kEpc = 4;   // the pc that an exception saved
inline constexpr uint32_t kFpc = 5;   // and a fast interrupt
inline constexpr uint32_t kGsr = 12;  // cannot be written, and reads 0 (measured)
inline constexpr uint32_t kCount = 13;
// What a write of VBR keeps: the table is 1 KB aligned (measured)
inline constexpr uint32_t kVbrWritable = 0xFFFFFC00;
}  // namespace control

std::string_view op_name(Op op);
std::string_view control_register_name(uint32_t n);

// As the GNU assembler has it, a target relative to the pc as its address: "addi r2, 1", "bt 0x0b1940", "lrw r2,
// [0x0b1a40]". Empty for a word the core does not have.
std::string disassemble(uint16_t word, uint32_t pc);

}  // namespace sim::mcore
