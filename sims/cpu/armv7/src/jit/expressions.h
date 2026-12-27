// The domain in which a value is a node (semantics.h): what one instruction becomes before it is host code.
//
// An Effect is all that the instruction leaves behind -- registers, flags, memory, where it goes -- each a node over
// the state as it was before it. So a backend may do it in any order that loses none of the old state too early, once
// nothing can fault any more. What a backend has no use for here (the exclusives, an unprivileged access, an exception
// return) leaves `supported` false, and the step helper has the instruction.
//
// Nodes come after what they are made of. Constants fold as they are made, and what is made twice is one node.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

#include "armv7/isa.h"
#include "armv7/semantics.h"

namespace sim::armv7::jit {

struct Node {
    enum class Kind : uint8_t {
        Constant,  // number
        // the state before the instruction
        Register,  // number
        Element,   // `bytes` of the extension registers, `number` bytes from the start of D0
        OldFlag,   // number: a FlagName
        Fpscr,
        Loaded,  // number: the access
        // of words, and of longs where `bytes` is 8
        Add, Subtract, And, Or, Xor, Not,
        // of words
        AddWithCarry, SubtractWithCarry,  // a, b, and the flag c
        Multiply, ShiftLeft, ShiftRight, ShiftAlgebraic, RotateRight, LeadingZeros, BytesReversed,
        Extended,  // the `number` low bytes of a, with their sign
        // to longs and from them
        Product, SignedProduct, Widened, SignWidened, Joined,  // (a the high half)
        Repeated,                                              // the `number` low bytes of a
        Part,                                                  // 32 bits of a, from bit `number`
        Select,  // the flag c ? a : b; of words or of flags
        // floats, of 4 or 8 bytes
        FloatSum, FloatDifference, FloatProduct, FloatQuotient, FloatNegative, FloatMagnitude, FloatRoot,
        ToDouble, ToSingle, FromInteger, FromUnsigned, ToInteger, ToUnsigned,
        // flags: words that are 0 or 1
        Carried, NoBorrow, SumOverflows, DifferenceOverflows,  // of a and b (c: their sum, if a carry went into it)
        CarryOf,                                               // of the AddWithCarry or SubtractWithCarry a
        Zero, Equal, Less, SignedLess, Bit, Flip,              // (bit: `number`)
    };
    enum FlagName : uint8_t { kN, kZ, kC, kV, kGe0 };
    static constexpr uint8_t kNone = 0xFF;

    Kind kind = Kind::Constant;
    uint8_t bytes = 4;
    uint8_t a = kNone;
    uint8_t b = kNone;
    uint8_t c = kNone;
    uint64_t number = 0;

    constexpr bool operator==(const Node&) const = default;
};

struct Effect {
    static constexpr uint8_t kNone = Node::kNone;
    static constexpr size_t kNodes = 160;
    static constexpr size_t kAccesses = 32;

    struct Access {
        uint8_t at = kNone;
        uint8_t bytes = 4;
        uint8_t aligned = 1;  // what the address must be a multiple of
        uint8_t value = kNone;  // of a store
    };
    struct ExtensionWrite {
        uint16_t from = 0;  // the first byte, from the start of D0
        uint8_t bytes = 4;
        uint8_t value = kNone;
    };
    enum class Exit : uint8_t { None, Jump, Exchange, JumpIf };

    std::array<Node, kNodes> nodes;
    size_t count = 0;
    bool supported = true;

    std::array<uint8_t, 15> registers;  // what each is afterwards; kNone: as it was. So with the flags.
    uint8_t nz = kNone;                 // the value that they are of
    uint8_t carry = kNone;
    uint8_t overflow = kNone;
    uint8_t saturated = kNone;  // Q is set if this flag is

    std::array<Access, kAccesses> accesses;  // all of them loads, or stores
    size_t access_count = 0;
    bool stores = false;

