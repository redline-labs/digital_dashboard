// The domain in which a value is an expression (semantics.h): what an instruction does, written down for the translator.
//
// An instruction's Effects are what it leaves: the registers' new values, the flags', at most one store, and where it goes.
// Loads are kept in order, because each may turn out to be a device's; the store comes after all of them.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "hcs12/isa.h"
#include "hcs12/semantics.h"

namespace sim::hcs12::jit {

enum class NodeKind : uint8_t {
    Constant,
    Register,  // `reg`, as the instruction found it: A, B, D, X, Y, SP
    Load,      // a: the address
    Add, Subtract,  // a, b, and `flag` if there is a carry in
    And, Or, Xor,
    Step,      // a + number
    Shift,     // a, by one, as `shift` says
    Multiply, MultiplySigned,
    Chosen,    // flag ? a : b
    High, Low, Joined, Extended, HighWord, LowWord,
};

enum class ShiftKind : uint8_t { Left, Right, RightSigned, RotateLeft, RotateRight };
template <Op kOp>
constexpr ShiftKind shift_kind() {
    if constexpr (kOp == Op::Asl) {
        return ShiftKind::Left;
    } else if constexpr (kOp == Op::Lsr) {
        return ShiftKind::Right;
    } else if constexpr (kOp == Op::Asr) {
        return ShiftKind::RightSigned;
    } else if constexpr (kOp == Op::Rol) {
        return ShiftKind::RotateLeft;
    } else {
        static_assert(kOp == Op::Ror);
        return ShiftKind::RotateRight;
    }
}

using NodeId = int;  // in Effects::nodes
using FlagId = int;  // in Effects::flags
inline constexpr int kNoNode = -1;

struct Node {
    NodeKind kind = NodeKind::Constant;
    uint8_t size = 0;  // in bytes, where the operation has one
    Reg reg = Reg::A;
    ShiftKind shift = ShiftKind::Left;
    NodeId a = kNoNode;
    NodeId b = kNoNode;
    FlagId flag = kNoNode;
    uint32_t number = 0;
};

enum class FlagKind : uint8_t {
    Known,  // number
    Status,  // of the CCR, as the instruction found it: number is the mask
    Zero, Sign,  // of `node`, of `size` bytes
    Bit,         // `number` of it
    Carry, Half, Overflow,  // of an Add or Subtract
    Either, Differ,         // f, g
};

struct FlagNode {
    FlagKind kind = FlagKind::Known;
    uint8_t size = 0;
    NodeId node = kNoNode;
    FlagId f = kNoNode;
    FlagId g = kNoNode;
    uint32_t number = 0;
};

struct Effects {
    std::vector<Node> nodes;
    std::vector<FlagNode> flags;

    std::vector<NodeId> loads;
    NodeId store_at = kNoNode;
    NodeId store_value = kNoNode;
    uint8_t store_size = 0;

    // The registers' last values, or kNoNode. D is either `d` or the halves.
    NodeId d = kNoNode, a = kNoNode, b = kNoNode, x = kNoNode, y = kNoNode, sp = kNoNode;

    uint8_t flags_set = 0;  // of the CCR
    Status<FlagId> status{kNoNode, kNoNode, kNoNode, kNoNode, kNoNode};
    uint8_t flags_used = 0;

    FlagId condition = kNoNode;  // of a branch to the instruction's target, taken if it is `when`
    bool when = false;
    NodeId jump = kNoNode;
};

class Recorder {
   public:
    struct Value {
        NodeId id;
    };
    struct Flag {
        FlagId id;
    };

    explicit Recorder(Effects& e) : e_(e) {
    }
    // Something in it has no expression.
    bool failed() const {
        return failed_;
    }

