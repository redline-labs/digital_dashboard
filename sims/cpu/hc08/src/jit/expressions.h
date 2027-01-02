// The domain in which a value is a node (semantics.h): what one instruction becomes before it is host code.
//
// A node is an operation of the BlockAssembler (block_assembler.h) and, unless it is an effect, a value of up to 32 bits.
// Constants fold as they are made. Reads and writes stay in order; a value nobody uses is not computed. Registers are
// given out in order, each free again after the last use, and expressions_fit.cpp has a static_assert that the six there are
// suffice for every instruction.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "common/jit/jit_error.h"
#include "hc08/jit/block_assembler.h"
#include "hc08/jit/native_abi.h"
#include "hc08/semantics.h"

namespace sim::hc08::jit {

// What the JIT leaves to the interpreter.
constexpr bool is_helper(Op op) {
    switch (op) {
        case Op::Div:
        case Op::Rti:
        case Op::Swi:
        case Op::Tap:
        case Op::Stop:
        case Op::Wait:
        case Op::Illegal:
            return true;
        case Op::Brset:
        case Op::Brclr:
        case Op::Bset:
        case Op::Bclr:
        case Op::Bra:
        case Op::Brn:
        case Op::Bhi:
        case Op::Bls:
        case Op::Bcc:
        case Op::Bcs:
        case Op::Bne:
        case Op::Beq:
        case Op::Bhcc:
        case Op::Bhcs:
        case Op::Bpl:
        case Op::Bmi:
        case Op::Bmc:
        case Op::Bms:
        case Op::Bil:
        case Op::Bih:
        case Op::Bge:
        case Op::Blt:
        case Op::Bgt:
        case Op::Ble:
        case Op::Bsr:
        case Op::Neg:
        case Op::Com:
        case Op::Lsr:
        case Op::Ror:
        case Op::Asr:
        case Op::Lsl:
        case Op::Rol:
        case Op::Dec:
        case Op::Inc:
        case Op::Tst:
        case Op::Clr:
        case Op::Cbeq:
        case Op::Dbnz:
        case Op::Mov:
        case Op::Ldhx:
        case Op::Sthx:
        case Op::Cphx:
        case Op::Aix:
        case Op::Ais:
        case Op::Sub:
        case Op::Cmp:
        case Op::Sbc:
        case Op::Cpx:
        case Op::And:
        case Op::Bit:
        case Op::Lda:
        case Op::Sta:
        case Op::Eor:
        case Op::Adc:
        case Op::Ora:
        case Op::Add:
        case Op::Jmp:
        case Op::Jsr:
        case Op::Ldx:
        case Op::Stx:
        case Op::Mul:
        case Op::Rts:
        case Op::Pula:
        case Op::Psha:
        case Op::Pulx:
        case Op::Pshx:
        case Op::Pulh:
        case Op::Pshh:
        case Op::Clrh:
        case Op::Txs:
        case Op::Tsx:
        case Op::Tax:
        case Op::Txa:
        case Op::Clc:
        case Op::Sec:
        case Op::Cli:
        case Op::Sei:
        case Op::Nop:
        case Op::Nsa:
        case Op::Daa:
        case Op::Tpa:
        case Op::Rsp:
            break;
    }
    return false;
}

struct Node {
    enum class Kind : uint8_t {
        Constant,    // imm
        LoadState,   // imm: the field
        Op,          // a op b
        OpConstant,  // a op imm
        Test,        // a cond imm: 0 or 1
        Read,        // the byte at a
        // effects
        Write,       // b at a
        StoreState,  // a, imm: the field
        Leave,       // to a
        LeaveTo,     // imm: the pc
        LeaveIf,     // to `target` if a cond 0, else to imm
    };
    Kind kind = Kind::Constant;
    JOp op = JOp::Add;
    JCond cond = JCond::Eq;
    uint8_t bytes = 0;  // of a field
    int8_t a = -1;
    int8_t b = -1;
    uint16_t target = 0;
    uint32_t imm = 0;
    uint32_t possible = 0;  // the bits that may be set
    // by finish()
    bool live = false;
    int8_t in_register = -1;
};

class Expressions {
   public:
    using Kind = Node::Kind;
    static constexpr size_t kCapacity = 64;

    struct Value {
        int8_t node = -1;
    };
    // Set if any of the bits of the node that the mask names is; or if none is. Without a node it is known.
    struct Flag {
        int8_t node = -1;
        uint32_t mask = 0;
        bool none = false;
    };
    using Result = Sum<Value, Flag>;

    constexpr explicit Expressions(uint16_t next) : next_(next) {}