    bool uses_extension = false;
    std::array<ExtensionWrite, kAccesses> extension;
    size_t extension_count = 0;
    bool compares = false;  // the floats a and b, to the FPSCR
    bool compares_any = false;
    uint8_t compared_a = kNone;
    uint8_t compared_b = kNone;
    bool takes_comparison = false;  // the FPSCR's flags to the CPSR

    Exit exit = Exit::None;
    uint8_t to = kNone;    // where, or for JumpIf the flag
    uint32_t target = 0;   // of JumpIf

    Effect() { registers.fill(kNone); }
    // As if new. (The nodes behind `count` are nobody's.)
    void clear() {
        count = access_count = extension_count = 0;
        supported = true;
        registers.fill(kNone);
        nz = carry = overflow = saturated = to = kNone;
        stores = uses_extension = compares = takes_comparison = false;
        exit = Exit::None;
    }

    const Node& operator[](uint8_t n) const { return nodes[n]; }
    bool is_constant(uint8_t n) const { return nodes[n].kind == Node::Kind::Constant; }
    bool sets_flags() const { return nz != kNone || carry != kNone || overflow != kNone || takes_comparison; }
};

class Expressions {
   public:
    using Kind = Node::Kind;
    struct Value { uint8_t node = Node::kNone; };
    struct Long { uint8_t node = Node::kNone; };
    struct Flag { uint8_t node = Node::kNone; };

    // `page`: the host's view of the page the instruction is on, or null (a load from there is a constant)
    Expressions(Effect& to, uint32_t pc, const uint8_t* page) : effect(to), pc_(pc), page_(page) { effect.clear(); }

    Effect& effect;

    static constexpr bool stopped() { return false; }
    uint32_t pc() const { return pc_; }

    // -------------------------------------------------------------------------------------------- registers
    Value gpr(unsigned n) {
        if (n >= 15) {
            return {unsupported()};
        }
        const uint8_t written = effect.registers[n];
        return {written != Node::kNone ? written : make({.kind = Kind::Register, .number = n})};
    }
    void set_gpr(unsigned n, Value v) {
        if (n >= 15) {
            unsupported();
        } else {
            effect.registers[n] = v.node;
        }
    }

