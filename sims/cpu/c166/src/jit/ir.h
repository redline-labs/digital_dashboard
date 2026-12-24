// The translator's intermediate form: a trace as one straight line of operations on values, each value defined once.
//
// The guest state is not in it. The builder keeps, for every guest word, which value it holds now, and every way out
// of the trace carries a copy of that map (an Exit). Values are written to the guest's words only in the code of an
// exit, so inside a trace a guest register costs nothing until it is needed, and an instruction whose result is
// overwritten before any exit costs nothing at all.
//
// PSW's arithmetic flags are treated the same way, one step further: a flag is not a value but a recipe (Flag) naming
// the values it follows from. Nearly every instruction sets them, and most are never looked at; a branch computes the
// ones it wants, usually as the condition code the operation just left in the host's flags, and an exit computes
// whichever ones it has to store.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "c166/core.h"
#include "jit/trace.h"

namespace sim::c166::jit {

using Ref = uint16_t;
inline constexpr Ref kNoRef = 0xFFFF;

enum class IrOp : uint8_t {
    // ---- values. `size` bytes; registers hold them zero-extended
    Const,    // imm
    Word,     // the guest word imm, as on entry
    Add,      // a + b (+ the carry flag, if it is not None)
    Sub,      // a - b (- the carry)
    And, Or, Xor,
    Shl, Shr, Sar, Rol, Ror,  // of a word, by imm (1 to 15)
    WideShl, WideShr, WideSar,  // of 32 bits, by the low four bits of b
    Byte0, Byte1,    // of a word
    SignExtend,      // a byte to a word
    WithByte0, WithByte1,  // the word a with one half replaced by the byte b
    Pair,            // a | b << 16
    Half0, Half1,    // of 32 bits
    Mul,      // a * b, 32 bits; imm: signed
    Divide,   // a / b: the quotient, and the remainder in the upper half; imm: signed. a is a word or 32 bits. Bails if
              // the quotient does not fit
    Leading,  // the zeros above the first one of a word, 0 if there is none
    Bit,      // bit imm of a, as 0 or 1
    WithBit,  // the word a with bit imm replaced by b (0 or 1)
    FlagValue,  // the flag `carry`, as 0 or 1
    PswValue,   // PSW with the flags of exit `exit`; memory is brought up to date too
    Load,       // Core[a + imm], a optional
    LoadNear,   // the 16-bit address a + imm, through the page pointers
    LoadFar,    // the same address through the page or segment number b (aux: ExtKind)
    ReadDevice,  // the register at imm, through the machine
    // ---- effects
    Store,        // Core[a + imm] = c
    StoreNear,    // c
    StoreFar,     // c
    WriteDevice,  // the register at imm = c
    // ---- ways out that are usually not taken
    CheckStack,  // bail unless a + imm and a + int32_t(aux) are both within the system stack's bounds
    Guard,       // leave unless `carry` (any flag) has the value `expect`
    GuardSame,   // bail unless a == aux
    GuardMemory, // bail unless Core[a + imm] == aux
    // ---- the last operation
    End,         // to exit's pc
    EndDynamic,  // to the code address a (a word: in the segment imm), or that in Core[a's...]
};

// How a flag follows from values.
enum class FlagKind : uint8_t {
    None,      // (as a carry: there is none)
    Memory,    // bit `bit` of the guest's PSW
    Const,     // bit
    Bit,       // bit `bit` of a
    Zero,      // a == 0
    Sign,      // a's top bit
    Least,     // a is the lowest negative number
    Any,       // a & mask != 0
    Wide,      // a, signed 32 bits, does not fit 16
    Carry,     // of the Add or Sub a
    Overflow,
    Compare,   // the condition code `bit` after the Sub a, for those that look at two flags or more
};

struct Flag {
    FlagKind kind = FlagKind::Memory;
    uint8_t bit = 0;
    bool invert = false;
    Ref a = kNoRef;
    uint32_t mask = 0;
    bool operator==(const Flag&) const = default;
};

// PSW bit numbers
inline constexpr unsigned kFlagN = 0, kFlagC = 1, kFlagV = 2, kFlagZ = 3, kFlagE = 4, kFlags = 5;

struct Node {
    IrOp op = IrOp::Const;
    uint8_t size = 2;
    bool expect = false;
    bool compare = false;  // a Sub made for its flags: its value is wanted only if something names it
    Ref a = kNoRef;
    Ref b = kNoRef;
    Ref c = kNoRef;
    int32_t imm = 0;
    uint32_t aux = 0;
    Flag carry{FlagKind::None};
    uint16_t exit = 0xFFFF;
    uint32_t cycles = 0;  // device accesses: from the trace's start to this instruction's end
};

enum class ExitKind : uint8_t {
    Link,     // to `pc`, by a patchable jump
    Bail,     // the state before the instruction at `pc`, which the interpreter then runs
    Event,    // after a device access: to the engine
    Dynamic,  // to an address in a register
};

struct Exit {
    ExitKind kind = ExitKind::Link;
    uint32_t pc = 0;
    uint32_t cycles = 0;  // the trace's cost up to here
    std::array<Ref, kWords> words{};  // kNoRef: as it is in memory
    std::array<Flag, kFlags> flags{};
    ExtState ext;           // left != 0: inside a sequence
    Ref ext_value = kNoRef;  // unless ext.known
};

struct Trace {
    std::vector<Node> nodes;
    std::vector<Exit> exits;
    uint32_t cycles = 0;  // the whole path's
    uint32_t head = 0;
    size_t guest_insns = 0;
};

Trace build_ir(const Machine& machine, const Context& context, const Path& path);

}  // namespace sim::c166::jit