    // ---------------------------------------------------------------------------------- registers
    Value get(Reg r) {
        switch (r) {
            case Reg::A: return e_.a != kNoNode ? Value{e_.a} : e_.d != kNoNode ? high({e_.d}) : leaf(r);
            case Reg::B: return e_.b != kNoNode ? Value{e_.b} : e_.d != kNoNode ? low({e_.d}) : leaf(r);
            case Reg::D: return e_.d != kNoNode ? Value{e_.d} : e_.a != kNoNode || e_.b != kNoNode ? joined(get(Reg::A), get(Reg::B)) : leaf(r);
            case Reg::X: return e_.x != kNoNode ? Value{e_.x} : leaf(r);
            case Reg::Y: return e_.y != kNoNode ? Value{e_.y} : leaf(r);
            case Reg::Sp: return e_.sp != kNoNode ? Value{e_.sp} : leaf(r);
            case Reg::Ccr: failed_ = true; break;
            case Reg::Tmp: case Reg::Pc: break;
        }
        return constant<2>(0);
    }
    void set(Reg r, Value v) {
        switch (r) {
            case Reg::A: split(); e_.a = v.id; return;
            case Reg::B: split(); e_.b = v.id; return;
            case Reg::D: e_.d = v.id; e_.a = e_.b = kNoNode; return;
            case Reg::X: e_.x = v.id; return;
            case Reg::Y: e_.y = v.id; return;
            case Reg::Sp: e_.sp = v.id; return;
            case Reg::Ccr: failed_ = true; return;
            case Reg::Tmp: case Reg::Pc: return;
        }
    }
    Value pc_after(const Insn& in) { return constant<2>(in.next); }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    Value constant(uint32_t v) {
        return make({.kind = NodeKind::Constant, .size = S, .number = S == 4 ? v : v & ((1u << (8 * (S & 3))) - 1)});
    }
    template <unsigned S>
    Sum<Value, Flag> add(Value a, Value b) { return sum(make({.kind = NodeKind::Add, .size = S, .a = a.id, .b = b.id})); }
    template <unsigned S>
    Sum<Value, Flag> add(Value a, Value b, Flag carry) {
        return sum(make({.kind = NodeKind::Add, .size = S, .a = a.id, .b = b.id, .flag = carry.id}));
    }
    template <unsigned S>
    Sum<Value, Flag> subtract(Value a, Value b) {
        return sum(make({.kind = NodeKind::Subtract, .size = S, .a = a.id, .b = b.id}));
    }
    template <unsigned S>
    Sum<Value, Flag> subtract(Value a, Value b, Flag borrow) {
        return sum(make({.kind = NodeKind::Subtract, .size = S, .a = a.id, .b = b.id, .flag = borrow.id}));
    }
    Value both_bits(Value a, Value b) { return make({.kind = NodeKind::And, .a = a.id, .b = b.id}); }
    Value either_bit(Value a, Value b) { return make({.kind = NodeKind::Or, .a = a.id, .b = b.id}); }
    Value one_bit(Value a, Value b) { return make({.kind = NodeKind::Xor, .a = a.id, .b = b.id}); }
    template <unsigned S>
    Value step(Value v, int by) {
        const Node n = e_.nodes[size_t(v.id)];
        if (n.kind == NodeKind::Constant) {
            return constant<S>(n.number + uint32_t(by));
        }
        if (n.kind == NodeKind::Step && n.size == S) {
            return step<S>({n.a}, int(n.number) + by);
        }
        const uint32_t number = uint32_t(by) & (S == 1 ? 0xFFu : 0xFFFFu);
        return number == 0 ? v : make({.kind = NodeKind::Step, .size = S, .a = v.id, .number = number});
    }
    template <Op kOp, unsigned S>
    Value shifted(Value v) {
        const bool carries = kOp == Op::Rol || kOp == Op::Ror;
        return make({.kind = NodeKind::Shift, .size = S, .shift = shift_kind<kOp>(), .a = v.id, .flag = carries ? status(ccr::kC).id : kNoNode});
    }
    Value multiply(Value a, Value b) { return make({.kind = NodeKind::Multiply, .a = a.id, .b = b.id}); }
    Value multiply_signed(Value a, Value b) { return make({.kind = NodeKind::MultiplySigned, .a = a.id, .b = b.id}); }
    Value chosen(Flag f, Value a, Value b) { return make({.kind = NodeKind::Chosen, .a = a.id, .b = b.id, .flag = f.id}); }
    Value high(Value w) {
        const Node& n = e_.nodes[size_t(w.id)];
        return n.kind == NodeKind::Joined ? Value{n.a} : make({.kind = NodeKind::High, .a = w.id});
    }
    Value low(Value w) {
        const Node& n = e_.nodes[size_t(w.id)];
        return n.kind == NodeKind::Joined ? Value{n.b} : make({.kind = NodeKind::Low, .a = w.id});
    }
    Value joined(Value h, Value l) { return make({.kind = NodeKind::Joined, .a = h.id, .b = l.id}); }
    Value extended(Value v) { return make({.kind = NodeKind::Extended, .a = v.id}); }
    Value high_word(Value l) { return make({.kind = NodeKind::HighWord, .a = l.id}); }
    Value low_word(Value l) { return make({.kind = NodeKind::LowWord, .a = l.id}); }