    // ---------------------------------------------------------------------------------------------- numbers
    Value constant(uint32_t v) { return {number(v)}; }
    Value add(Value a, Value b) { return {sum(a.node, b.node, 4)}; }
    Value subtract(Value a, Value b) { return {difference(a.node, b.node, 4)}; }
    Value step(Value a, uint32_t by) {
        const Node& n = effect[a.node];
        if (n.kind == Kind::Add && effect.is_constant(n.b)) {
            return step({n.a}, by + word(n.b));
        }
        return add(a, constant(by));
    }
    Value multiply(Value a, Value b) { return {binary(Kind::Multiply, a.node, b.node)}; }
    Sum<Value, Flag> add(Value a, Value b, Flag c) {
        const uint8_t r = binary(Kind::AddWithCarry, a.node, b.node, c.node);
        return {{r}, {unary(Kind::CarryOf, r)}};
    }
    Sum<Value, Flag> subtract(Value a, Value b, Flag c) {
        const uint8_t r = binary(Kind::SubtractWithCarry, a.node, b.node, c.node);
        return {{r}, {unary(Kind::CarryOf, r)}};
    }
    Flag carried(Value a, Value b, Value) {
        return is(b, 0) ? known(false) : Flag{binary(Kind::Carried, a.node, b.node)};
    }
    Flag no_borrow(Value a, Value b) {
        return is(b, 0) ? known(true) : Flag{binary(Kind::NoBorrow, a.node, b.node)};
    }
    Flag sum_overflows(Value a, Value b) {
        return is(b, 0) ? known(false) : Flag{binary(Kind::SumOverflows, a.node, b.node)};
    }
    Flag difference_overflows(Value a, Value b) {
        return is(b, 0) ? known(false) : Flag{binary(Kind::DifferenceOverflows, a.node, b.node)};
    }
    Flag sum_overflows(Value a, Value b, Value r) {
        return {binary(Kind::SumOverflows, a.node, b.node, r.node)};
    }
    Flag difference_overflows(Value a, Value b, Value r) {
        return {binary(Kind::DifferenceOverflows, a.node, b.node, r.node)};
    }
    Value both_bits(Value a, Value b) { return {bits(Kind::And, a.node, b.node, 4)}; }
    Value either_bit(Value a, Value b) { return {bits(Kind::Or, a.node, b.node, 4)}; }
    Value one_bit(Value a, Value b) { return {bits(Kind::Xor, a.node, b.node, 4)}; }
    Value complement(Value a) {
        return effect.is_constant(a.node) ? constant(~word(a.node)) : Value{unary(Kind::Not, a.node)};
    }
    template <unsigned S>
    Value extended(Value a) {
        if (effect.is_constant(a.node)) {
            const unsigned above = 32 - 8 * S;
            return constant(uint32_t(int32_t(word(a.node) << above) >> above));
        }
        return {unary(Kind::Extended, a.node, 4, S)};
    }
    Value shift_left(Value a, Value n) { return shifted(Kind::ShiftLeft, a, n); }
    Value shift_right(Value a, Value n) { return shifted(Kind::ShiftRight, a, n); }
    Value shift_algebraic(Value a, Value n) { return shifted(Kind::ShiftAlgebraic, a, n); }
    Value rotate_right(Value a, Value n) { return shifted(Kind::RotateRight, a, n); }
    Value leading_zeros(Value a) { return {unary(Kind::LeadingZeros, a.node)}; }
    Value bytes_reversed(Value a) { return {unary(Kind::BytesReversed, a.node)}; }
    Value bits_reversed(Value a) {  // the bytes, then the bits of each, by halves
        Value v = bytes_reversed(a);
        for (const auto& [mask, n] :
             {std::pair{0x0F0F0F0Fu, 4u}, std::pair{0x33333333u, 2u}, std::pair{0x55555555u, 1u}}) {
            v = either_bit(both_bits(shift_right(v, constant(n)), constant(mask)),
                           shift_left(both_bits(v, constant(mask)), constant(n)));
        }
        return v;
    }
    template <bool kSigned>
    Value saturated(Value a, uint32_t to_bits) {
        const uint32_t most = kSigned ? (1u << (to_bits - 1)) - 1 : (to_bits == 32 ? ~0u : (1u << to_bits) - 1);
        const Value least = constant(kSigned ? ~most : 0);
        if (to_bits >= 32) {  // (of the unsigned ones 31 is the most there is)
            return a;
        }
        return select(less<true>(constant(most), a), constant(most), select(less<true>(a, least), least, a));
    }
    Value saturated_sum(Value a, Value b) { return select(sum_overflows(a, b), limit_for(a), add(a, b)); }
    Value saturated_difference(Value a, Value b) {
        return select(difference_overflows(a, b), limit_for(a), subtract(a, b));
    }
    Value select(Flag f, Value a, Value b) { return {choice(f.node, a.node, b.node)}; }

    // ------------------------------------------------------------------------------------------------ longs
    template <bool kSigned>
    Long product(Value a, Value b) {
        return {binary(kSigned ? Kind::SignedProduct : Kind::Product, a.node, b.node, Node::kNone, 8)};
    }
    template <bool kSigned>
    Long widened(Value a) {
        if (effect.is_constant(a.node)) {
            return {number(kSigned ? uint64_t(int64_t(int32_t(word(a.node)))) : word(a.node), 8)};
        }
        return {unary(kSigned ? Kind::SignWidened : Kind::Widened, a.node, 8)};
    }
    Long joined(Value high, Value low) {
        if (effect.is_constant(high.node) && effect.is_constant(low.node)) {
            return {number(uint64_t(word(high.node)) << 32 | word(low.node), 8)};
        }
        return is(high, 0) ? widened<false>(low) : Long{make({Kind::Joined, 8, high.node, low.node})};
    }
    Long long_sum(Long a, Long b) { return {sum(a.node, b.node, 8)}; }
    Long long_difference(Long a, Long b) { return {difference(a.node, b.node, 8)}; }
    Value low(Long l) { return part(l, 0); }
    Value middle(Long l) { return part(l, 16); }
    Value high(Long l) { return part(l, 32); }
    Flag fits(Long l) { return equal(high(l), shift_algebraic(low(l), constant(31))); }

