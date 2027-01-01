// The domain in which a value is a node (mcore/semantics.h): what one instruction becomes before native code is found
// for it (native_forms.h).
//
// An Effect is all that the instruction leaves behind, each a node over the state as it was before it. What native code
// never does itself leaves `supported` false, and a helper runs the instruction. Constants fold as they are made.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "mcore/isa.h"
#include "mcore/semantics.h"

namespace sim::mcore::jit {

struct Node {
    enum class Kind : uint8_t {
        Constant,   // number
        Register,   // number: before the instruction
        Condition,  // before the instruction
        Loaded,     // what the instruction's access `number` read
        Literal,    // the word of the code at `number`
        Control,    // control register `number`
        Add, Subtract, Multiply, Divide, And, Or, Xor, Not,
        AddWithCarry, SubtractWithCarry,  // a, b and the flag c
        ShiftLeft, ShiftRight, ShiftAlgebraic, RotateLeft,
        LowBytes, Extended,  // the `number` low bytes of a
        LeadingZeros, ReversedBits,
        Select,      // the flag c ? a : b
        FromFlag,    // 0 or 1
        CodeAddress,  // a without bit 0
        // flags
        CarryOf,  // of the AddWithCarry or SubtractWithCarry a
        Flip, Both, Less, SignedLess, Equal, Zero, Bit,  // (Bit: `number` of a)
    };
    static constexpr uint8_t kNone = 0xFF;

    Kind kind = Kind::Constant;
    uint8_t a = kNone;
    uint8_t b = kNone;
    uint8_t c = kNone;
    uint32_t number = 0;

    constexpr bool operator==(const Node&) const = default;
};

struct Effect {
    static constexpr uint8_t kNone = Node::kNone;
    static constexpr size_t kNodes = 96;
    static constexpr size_t kAccesses = 17;  // an ldm's or stm's from r15

    struct Access {
        uint8_t at = kNone;
        uint8_t bytes = 4;
        uint8_t value = kNone;  // of a store
    };
    enum class Exit : uint8_t { None, Jump, Call, JumpIf };

    std::array<Node, kNodes> nodes{};
    size_t count = 0;
    bool supported = true;

    std::array<uint8_t, kRegisters> registers{};  // what each is after it, or kNone: as it was
    uint8_t condition = kNone;
    std::array<Access, kAccesses> accesses{};  // all of them loads, or stores
    size_t access_count = 0;
    bool stores = false;
    uint8_t control = kNone;  // what control register `control_number` becomes
    uint32_t control_number = 0;

    Exit exit = Exit::None;
    uint8_t to = kNone;   // where, or for JumpIf the flag
    uint32_t target = 0;  // of JumpIf

    constexpr Effect() { registers.fill(kNone); }

    constexpr const Node& operator[](uint8_t n) const { return nodes[n]; }
};

class Expressions {
   public:
    using Kind = Node::Kind;
    struct Value { uint8_t node = Node::kNone; };
    struct Flag { uint8_t node = Node::kNone; };

    constexpr Expressions(Effect& to, uint32_t pc) : effect(to), pc_(pc) {}

    Effect& effect;

    static constexpr bool stopped() { return false; }
    constexpr uint32_t pc() const { return pc_; }

    // ---------------------------------------------------------------------------------- registers
    constexpr Value gpr(unsigned n) {
        const uint8_t written = effect.registers[n];
        return {written != Node::kNone ? written : node({.kind = Kind::Register, .number = n})};
    }
    constexpr void set_gpr(unsigned n, Value v) { effect.registers[n] = v.node; }
    constexpr Flag condition() {
        return {effect.condition != Node::kNone ? effect.condition : node({.kind = Kind::Condition})};
    }
    constexpr void set_condition(Flag f) { effect.condition = f.node; }

    // ---------------------------------------------------------------------------------- arithmetic
    constexpr Value constant(uint32_t v) { return {node({.kind = Kind::Constant, .number = v})}; }
    constexpr Value add(Value a, Value b) {
        return folded(Kind::Add, a, b, [](uint32_t x, uint32_t y) { return x + y; });
    }
    constexpr Value subtract(Value a, Value b) {
        return folded(Kind::Subtract, a, b, [](uint32_t x, uint32_t y) { return x - y; });
    }
    constexpr Sum<Value, Flag> add(Value a, Value b, Flag carry) { return sum(Kind::AddWithCarry, a, b, carry); }
    constexpr Sum<Value, Flag> subtract(Value a, Value b, Flag no_borrow) {
        return sum(Kind::SubtractWithCarry, a, b, no_borrow);
    }
    constexpr Value multiply(Value a, Value b) { return binary(Kind::Multiply, a, b); }
    template <bool kSigned>
    constexpr Value divide(Value a, Value b) { return binary(Kind::Divide, a, b); }
    constexpr Value both_bits(Value a, Value b) {
        return folded(Kind::And, a, b, [](uint32_t x, uint32_t y) { return x & y; });
    }
    constexpr Value either_bit(Value a, Value b) { return binary(Kind::Or, a, b); }
    constexpr Value one_bit(Value a, Value b) { return binary(Kind::Xor, a, b); }
    constexpr Value complement(Value a) { return unary(Kind::Not, a); }
    template <unsigned S>
    constexpr Value low(Value a) { return unary(Kind::LowBytes, a, S); }
    template <unsigned S>
    constexpr Value extended(Value a) { return unary(Kind::Extended, a, S); }
    constexpr Value leading_zeros(Value a) { return unary(Kind::LeadingZeros, a); }
    constexpr Value reversed_bits(Value a) { return unary(Kind::ReversedBits, a); }
    constexpr Value shift_left(Value a, Value n) { return binary(Kind::ShiftLeft, a, n); }
    constexpr Value shift_right(Value a, Value n) { return binary(Kind::ShiftRight, a, n); }
    constexpr Value shift_algebraic(Value a, Value n) { return binary(Kind::ShiftAlgebraic, a, n); }
    constexpr Value rotated(Value a, unsigned n) { return unary(Kind::RotateLeft, a, n); }
    constexpr Value select(Flag f, Value a, Value b) {
        return {node({.kind = Kind::Select, .a = a.node, .b = b.node, .c = f.node})};
    }
    constexpr Value number(Flag f) { return {node({.kind = Kind::FromFlag, .a = f.node})}; }