    // The instruction was a CLI: an interrupt may be taken after the next one.
    bool unmasked = false;

    // ---------------------------------------------------------------------------------- registers
    constexpr Value a() { return state(A); }
    constexpr Value hx() { return state(Hx); }
    constexpr Value sp() { return state(Sp); }
    constexpr Value x() { return low(hx()); }
    constexpr Value h() { return high(hx()); }
    constexpr void set_a(Value v) { set_state(A, v); }
    constexpr void set_hx(Value v) { set_state(Hx, v); }
    constexpr void set_sp(Value v) { set_state(Sp, v); }
    constexpr void set_x(Value v) { set_hx(make(JOp::Or, make(JOp::And, hx(), 0xFF00), v)); }
    constexpr void set_h(Value v) { set_hx(make(JOp::Or, x(), make(JOp::Shl, v, 8))); }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    constexpr Value constant(uint32_t v) {
        return number(v & kMask<S>);
    }
    template <unsigned S>
    constexpr Result add(Value a, Value b) {
        return added<S>(a, b, make(JOp::Add, a, b));
    }
    template <unsigned S>
    constexpr Result add(Value a, Value b, Flag carry) {
        return added<S>(a, b, make(JOp::Add, make(JOp::Add, a, b), at_bit(carry, 0)));
    }
    template <unsigned S>
    constexpr Result subtract(Value a, Value b) {
        return subtracted<S>(a, b, make(JOp::Sub, a, b));
    }
    template <unsigned S>
    constexpr Result subtract(Value a, Value b, Flag borrow) {
        return subtracted<S>(a, b, make(JOp::Sub, make(JOp::Sub, a, b), at_bit(borrow, 0)));
    }
    constexpr Value both_bits(Value a, Value b) { return make(JOp::And, a, b); }
    constexpr Value either_bit(Value a, Value b) { return make(JOp::Or, a, b); }
    constexpr Value one_bit(Value a, Value b) { return make(JOp::Xor, a, b); }
    constexpr Value complement(Value a) { return make(JOp::Xor, a, 0xFF); }
    constexpr Value swapped(Value a) {
        return make(JOp::Or, make(JOp::And, make(JOp::Shl, a, 4), 0xFF), make(JOp::Shr, a, 4));
    }
    template <unsigned S>
    constexpr Value step(Value v, int by) {
        return make(JOp::And, by < 0 ? make(JOp::Sub, v, uint32_t(-by)) : make(JOp::Add, v, uint32_t(by)), kMask<S>);
    }
    template <Op kOp>
    constexpr Value shifted(Value m) {
        if constexpr (kOp == Op::Lsl || kOp == Op::Rol) {
            const Value r = make(JOp::And, make(JOp::Shl, m, 1), 0xFF);
            return kOp == Op::Rol ? make(JOp::Or, r, at_bit(status(0), 0)) : r;
        } else {
            static_assert(kOp == Op::Lsr || kOp == Op::Ror || kOp == Op::Asr);
            const Value r = make(JOp::Shr, m, 1);
            return kOp == Op::Lsr   ? r
                   : kOp == Op::Ror ? make(JOp::Or, r, at_bit(status(0), 7))
                                    : make(JOp::Or, r, make(JOp::And, m, 0x80));
        }
    }
    constexpr Value multiply(Value a, Value b) { return make(JOp::Mul, a, b); }
    [[noreturn]] static constexpr Division<Value, Flag> divide(Value, Value) { the_interpreters(); }
    constexpr Value times(Flag f, uint8_t n) { return make(JOp::Mul, at_bit(f, 0), n); }
    constexpr Value high(Value w) { return make(JOp::Shr, w, 8); }
    constexpr Value low(Value w) { return make(JOp::And, w, 0xFF); }
    constexpr Value joined(Value h, Value l) { return make(JOp::Or, make(JOp::Shl, h, 8), l); }