    // ------------------------------------------------------------------------------------------------ flags
    Flag known(bool f) { return {number(f ? 1 : 0)}; }
    Flag either(Flag f, Flag g) { return {bits(Kind::Or, f.node, g.node, 4)}; }
    Flag both(Flag f, Flag g) { return {bits(Kind::And, f.node, g.node, 4)}; }
    Flag is(Flag f, bool what) {
        if (what) {
            return f;
        }
        const Node& n = effect[f.node];
        return effect.is_constant(f.node) ? known(n.number == 0)
               : n.kind == Kind::Flip     ? Flag{n.a}
                                          : Flag{unary(Kind::Flip, f.node)};
    }
    Flag choose(Flag f, Flag g, Flag h) { return {choice(f.node, g.node, h.node)}; }
    template <bool kSigned>
    Flag less(Value a, Value b) {
        return {make({kSigned ? Kind::SignedLess : Kind::Less, 4, a.node, b.node})};
    }
    Flag equal(Value a, Value b) { return is(b, 0) ? zero(a) : Flag{make({Kind::Equal, 4, a.node, b.node})}; }
    Flag zero(Value a) {
        return effect.is_constant(a.node) ? known(word(a.node) == 0) : Flag{unary(Kind::Zero, a.node)};
    }
    Flag negative(Value a) { return bit(a, 31); }
    Flag bit(Value a, unsigned n) {
        return effect.is_constant(a.node) ? known((word(a.node) >> n & 1) != 0)
                                          : Flag{unary(Kind::Bit, a.node, 4, uint8_t(n))};
    }
    // (never in an IT block: jit.h)
    static bool sets_flags(const Insn& in) { return in.has(flag::kS | flag::kSOutsideIt); }
    Flag carry() { return effect.carry != Node::kNone ? Flag{effect.carry} : old(Node::kC); }
    Flag greater_or_equal(unsigned k) { return old(uint8_t(Node::kGe0 + k)); }
    void set_greater_or_equal(unsigned, Flag) { unsupported(); }
    void set_carry(Flag f) { effect.carry = f.node == old(Node::kC).node ? Node::kNone : f.node; }
    void set_overflow(Flag f) { effect.overflow = f.node; }
    void set_nz(Value v) { effect.nz = v.node; }
    void set_nz_long(Long v) { effect.nz = v.node; }
    void note_saturation(Flag f) {
        effect.saturated = effect.saturated == Node::kNone ? f.node : either({effect.saturated}, f).node;
    }

    // ----------------------------------------------------------------------------------------------- memory
    template <unsigned S>
    void aligned(Value, bool) { aligned_ = S; }  // (one that is not is for the helper, whatever it makes of it)
    void must_align(Value, uint32_t bytes, bool) { aligned_ = bytes; }
    template <unsigned S>
    Value load(Value ea, bool user) {
        if (user) {
            unsupported();
        }
        if (const auto here = literal(ea, S)) {
            return constant(*here);
        }
        return {access(ea, S, S, Node::kNone, 4)};
    }
    template <unsigned S>
    void store(Value ea, Value v, bool user) {
        if (user) {
            unsupported();
        }
        access(ea, S, S, v.node, 4);
    }
    void mark(Value, unsigned) { unsupported(); }
    Flag claim(Value, unsigned) { return {unsupported()}; }
    void when(Flag, const auto&) { unsupported(); }