    // These are the interpreter's to do.
    template <Op kOp>
    Division<Value, Flag> divide(Value, Value, Value) {
        failed_ = true;
        const Value v = constant<2>(0);
        const Flag f = known(false);
        return {v, v, {f, f, f, f, f}};
    }
    Sum<Value, Flag> adjusted(Value a, Flag, Flag) {
        failed_ = true;
        return add<1>(a, a);
    }
    template <unsigned S>
    Interpolation<Value, Flag> between(Value from, Value, Value) {
        failed_ = true;
        return {from, known(false)};
    }
    void mask_interrupts() { failed_ = true; }

    // ---------------------------------------------------------------------------------- flags
    Flag known(bool f) { return make({.kind = FlagKind::Known, .number = f ? 1u : 0u}); }
    template <unsigned S>
    Flag zero(Value v) { return make({.kind = FlagKind::Zero, .size = S, .node = v.id}); }
    template <unsigned S>
    Flag sign(Value v) { return make({.kind = FlagKind::Sign, .size = S, .node = v.id}); }
    template <unsigned S>
    Flag bit(Value v, unsigned n) { return make({.kind = FlagKind::Bit, .size = S, .node = v.id, .number = n}); }
    Flag either(Flag f, Flag g) { return make({.kind = FlagKind::Either, .f = f.id, .g = g.id}); }
    Flag differ(Flag f, Flag g) {
        const FlagNode& n = e_.flags[size_t(f.id)];
        return n.kind == FlagKind::Known && n.number == 0 ? g : make({.kind = FlagKind::Differ, .f = f.id, .g = g.id});
    }
    Flag status(uint8_t mask) {
        e_.flags_used |= mask;
        return make({.kind = FlagKind::Status, .number = mask});
    }
    void set_flags(uint8_t mask, const Status<Flag>& s) {
        e_.flags_set = mask;
        e_.status = {s.h.id, s.n.id, s.z.id, s.v.id, s.c.id};
    }

    // ---------------------------------------------------------------------------------- memory, control
    template <unsigned S>
    Value load(Value at) {
        failed_ = failed_ || S > 2 || e_.store_at != kNoNode;
        const Value v = make({.kind = NodeKind::Load, .size = S, .a = at.id});
        e_.loads.push_back(v.id);
        return v;
    }
    template <unsigned S>
    void store(Value at, Value v) {
        failed_ = failed_ || S > 2 || e_.store_at != kNoNode;
        e_.store_at = at.id;
        e_.store_value = v.id;
        e_.store_size = S;
    }
    void branch(const Insn&, Flag f, bool when) {
        e_.condition = f.id;
        e_.when = when;
    }
    void jump(Value to) { e_.jump = to.id; }

   private:
    Value leaf(Reg r) { return make({.kind = NodeKind::Register, .reg = r}); }
    void split() {
        if (e_.d != kNoNode) {
            const Value a = high({e_.d});
            const Value b = low({e_.d});
            e_.a = a.id;
            e_.b = b.id;
            e_.d = kNoNode;
        }
    }
    Sum<Value, Flag> sum(Value v) {
        return {v, make({.kind = FlagKind::Carry, .node = v.id}), make({.kind = FlagKind::Half, .node = v.id}),
                make({.kind = FlagKind::Overflow, .node = v.id})};
    }
    Value make(const Node& n) {
        e_.nodes.push_back(n);
        return {NodeId(e_.nodes.size()) - 1};
    }
    Flag make(const FlagNode& n) {
        e_.flags.push_back(n);
        return {FlagId(e_.flags.size()) - 1};
    }

    Effects& e_;
    bool failed_ = false;
};

// Nothing for an instruction that is the interpreter's.
inline std::optional<Effects> effects_of(const Insn& in) {
    if (!has_shared_semantics(in.op)) {
        return std::nullopt;
    }
    Effects e;
    Recorder d(e);
    if (!perform(d, in) || d.failed()) {
        return std::nullopt;
    }
    return e;
}

}  // namespace sim::hcs12::jit