    // ---------------------------------------------------------------------------------- flags
    static constexpr Flag known(bool f) { return {-1, 0, f}; }
    template <unsigned S>
    static constexpr Flag zero(Value v) {
        return {v.node, kMask<S>, true};
    }
    template <unsigned S>
    static constexpr Flag sign(Value v) {
        return {v.node, kTop<S>, false};
    }
    template <unsigned S>
    static constexpr Flag bit(Value v, unsigned n) {
        return {v.node, 1u << n, false};
    }
    constexpr Flag equal(Value a, Value b) { return zero<1>(make(JOp::Xor, a, b)); }
    constexpr Flag above(Value a, uint8_t n) {
        return {push_node({.kind = Kind::Test, .cond = JCond::Gtu, .a = a.node, .imm = n, .possible = 1}).node, 1, false};
    }
    constexpr Flag either(Flag f, Flag g) {
        if (f.node >= 0 && f.node == g.node && !f.none && !g.none) {
            return {f.node, f.mask | g.mask, false};
        }
        return {make(JOp::Or, at_bit(f, 0), at_bit(g, 0)).node, 1, false};
    }
    constexpr Flag differ(Flag f, Flag g) {
        if (f.node < 0) {
            return f.none ? Flag{g.node, g.mask, !g.none} : g;
        }
        // where one of them is already
        const unsigned at = std::has_single_bit(f.mask) && !f.none ? unsigned(std::countr_zero(f.mask)) : 0;
        return {make(JOp::Xor, at_bit(f, at, true), at_bit(g, at, true)).node, 1u << at, false};
    }
    constexpr Flag status(unsigned n) { return {state(Ccr).node, 1u << n, false}; }
    static constexpr Flag irq_pin() { return known(true); }  // (as every environment here has it)
    template <uint8_t kNames>
    constexpr void set_flags(const Status<Flag>& f) {
        Value all = make(JOp::And, state(Ccr), 0xFFu & ~uint32_t{kNames});
        uint32_t set = 0;
        const std::array<std::pair<uint8_t, Flag>, 5> flags{
            {{ccr::kH, f.h}, {ccr::kV, f.v}, {ccr::kN, f.n}, {ccr::kZ, f.z}, {ccr::kC, f.c}}};
        for (const auto& [mask, flag] : flags) {
            if ((mask & kNames) == 0) {
                continue;
            }
            if (flag.node < 0) {
                set |= flag.none ? mask : 0u;
            } else {
                all = make(JOp::Or, all, at_bit(flag, unsigned(std::countr_zero(mask))));
            }
        }
        set_state(Ccr, make(JOp::Or, all, set));
    }
    constexpr void mask_interrupts(bool on) {
        unmasked = !on;
        set_state(Ccr, on ? make(JOp::Or, state(Ccr), ccr::kI) : make(JOp::And, state(Ccr), 0xFFu & ~uint32_t{ccr::kI}));
    }
    constexpr Value ccr() { return make(JOp::Or, state(Ccr), hc08::ccr::kOnes); }
    [[noreturn]] static constexpr void set_ccr(Value) { the_interpreters(); }

    // ---------------------------------------------------------------------------------- memory
    constexpr Value load(Value at) { return push_node({.kind = Kind::Read, .a = at.node, .possible = 0xFF}); }
    constexpr void store(Value at, Value v) { push_node({.kind = Kind::Write, .a = at.node, .b = v.node}); }
    constexpr Value load_word(Value at) {
        const Value h = load(at);
        return joined(h, load(step<2>(at, 1)));
    }
    constexpr void store_word(Value at, Value v) {
        store(at, high(v));
        store(step<2>(at, 1), low(v));
    }
    constexpr void push(Value v) {
        store(sp(), v);
        set_sp(step<2>(sp(), -1));
    }
    constexpr Value pull() {
        set_sp(step<2>(sp(), 1));
        return load(sp());
    }

    // ---------------------------------------------------------------------------------- control
    constexpr void branch(const Insn& in, Flag flag, bool when) {
        const uint16_t to = target_of(in, next_);
        if (flag.node < 0) {
            leave_to(flag.none == when ? to : next_);
            return;
        }
        push_node({.kind = Kind::LeaveIf, .cond = flag.none == when ? JCond::Eq : JCond::Ne,
                   .a = make(JOp::And, Value{flag.node}, flag.mask).node, .target = to, .imm = next_});
    }
    constexpr void jump(Value to) {
        if (is_constant(to)) {
            leave_to(uint16_t(at(to).imm));
        } else {
            push_node({.kind = Kind::Leave, .a = to.node});
        }
    }
    constexpr void call(Value to) {
        push(number(next_ & 0xFF));
        push(number(next_ >> 8));
        jump(to);
    }
    constexpr void call_to(const Insn& in) { call(number(target_of(in, next_))); }
    constexpr void return_() {
        const Value h = pull();
        jump(joined(h, pull()));
    }