    // --------------------------------------------------------------------------------------- where it goes on
    void jump(const Insn&, Value to) { leave(Effect::Exit::Jump, to.node); }
    void exchange(const Insn&, Value to) { leave(Effect::Exit::Exchange, to.node); }
    void jump_if(Flag f, uint32_t to) {
        leave(Effect::Exit::JumpIf, f.node);
        effect.target = to;
    }
    void return_from_exception(const Insn&, Value) { unsupported(); }

    // ------------------------------------------------------------------------------- the extension registers
    void uses_extension(bool system) {
        effect.uses_extension = true;
        if (system) {
            unsupported();
        }
    }
    Long doubleword(unsigned n) { return {extension(8 * n, 8)}; }
    void set_doubleword(unsigned n, Long l) { set_extension(8 * n, 8, l.node); }
    Value element(unsigned n, unsigned S, unsigned k) { return {extension(8 * n + S * k, S)}; }
    void set_element(unsigned n, unsigned S, unsigned k, Value v) { set_extension(8 * n + S * k, S, v.node); }
    Long long_both(Long a, Long b) { return {bits(Kind::And, a.node, b.node, 8)}; }
    Long long_either(Long a, Long b) { return {bits(Kind::Or, a.node, b.node, 8)}; }
    Long long_one(Long a, Long b) { return {bits(Kind::Xor, a.node, b.node, 8)}; }
    Long long_complement(Long a) { return {unary(Kind::Not, a.node, 8)}; }
    Long repeated(Value v, unsigned S) { return {unary(Kind::Repeated, v.node, 8, uint8_t(S))}; }
    Long load_elements(Value ea, unsigned S) { return {access(ea, 8, S, Node::kNone, 8)}; }
    void store_elements(Value ea, unsigned S, Long l) { access(ea, 8, S, l.node, 8); }

    // The floats: a Value or a Long
    template <class F> F float_sum(F a, F b) { return floats(Kind::FloatSum, a, b); }
    template <class F> F float_difference(F a, F b) { return floats(Kind::FloatDifference, a, b); }
    template <class F> F float_product(F a, F b) { return floats(Kind::FloatProduct, a, b); }
    template <class F> F float_quotient(F a, F b) { return floats(Kind::FloatQuotient, a, b); }
    template <class F> F float_negative(F a) { return {unary(Kind::FloatNegative, a.node, kBytes<F>)}; }
    template <class F> F float_magnitude(F a) { return {unary(Kind::FloatMagnitude, a.node, kBytes<F>)}; }
    template <class F> F float_root(F a) { return {unary(Kind::FloatRoot, a.node, kBytes<F>)}; }
    template <class F>
    void compare(F a, F b, bool any) {
        effect.compares = true;
        effect.compares_any = any;
        effect.compared_a = a.node;
        effect.compared_b = b.node;
    }
    void take_comparison() { effect.takes_comparison = true; }
    Long to_double(Value a) { return {unary(Kind::ToDouble, a.node, 8)}; }
    Value to_single(Long l) { return {unary(Kind::ToSingle, l.node)}; }
    Value to_half(Value) { return {unsupported()}; }
    Value from_half(Value) { return {unsupported()}; }
    Value to_integer(auto a, const Fixed& as, bool truncates) {
        // (to the nearest is the FPSCR's way, and the FPSCR's is the helper's)
        return as.fraction == 0 && as.bits == 32 && truncates
                   ? Value{unary(as.is_unsigned ? Kind::ToUnsigned : Kind::ToInteger, a.node)}
                   : Value{unsupported()};
    }
    template <bool kDouble>
    auto from_integer(Value v, const Fixed& as) {
        using F = std::conditional_t<kDouble, Long, Value>;
        return as.fraction == 0 && as.bits == 32
                   ? F{unary(as.is_unsigned ? Kind::FromUnsigned : Kind::FromInteger, v.node, kDouble ? 8 : 4)}
                   : F{unsupported()};
    }
    Value extension_register(uint32_t n) { return {n == 1 ? make({.kind = Kind::Fpscr}) : unsupported()}; }
    void set_extension_register(uint32_t, Value) { unsupported(); }