    // ---------------------------------------------------------------------------------- flags
    constexpr Flag is(Flag f, bool what) { return what ? f : Flag{node({.kind = Kind::Flip, .a = f.node})}; }
    constexpr Flag both(Flag f, Flag g) { return {node({.kind = Kind::Both, .a = f.node, .b = g.node})}; }
    template <bool kSigned>
    constexpr Flag less(Value a, Value b) { return {binary(kSigned ? Kind::SignedLess : Kind::Less, a, b).node}; }
    constexpr Flag equal(Value a, Value b) { return {binary(Kind::Equal, a, b).node}; }
    constexpr Flag zero(Value a) { return {unary(Kind::Zero, a).node}; }
    constexpr Flag bit(Value a, unsigned n) { return {unary(Kind::Bit, a, n).node}; }

    // ---------------------------------------------------------------------------------- memory
    template <unsigned S>
    constexpr Value load(Value at) {
        const auto n = uint32_t(effect.access_count);
        access({.at = at.node, .bytes = S});
        return {node({.kind = Kind::Loaded, .number = n})};
    }
    template <unsigned S>
    constexpr void store(Value at, Value v) {
        effect.stores = true;
        access({.at = at.node, .bytes = S, .value = v.node});
    }
    constexpr Value literal(uint32_t address) { return {node({.kind = Kind::Literal, .number = address})}; }
    struct List {};
    static constexpr List list(bool) { return {}; }

    // ---------------------------------------------------------------------------------- control
    constexpr void divide_by_zero_if(Flag) { effect.supported = false; }
    constexpr Value code_address(Value v) { return unary(Kind::CodeAddress, v); }
    constexpr void branch(const Insn&, uint32_t to, Flag f) { leave(Effect::Exit::JumpIf, f.node, to); }
    constexpr void jump(const Insn&, Value to) { leave(Effect::Exit::Jump, to.node); }
    constexpr void call(const Insn&, Value to) { leave(Effect::Exit::Call, to.node); }
    // (native code for a control register asks for the supervisor mode first)
    static constexpr void privileged() {}
    constexpr Value control_register(unsigned n) { return {node({.kind = Kind::Control, .number = n})}; }
    constexpr void set_control_register(unsigned n, Value v) {
        effect.control = v.node;
        effect.control_number = n;
    }
    constexpr void change_flags(bool, uint32_t) { effect.supported = false; }
    constexpr void hold_interrupts() { effect.supported = false; }

   private:
    constexpr uint8_t node(const Node& n) {
        for (size_t i = 0; i < effect.count; i++) {
            if (effect.nodes[i] == n) {
                return uint8_t(i);
            }
        }
        effect.nodes.at(effect.count) = n;
        return uint8_t(effect.count++);
    }
    constexpr Value unary(Kind kind, Value a, uint32_t number = 0) {
        return {node({.kind = kind, .a = a.node, .number = number})};
    }
    constexpr Value binary(Kind kind, Value a, Value b) { return {node({.kind = kind, .a = a.node, .b = b.node})}; }
    constexpr Value folded(Kind kind, Value a, Value b, const auto& compute) {
        const Node& x = effect[a.node];
        const Node& y = effect[b.node];
        return x.kind == Kind::Constant && y.kind == Kind::Constant ? constant(compute(x.number, y.number))
                                                                    : binary(kind, a, b);
    }
    constexpr Sum<Value, Flag> sum(Kind kind, Value a, Value b, Flag c) {
        const Value v{node({.kind = kind, .a = a.node, .b = b.node, .c = c.node})};
        return {v, {unary(Kind::CarryOf, v).node}};
    }
    constexpr void access(const Effect::Access& a) { effect.accesses.at(effect.access_count++) = a; }
    constexpr void leave(Effect::Exit exit, uint8_t to, uint32_t target = 0) {
        effect.exit = exit;
        effect.to = to;
        effect.target = target;
    }

    uint32_t pc_;
};

}  // namespace sim::mcore::jit