    // ---------------------------------------------------------------------------------- what it comes to
    // Finds what is used and gives out registers; false if there are too few.
    constexpr bool finish() {
        std::array<size_t, kCapacity> last{};
        for (size_t k = count_; k-- > 0;) {
            Node& n = nodes_.at(k);
            n.live = n.live || n.kind >= Kind::Read;
            if (!n.live) {
                continue;
            }
            for (const int8_t used : {n.a, n.b}) {
                if (used >= 0 && !nodes_.at(size_t(used)).live) {
                    nodes_.at(size_t(used)).live = true;
                    last.at(size_t(used)) = k;
                }
            }
        }
        uint32_t free = (1u << kScratchRegisters) - 1;
        for (size_t k = 0; k < count_; k++) {
            Node& n = nodes_.at(k);
            if (!n.live) {
                continue;
            }
            for (const int8_t used : {n.a, n.b}) {
                if (used >= 0 && last.at(size_t(used)) == k) {
                    free |= 1u << nodes_.at(size_t(used)).in_register;
                }
            }
            if (n.kind > Kind::Read) {
                continue;
            }
            if (free == 0) {
                return false;
            }
            n.in_register = int8_t(std::countr_zero(free));
            if (last.at(k) != 0) {  // (a read may have no user)
                free &= free - 1;
            }
        }
        return true;
    }
    constexpr bool leaves() const {
        return count_ != 0 && nodes_.at(count_ - 1).kind >= Kind::Leave;
    }
    void emit(BlockAssembler& to) const {
        for (size_t k = 0; k < count_; k++) {
            const Node& n = nodes_[k];
            if (!n.live) {
                continue;
            }
            const int d = n.in_register;
            const int a = n.a >= 0 ? nodes_[size_t(n.a)].in_register : -1;
            const int b = n.b >= 0 ? nodes_[size_t(n.b)].in_register : -1;
            switch (n.kind) {
                case Kind::Constant: to.move_imm(d, n.imm); break;
                case Kind::LoadState: to.load_state(d, int32_t(n.imm), n.bytes); break;
                case Kind::Op: to.op(n.op, d, a, b); break;
                case Kind::OpConstant: to.op_imm(n.op, d, a, n.imm); break;
                case Kind::Test: to.set_if(n.cond, d, a, n.imm); break;
                case Kind::Read: to.read8(d, a, next_); break;
                case Kind::Write: to.write8(a, b, next_); break;
                case Kind::StoreState: to.store_state(int32_t(n.imm), a, n.bytes); break;
                case Kind::Leave: to.dispatch_reg(a); break;
                case Kind::LeaveTo: to.dispatch_imm(uint16_t(n.imm)); break;
                case Kind::LeaveIf: {
                    const size_t yes = to.new_label();
                    to.branch_if(n.cond, a, 0, yes);
                    to.dispatch_imm(uint16_t(n.imm));
                    to.bind(yes);
                    to.dispatch_imm(n.target);
                    break;
                }
            }
        }
    }

   private:
    enum Field : uint8_t { A, Hx, Sp, Ccr };
    struct Place {
        int32_t offset;
        uint8_t bytes;
    };
    static constexpr std::array<Place, 4> kFields{{{kStateA, 1}, {kStateHx, 2}, {kStateSp, 2}, {kStateCcr, 1}}};
    template <unsigned S>
    static constexpr uint32_t kMask = (1u << (8 * S)) - 1;
    template <unsigned S>
    static constexpr uint32_t kTop = 1u << (8 * S - 1);

    [[noreturn]] static constexpr void the_interpreters() {
        throw sim::jit::JitError("an instruction that the JIT leaves to the interpreter");
    }

    constexpr const Node& at(Value v) const { return nodes_.at(size_t(v.node)); }
    constexpr bool is_constant(Value v) const { return at(v).kind == Kind::Constant; }
    constexpr Value push_node(const Node& n) {
        nodes_.at(count_) = n;
        return {int8_t(count_++)};
    }
    constexpr Value number(uint32_t v) { return push_node({.kind = Kind::Constant, .imm = v, .possible = v}); }

    // A register as it is now: read once, and what was last put there after that
    constexpr Value state(Field f) {
        Value& now = now_.at(f);
        if (now.node < 0) {
            const Place& p = kFields.at(f);
            now = push_node({.kind = Kind::LoadState, .bytes = p.bytes, .imm = uint32_t(p.offset),
                             .possible = p.bytes == 1 ? 0xFFu : 0xFFFFu});
        }
        return now;
    }
    constexpr void set_state(Field f, Value v) {
        const Place& p = kFields.at(f);
        push_node({.kind = Kind::StoreState, .bytes = p.bytes, .a = v.node, .imm = uint32_t(p.offset)});
        now_.at(f) = v;
    }
    constexpr void leave_to(uint16_t pc) { push_node({.kind = Kind::LeaveTo, .imm = pc}); }

