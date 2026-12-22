// The translator's intermediate form: a trace as one straight line of operations on values, each value defined once.
//
// The guest state is not in it. The builder keeps, for every guest register, which value it holds now, and every way out
// of the trace carries a copy of that map (an Exit). Values are written to the guest's registers only in the code of an
// exit, so inside a trace a guest register costs nothing until it is needed, and an instruction whose result is
// overwritten before any exit costs nothing at all.
//
// SREG's arithmetic flags are treated the same way, one step further: a flag is not a value but a recipe (Flag) naming
// the values it follows from. Most are never looked at; a branch computes the one it wants, usually as the condition
// code the operation just left in the host's flags, and an exit computes whichever ones it has to store.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "avr/core.h"
#include "jit/trace.h"

namespace sim::avr::jit {

using Ref = uint16_t;
inline constexpr Ref kNoRef = 0xFFFF;

enum class IrOp : uint8_t {
    // ---- values. `wide`: 16 bits, else 8; registers hold them zero-extended
    Const,    // imm
    Reg,      // the guest register imm, as on entry
    Sp,       // the stack pointer, as on entry (wide)
    Add,      // a + b (+ the carry flag, if it is not None)
    Sub,      // a - b (- the carry)
    And, Or, Xor,
    Shr1,     // logical
    Sar1,
    Shl1,     // (wide)
    Ror,      // a >> 1, the carry into the top bit
    Swap,     // the nibbles
    Pair,     // a | b << 8 (wide)
    Lo, Hi,   // of a wide value
    Mul,      // a * b (wide); imm bit 0: a is signed, bit 1: b is
    Bld,      // a with bit imm replaced by T
    SregValue,  // SREG as a byte, with the flags of exit `exit`; memory is brought up to date too
    Load,     // data[a + imm], a optional; wide: two bytes, little-endian
    Lpm,      // the flash byte at a
    ReadDevice,  // through the helper; address imm
    // ---- effects
    Store,        // data[a + imm] = b
    WriteDevice,  // address imm, value b
    WriteBit,     // address imm, bit aux, to `expect`
    SetBits,      // data[imm] |= aux
    ClearBits,    // data[imm] &= ~aux
    SregStore,    // the whole of SREG = a (nothing is pending: the builder checked)
    SetT,         // T = bit imm of a
    Wdr,
    // ---- ways out that are usually not taken
    Check,       // bail unless [a + imm, a + imm + aux) is in the SRAM
    CheckGate,   // bail if storing b at imm changes a bit of write_gate[imm]
    CheckIrq,    // bail if an interrupt line is up
    Guard,       // leave unless `carry` (any flag) has the value `expect`
    GuardWord,   // bail unless the 16 bits at data[a + imm] are aux
    // ---- the last operation
    End,         // to exit's pc
    EndDynamic,  // to the word address a
};

// How a flag follows from values.
enum class FlagKind : uint8_t {
    None,      // (as a carry: there is none)
    Memory,    // bit `bit` of the guest's SREG byte
    Const,     // bit
    Bit,       // bit `bit` of a
    Zero,      // a == 0
    Sign,      // a's top bit
    Carry,     // of the Add or Sub a
    Half,
    Overflow,
    Less,      // N ^ V of the Add or Sub a
    SignXorBit0,  // V after ASR and ROR: a's top bit ^ b's bit 0
};

struct Flag {
    FlagKind kind = FlagKind::Memory;
    uint8_t bit = 0;
    Ref a = kNoRef;
    Ref b = kNoRef;
    bool operator==(const Flag&) const = default;
};

// SREG bit numbers
inline constexpr unsigned kFlagC = 0, kFlagZ = 1, kFlagN = 2, kFlagV = 3, kFlagS = 4, kFlagH = 5, kFlags = 6;

struct Node {
    IrOp op = IrOp::Const;
    bool wide = false;
    bool expect = false;
    bool compare = false;  // a Sub made for its flags: its value is wanted only if something names it
    Ref a = kNoRef;
    Ref b = kNoRef;
    int32_t imm = 0;
    uint32_t aux = 0;
    Flag carry{FlagKind::None};
    uint16_t exit = 0xFFFF;
    uint16_t guest = 0;     // the step it belongs to
    uint32_t cycles = 0;    // device accesses and WDR: from the trace's start to this instruction's end
};

enum class ExitKind : uint8_t {
    Link,     // to `pc`, by a patchable jump
    Bail,     // the state before the instruction at `pc`, which the interpreter then runs
    Event,    // after a device access: to the engine
    Dynamic,  // to an address in a register
};

struct Exit {
    ExitKind kind = ExitKind::Link;
    uint16_t pc = 0;
    uint32_t cycles = 0;  // the trace's cost up to here
    std::array<Ref, 32> regs{};  // kNoRef: as it is in memory
    Ref sp = kNoRef;
    std::array<Flag, kFlags> flags{};
};

struct Trace {
    std::vector<Node> nodes;
    std::vector<Exit> exits;
    uint32_t cycles = 0;       // the whole path's
    uint32_t last_start = 0;   // when its last instruction starts
    uint16_t head = 0;
    size_t guest_insns = 0;
};

Trace build_ir(const Core& core, const Path& path);

}  // namespace sim::avr::jit