   private:
    template <class F>
    static constexpr uint8_t kBytes = std::is_same_v<F, Long> ? 8 : 4;

    // (a node all the same, so that what is made of it is one)
    uint8_t unsupported() {
        effect.supported = false;
        return number(0);
    }
    uint8_t make(const Node& n) {
        for (size_t k = 0; k < effect.count; k++) {
            if (effect.nodes[k] == n) {
                return uint8_t(k);
            }
        }
        if (effect.count == Effect::kNodes) {
            effect.supported = false;
            return 0;
        }
        effect.nodes[effect.count] = n;
        return uint8_t(effect.count++);
    }
    uint8_t number(uint64_t v, uint8_t bytes = 4) { return make({.bytes = bytes, .number = v}); }
    uint8_t unary(Kind kind, uint8_t a, uint8_t bytes = 4, uint8_t n = 0) {
        return make({.kind = kind, .bytes = bytes, .a = a, .number = n});
    }
    uint32_t word(uint8_t n) const { return uint32_t(effect[n].number); }
    bool is(Value v, uint64_t n) const { return effect.is_constant(v.node) && effect[v.node].number == n; }

    // A constant is the second operand of what commutes, there and in the flags that are of the same sum
    uint8_t binary(Kind kind, uint8_t a, uint8_t b, uint8_t c = Node::kNone, uint8_t bytes = 4) {
        const bool commutes = kind != Kind::Subtract && kind != Kind::SubtractWithCarry && kind != Kind::NoBorrow &&
                              kind != Kind::DifferenceOverflows;
        if (commutes && effect.is_constant(a)) {
            std::swap(a, b);
        }
        return make({kind, bytes, a, b, c});
    }
    uint8_t sum(uint8_t a, uint8_t b, uint8_t bytes) {
        if (effect.is_constant(a) && effect.is_constant(b)) {
            return folded(effect[a].number + effect[b].number, bytes);
        }
        if (is(Value{a}, 0) || is(Value{b}, 0)) {
            return is(Value{a}, 0) ? b : a;
        }
        return binary(Kind::Add, a, b, Node::kNone, bytes);
    }
    uint8_t difference(uint8_t a, uint8_t b, uint8_t bytes) {
        if (effect.is_constant(a) && effect.is_constant(b)) {
            return folded(effect[a].number - effect[b].number, bytes);
        }
        return is(Value{b}, 0) ? a : binary(Kind::Subtract, a, b, Node::kNone, bytes);
    }
    uint8_t folded(uint64_t v, uint8_t bytes) { return number(bytes == 8 ? v : uint32_t(v), bytes); }
    uint8_t bits(Kind kind, uint8_t a, uint8_t b, uint8_t bytes) {
        if (effect.is_constant(a)) {
            std::swap(a, b);
        }
        if (effect.is_constant(b)) {
            const uint64_t y = effect[b].number;
            if (effect.is_constant(a)) {
                const uint64_t x = effect[a].number;
                return folded(kind == Kind::And ? x & y : kind == Kind::Or ? x | y : x ^ y, bytes);
            }
            if (y == 0) {
                return kind == Kind::And ? b : a;
            }
            if (kind == Kind::And && y == (bytes == 8 ? ~uint64_t(0) : 0xFFFFFFFF)) {
                return a;
            }
        }
        return make({kind, bytes, a, b});
    }
    uint8_t choice(uint8_t f, uint8_t a, uint8_t b) {
        return effect.is_constant(f) ? (effect[f].number != 0 ? a : b) : a == b ? a : make({Kind::Select, 4, a, b, f});
    }
    Value limit_for(Value a) { return one_bit(shift_algebraic(a, constant(31)), constant(0x7FFFFFFF)); }
    Value shifted(Kind kind, Value a, Value by) {
        if (!effect.is_constant(by.node)) {
            return {make({kind, 4, a.node, by.node})};
        }
        uint32_t n = word(by.node);
        if (kind == Kind::RotateRight) {
            n &= 31;
        } else if (n > 31 && kind != Kind::ShiftAlgebraic) {
            return constant(0);
        }
        n = std::min(n, 31u);
        if (n == 0) {
            return a;
        }
        if (effect.is_constant(a.node)) {
            const uint32_t v = word(a.node);
            return constant(kind == Kind::ShiftLeft        ? v << n
                            : kind == Kind::ShiftRight     ? v >> n
                            : kind == Kind::ShiftAlgebraic ? uint32_t(int32_t(v) >> n)
                                                           : std::rotr(v, int(n)));
        }
        return {make({kind, 4, a.node, constant(n).node})};
    }
    Value part(Long l, uint8_t from) {
        if (effect.is_constant(l.node)) {
            return constant(uint32_t(effect[l.node].number >> from));
        }
        return {unary(Kind::Part, l.node, 4, from)};
    }
    Flag old(uint8_t name) { return {make({.kind = Kind::OldFlag, .number = name})}; }