    static constexpr uint32_t apply(JOp op, uint32_t a, uint32_t b) {
        switch (op) {
            case JOp::Add: return a + b;
            case JOp::Sub: return a - b;
            case JOp::And: return a & b;
            case JOp::Or: return a | b;
            case JOp::Xor: return a ^ b;
            case JOp::Shl: return a << b;
            case JOp::Shr: return a >> b;
            case JOp::Mul: return a * b;
        }
        return 0;
    }
    // the bits that a op b can have, of those that a and b can
    static constexpr uint32_t possible(JOp op, uint32_t a, uint32_t b) {
        const auto up_to = [](uint64_t most) { return most > 0xFFFFFFFF ? ~0u : uint32_t(std::bit_ceil(most + 1) - 1); };
        switch (op) {
            case JOp::Add: return up_to(uint64_t{a} + b);
            case JOp::Sub: return ~0u;
            case JOp::And: return a & b;
            case JOp::Or: case JOp::Xor: return a | b;
            case JOp::Shl: return ~0u;  // (by a constant alone, below)
            case JOp::Shr: return a;
            case JOp::Mul: return up_to(uint64_t{a} * b);
        }
        return ~0u;
    }
    constexpr Value make(JOp op, Value a, uint32_t imm) {
        const Node& n = at(a);
        if (n.kind == Kind::Constant) {
            return number(apply(op, n.imm, imm));
        }
        const bool same = op == JOp::And ? (n.possible & ~imm) == 0 : op == JOp::Mul ? imm == 1 : imm == 0;
        if (same) {
            return a;
        }
        if (op == JOp::And && (n.possible & imm) == 0) {
            return number(0);
        }
        const uint32_t can = op == JOp::Shl || op == JOp::Shr ? apply(op, n.possible, imm) : possible(op, n.possible, imm);
        return push_node({.kind = Kind::OpConstant, .op = op, .a = a.node, .imm = imm, .possible = can});
    }
    constexpr Value make(JOp op, Value a, Value b) {
        if (is_constant(b)) {
            return make(op, a, at(b).imm);
        }
        if (is_constant(a) && (op == JOp::Add || op == JOp::And || op == JOp::Or || op == JOp::Xor || op == JOp::Mul)) {
            return make(op, b, at(a).imm);
        }
        return push_node({.kind = Kind::Op, .op = op, .a = a.node, .b = b.node,
                          .possible = possible(op, at(a).possible, at(b).possible)});
    }

    template <unsigned S>
    constexpr Result added(Value a, Value b, Value sum) {
        const Value r = make(JOp::And, sum, kMask<S>);
        const Value changed = make(JOp::Xor, a, r);
        const Value half = make(JOp::Xor, changed, b);  // (first: `b` is then free, and ADC needs its register)
        const Value v = make(JOp::And, changed, make(JOp::Xor, r, sign_of<S>(b)));
        return {r, {sum.node, kMask<S> + 1, false}, {half.node, 0x10, false}, {v.node, kTop<S>, false}};
    }
    template <unsigned S>
    constexpr Result subtracted(Value a, Value b, Value difference) {
        const Value r = make(JOp::And, difference, kMask<S>);
        const Value v = make(JOp::And, make(JOp::Xor, a, b), make(JOp::Xor, r, sign_of<S>(a)));
        return {r, {difference.node, kMask<S> + 1, false}, {make(JOp::Xor, make(JOp::Xor, a, b), r).node, 0x10, false}, {v.node, kTop<S>, false}};
    }
    // Of a constant only the sign counts there, and most have none.
    template <unsigned S>
    constexpr Value sign_of(Value v) {
        return is_constant(v) ? number(at(v).imm & kTop<S>) : v;
    }

    // The flag as bit n of a value, and there alone unless `among` others will do.
    constexpr Value at_bit(Flag f, unsigned n, bool among = false) {
        if (f.node < 0) {
            return number(f.none ? 1u << n : 0);
        }
        if (f.none || !std::has_single_bit(f.mask)) {
            const Value v = make(JOp::And, Value{f.node}, f.mask);
            if (is_constant(v)) {
                return number((at(v).imm == 0) == f.none ? 1u << n : 0);
            }
            return make(JOp::Shl, push_node({.kind = Kind::Test, .cond = f.none ? JCond::Eq : JCond::Ne, .a = v.node,
                                             .imm = 0, .possible = 1}), n);
        }
        const auto from = unsigned(std::countr_zero(f.mask));
        const Value v = from > n ? make(JOp::Shr, Value{f.node}, from - n) : make(JOp::Shl, Value{f.node}, n - from);
        return among ? v : make(JOp::And, v, 1u << n);
    }

    std::array<Node, kCapacity> nodes_{};
    size_t count_ = 0;
    std::array<Value, 4> now_{};
    uint16_t next_;
};

}  // namespace sim::hc08::jit
