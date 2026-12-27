// The trace JIT's intermediate form: one straight line of operations on values, each value defined once.
//
// The guest's registers are not in it. The builder keeps, for each, which value it holds now, and every way out of the
// trace carries a copy of that map (an Exit). They are written back only in the code of an exit, so inside a trace a
// register costs nothing until it is needed, and a result overwritten before any exit costs nothing at all.
//
// Some values are cheap to make from others that are around anyway -- a sum with a constant, a CR field, a carry. If
// nothing on the line itself asks for one it is made only in the exits that store it (Emitter::is_lazy).
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "e200/isa.h"
#include "e200/spe_functions.h"
#include "jit/trace.h"

namespace sim::e200::jit {

using Ref = uint16_t;
inline constexpr Ref kNoRef = 0xFFFF;

// The CpuState's words a trace keeps in host registers: the GPRs, LR and CTR. CR and XER are read as words, but kept by
// field: CR0..CR7, and XER's CA.
inline constexpr unsigned kWordLr = 32, kWordCtr = 33, kWords = 34;
inline constexpr unsigned kWordCr = 34, kWordXer = 35;

enum class IrOp : uint8_t {
    // ---- values, 32 bits, zero-extended where it says nothing else
    Const,     // imm
    Word,      // the guest's word imm, as it was when last in memory
    State,     // the CpuState's word at byte offset imm, now
    Add,       // a + b + imm; b optional
    Sub, And, Or, Xor,
    Shl, Shr, Sar,  // by b: 0 to 63
    Rotl,           // by b, modulo 32
    Mul,       // the low 32 bits
    MulHigh,   // imm: signed
    Divide,    // imm: signed. Saturates where the quotient does not exist, as the e200
    LeadingZeros,
    SignExtend,  // imm: from 8 or 16 bits
    Wide,      // a + b + c, 64 bits
    High,      // the upper half of a Wide
    Low,
    Less,      // a < b unsigned, as 0 or 1
    SarCarry,  // XER[CA] of a's algebraic shift by b
    // CR fields: LT GT EQ SO, as 8, 4, 2, 1
    Compare,       // a with b; imm: signed. SO is the guest's
    SpeRelation,   // GT if a is in relation imm (an Spe::Tst*) to b
    EntryField,    // field imm of the CR word in memory
    FieldBit,      // bit imm (0: LT) of the field a, as 0 or 1
    Select,        // a if bit imm of the field c is set, else b
    // ---- memory. The address is a + b + imm, both optional
    Host,   // 64 bits: the host's address of guest bytes [imm, imm + aux) from a + b, or 0 if they are not all in one
            // page of memory that the software TLB has (and a store may go to)
    CheckHost,  // bail if the Host a is 0; aux: or if the address b + c + imm is not aligned to that
    Load,       // through the Host c, whose first byte is aux bytes below, or by a call if that is 0
    Store,      // `value`
    Zero,       // 32 bytes at the Host c, which is not 0
    // ---- the SPE. Inline ones call the function only for operands or results that are special
    SpeArith,   // imm: Spe
    SpeFromInt,
    SpeToInt,
    SpeTouch,   // the flags of a compare's operands (expect: a's; sure: b's)
    SpeCall,    // by the function always; a compare's value is its CR field
    // ---- the rest of the state
    SetState,   // the word at byte offset imm = a
    SetEe,      // MSR[EE] = that bit of a
    Interpret,  // instruction aux of the path, by execute_insn, the guest's state in memory before and after
    // ---- ways out that are usually not taken
    Guard,      // leave unless bit imm of the field a is `expect`
    GuardSame,  // leave, for the address a & ~3, unless that is aux
    // ---- the last operation
    End,         // to the exit's pc
    EndDynamic,  // to a & ~3
};

struct Node {
    IrOp op = IrOp::Const;
    uint8_t size = 4;
    bool expect = false;
    bool sure = false;        // a Load or Store whose Host was checked
    bool algebraic = false;   // a Load of 16 bits, sign-extended
    bool reversed = false;    // little-endian
    bool write = false;       // Host: for a store
    Ref a = kNoRef;
    Ref b = kNoRef;
    Ref c = kNoRef;
    Ref value = kNoRef;
    int32_t imm = 0;
    uint32_t aux = 0;
    uint16_t exit = 0xFFFF;   // before the instruction (the guards: where the branch goes otherwise)
    uint16_t after = 0xFFFF;  // after it
    uint32_t pc = 0;          // of the instruction, where a call is made for it
    uint32_t cycles = 0;      // from the trace's start to that instruction's end
};

inline constexpr uint32_t kNoBranch = 1;  // (no pc is odd)

enum class ExitKind : uint8_t {
    Link,     // to `pc`, by a patchable jump
    Bail,     // the state before the instruction at `pc`, which the interpreter then runs
    Event,    // to the engine, to go on at `pc`
    Dynamic,  // to the address `target` & ~3
};

struct Exit {
    ExitKind kind = ExitKind::Link;
    uint32_t pc = 0;
    uint32_t cycles = 0;  // the trace's cost up to here
    // a Link's that is the way of the conditional branch at `branch` the trace does not follow: whether it is taken here
    uint32_t branch = kNoBranch;
    bool taken = false;
    // kNoRef: as it is in memory
    std::array<Ref, kWords> words{};
    std::array<Ref, 8> fields{};
    Ref ca = kNoRef;
    Ref target = kNoRef;
    Spe spe = Spe::None;
    Ref spe_a = kNoRef;
    Ref spe_b = kNoRef;
};

struct Trace {
    std::vector<Node> nodes;
    std::vector<Exit> exits;
    std::vector<Insn> interpreted;
    uint32_t cycles = 0;  // the whole path's
    uint32_t head = 0;
};

Trace build_ir(const Path& path, const Mode& mode);

}  // namespace sim::e200::jit