    // What a load from a constant address on the instruction's own page loads: the page is memory (it was decoded
    // from), a page that can be run can be read, and a write to it drops the block.
    std::optional<uint32_t> literal(Value ea, unsigned S) const {
        if (page_ == nullptr || !effect.is_constant(ea.node)) {
            return std::nullopt;
        }
        const uint32_t at = word(ea.node);
        if (at >> 12 != pc_ >> 12 || at % S != 0) {
            return std::nullopt;
        }
        uint32_t v = 0;
        std::memcpy(&v, page_ + (at & 0xFFF), S);
        return v;
    }
    uint8_t access(Value ea, unsigned bytes, unsigned aligned, uint8_t value, uint8_t size) {
        const bool stores = value != Node::kNone;
        if (effect.access_count == Effect::kAccesses || (effect.access_count != 0 && effect.stores != stores)) {
            return unsupported();
        }
        effect.stores = stores;
        const auto k = uint8_t(effect.access_count++);
        effect.accesses[k] = {ea.node, uint8_t(bytes), uint8_t(std::max(aligned, aligned_)), value};
        return stores ? Node::kNone : make({.kind = Kind::Loaded, .bytes = size, .number = k});
    }
    void leave(Effect::Exit how, uint8_t to) {
        effect.exit = how;
        effect.to = to;
    }
    template <class F>
    F floats(Kind kind, F a, F b) {
        return {make({kind, kBytes<F>, a.node, b.node})};
    }

    // Of what has been written to: only the same bytes again
    uint8_t extension(unsigned from, unsigned bytes) {
        for (size_t k = 0; k < effect.extension_count; k++) {
            const Effect::ExtensionWrite& w = effect.extension[k];
            if (from < w.from + w.bytes && w.from < from + bytes) {
                return w.from == from && w.bytes == bytes && bytes >= 4 ? w.value : unsupported();
            }
        }
        return make({.kind = Kind::Element, .bytes = uint8_t(bytes), .number = from});
    }
    void set_extension(unsigned from, unsigned bytes, uint8_t value) {
        if (effect.extension_count == Effect::kAccesses || from + bytes > 256) {
            unsupported();
            return;
        }
        effect.extension[effect.extension_count++] = {uint16_t(from), uint8_t(bytes), value};
    }

    uint32_t pc_;
    const uint8_t* page_;
    unsigned aligned_ = 1;
};

}  // namespace sim::armv7::jit
