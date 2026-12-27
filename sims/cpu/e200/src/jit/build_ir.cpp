// From a path to the intermediate form: the domain of e200/semantics.h in which a value is a node, and a register is
// what a map says it holds. The operations here have to compute what the interpreter's do (e200/interp.h);
// e200_engine_diff holds them to it.
#include <algorithm>
#include <bit>
#include <cstddef>
#include <optional>

#include "e200/cpu_state.h"
#include "e200/semantics.h"
#include "jit/ir.h"

namespace sim::e200::jit {

namespace {

constexpr int kLt = 0, kEq = 2;  // the bits of a CR field

// The span of guest memory one Host stands for at most. Longer, and it is more often not all in one page.
constexpr int64_t kHostSpan = 256;

class Builder {
   public:
    Builder(const Path& path, const Mode& mode) : path_(path), mode_(mode) {
        words_.fill(kNoRef);
        fields_.fill(kNoRef);
        dirty_.fill(false);
        fields_dirty_.fill(false);
    }

    Trace run() {
        trace_.head = path_.steps.front().pc;
        for (const Step& step : path_.steps) {
            pc_ = step.pc;
            before_ = trace_.cycles;
            trace_.cycles += cost_of(step.insn);
            step_ = &step;
            instruction(step.insn);
        }
        if (!path_.ends_dynamic) {
            Node n{.op = IrOp::End};
            n.exit = exit(ExitKind::Link, path_.next, trace_.cycles);
            add_node(n);
        }
        return std::move(trace_);
    }

    // ------------------------------------------------------------------------------------------ the domain
    // A condition: a bit of a CR field, or a value that is 0 or 1; set if that is `when`.
    struct Flag {
        Ref of = kNoRef;
        int bit = kValue;
        bool when = true;
        static constexpr int kValue = -1;
        bool operator==(const Flag&) const = default;
    };
    using LongSum = Sum<Ref, Flag>;

    static constexpr bool stopped() { return false; }  // (a trace is left then, before the instruction)
    static constexpr void spend(uint32_t) {}           // cost_of() has it

    uint32_t pc() const { return pc_; }
    Ref gpr(unsigned n) { return word(n); }
    Ref lr() { return word(kWordLr); }
    Ref ctr() { return word(kWordCtr); }
    void set_gpr(unsigned n, Ref v) { set_word(n, v); }
    void set_lr(Ref v) { set_word(kWordLr, v); }
    void set_ctr(Ref v) { set_word(kWordCtr, v); }

    Ref constant(uint32_t v) {
        const Ref r = add_node({.op = IrOp::Const, .imm = int32_t(v)});
        const uint32_t exponent = v & 0x7F800000;
        clean_[r] = (exponent != 0 && exponent != 0x7F800000) || (v & 0x7FFFFFFF) == 0;
        return r;
    }
    Ref add(Ref a, Ref b) { return make(plus(a, b)); }
    Ref subtract(Ref a, Ref b) { return binary(IrOp::Sub, a, b); }
    Ref step(Ref a, uint32_t by) {
        Terms s = terms_of(a);
        s.imm += by;
        return make(s);
    }
    LongSum add(Ref a, Ref b, const Flag& carry) {
        const Ref wide = add_node({.op = IrOp::Wide, .a = a, .b = b, .c = value_of(carry)});
        const Ref r = add_node({.op = IrOp::Low, .a = wide});
        return {r, {add_node({.op = IrOp::High, .a = wide})}};
    }
    LongSum subtract(Ref a, Ref b, const Flag& no_borrow) { return add(a, complement(b), no_borrow); }
    Flag carried(Ref a, Ref, Ref r) { return {binary(IrOp::Less, r, a)}; }
    Flag no_borrow(Ref a, Ref b) { return is({binary(IrOp::Less, a, b)}, false); }
    // (never asked: is_interpreted() has the forms with OE)
    static Flag sum_overflows(Ref, Ref, Ref) { return {}; }
    static Flag difference_overflows(Ref, Ref, Ref) { return {}; }
    static Flag product_overflows(Ref, Ref) { return {}; }
    template <bool kSigned>
    static Flag no_quotient(Ref, Ref) { return {}; }
    static void set_overflow(const Flag&) {}
    Ref multiply(Ref a, Ref b) { return binary(IrOp::Mul, a, b); }
    template <bool kSigned>
    Ref multiply_high(Ref a, Ref b) { return add_node({.op = IrOp::MulHigh, .a = a, .b = b, .imm = kSigned ? 1 : 0}); }
    template <bool kSigned>
    Ref divide(Ref a, Ref b) { return add_node({.op = IrOp::Divide, .a = a, .b = b, .imm = kSigned ? 1 : 0}); }
    Ref both_bits(Ref a, Ref b) { return binary(IrOp::And, a, b); }
    Ref either_bit(Ref a, Ref b) { return binary(IrOp::Or, a, b); }
    Ref one_bit(Ref a, Ref b) { return binary(IrOp::Xor, a, b); }
    Ref complement(Ref a) { return binary(IrOp::Xor, a, constant(~0u)); }
    template <unsigned S>
    Ref extended(Ref a) { return add_node({.op = IrOp::SignExtend, .a = a, .imm = 8 * S}); }
    Ref leading_zeros(Ref a) { return add_node({.op = IrOp::LeadingZeros, .a = a}); }
    Ref rotated_and_masked(Ref a, Ref amount, uint32_t mask) {
        if (const auto k = constant_of(amount); k && *k > 31) {
            amount = constant(*k & 31);
        }
        const auto n = constant_of(amount);
        if (n && *n != 0 && mask == ~0u << *n) {
            return binary(IrOp::Shl, a, amount);
        }
        if (n && *n != 0 && mask == ~0u >> (32 - *n)) {
            return binary(IrOp::Shr, a, constant(32 - *n));
        }
        return binary(IrOp::And, binary(IrOp::Rotl, a, amount), constant(mask));
    }
    Ref shift_left(Ref a, Ref n) { return binary(IrOp::Shl, a, n); }
    Ref shift_right(Ref a, Ref n) { return binary(IrOp::Shr, a, n); }
    Ref shift_algebraic(Ref a, Ref n) { return binary(IrOp::Sar, a, n); }
    Flag lost_ones(Ref a, Ref n) {
        return constant_of(n) == 0u ? known(false) : Flag{add_node({.op = IrOp::SarCarry, .a = a, .b = n})};
    }
    Ref select(const Flag& f, Ref a, Ref b) {
        const Ref yes = f.when ? a : b;
        const Ref no = f.when ? b : a;
        if (const auto v = constant_of(f.of)) {
            return ((*v >> (3 - f.bit)) & 1) != 0 ? yes : no;
        }
        return yes == no ? yes : add_node({.op = IrOp::Select, .a = yes, .b = no, .c = f.of, .imm = f.bit});
    }

    Flag known(bool f) { return {constant(f ? 1 : 0)}; }
    static Flag is(Flag f, bool what) {
        f.when = f.when == what;
        return f;
    }
    Flag both(const Flag& f, const Flag& g) { return logic(IrOp::And, f, g); }
    Flag either(const Flag& f, const Flag& g) { return logic(IrOp::Or, f, g); }
    Flag differ(const Flag& f, const Flag& g) { return f == g ? known(false) : logic(IrOp::Xor, f, g); }
    Flag zero(Ref a) { return {compare<false>(a, constant(0)), kEq}; }
    Flag equal(Ref a, Ref b) { return {compare<false>(a, b), kEq}; }
    template <bool kSigned>
    Flag less(Ref a, Ref b) { return {compare<kSigned>(a, b), kLt}; }
    Flag carry() {
        if (ca_ == kNoRef) {
            const Ref xer = add_node({.op = IrOp::Word, .imm = int32_t(kWordXer)});
            ca_ = binary(IrOp::And, binary(IrOp::Shr, xer, constant(29)), constant(1));
        }
        return {ca_};
    }
    void set_carry(const Flag& f) {
        ca_ = value_of(f);
        ca_dirty_ = true;
    }

    Ref field(unsigned k) {
        if (fields_[k] == kNoRef) {
            fields_[k] = add_node({.op = IrOp::EntryField, .imm = int32_t(k)});
        }
        return fields_[k];
    }
    void set_field(unsigned k, Ref r) {
        fields_[k] = r;
        fields_dirty_[k] = !(at(r).op == IrOp::EntryField && at(r).imm == int32_t(k));
    }
    template <bool kSigned>
    Ref compare(Ref a, Ref b) { return add_node({.op = IrOp::Compare, .a = a, .b = b, .imm = kSigned ? 1 : 0}); }
    Flag cr_bit(unsigned n) { return {field(n / 4), int(n % 4)}; }
    void set_cr_bit(unsigned n, const Flag& f) {
        const unsigned shift = 3 - n % 4;
        const Ref bit = value_of(f);
        const Ref others = binary(IrOp::And, field(n / 4), constant(0xFu & ~(1u << shift)));
        set_field(n / 4, binary(IrOp::Or, others, binary(IrOp::Shl, bit, constant(shift))));
    }
    Ref condition() {
        uint32_t kept = 0;
        for (unsigned k = 0; k < 8; ++k) {
            kept |= fields_dirty_[k] ? 0 : 0xF0000000u >> (4 * k);
        }
        Ref r = kept == 0 ? constant(0)
                          : binary(IrOp::And, add_node({.op = IrOp::Word, .imm = int32_t(kWordCr)}), constant(kept));
        for (unsigned k = 0; k < 8; ++k) {
            if (fields_dirty_[k]) {
                r = binary(IrOp::Or, r, binary(IrOp::Shl, fields_[k], constant(28 - 4 * k)));
            }
        }
        return r;
    }
    void set_condition(uint32_t fields, Ref v) {
        for (unsigned k = 0; k < 8; ++k) {
            if ((fields & (0x80u >> k)) != 0) {
                set_field(k, binary(IrOp::And, binary(IrOp::Shr, v, constant(28 - 4 * k)), constant(15)));
            }
        }
    }

    void whole(Ref ea, uint32_t bytes, bool write, uint32_t alignment) {
        const Terms t = terms_of(ea);
        whole_ = host(t, bytes, write);
        Node n{.op = IrOp::CheckHost, .a = whole_, .b = t.a, .c = t.b, .imm = int32_t(t.imm), .aux = alignment};
        n.exit = bail();
        add_node(n);
    }
    template <unsigned S>
    Ref load(Ref ea) { return access(IrOp::Load, ea, {.size = S}); }
    Ref load_algebraic(Ref ea) { return access(IrOp::Load, ea, {.size = 2, .algebraic = true}); }
    template <unsigned S>
    Ref load_reversed(Ref ea) { return access(IrOp::Load, ea, {.size = S, .reversed = true}); }
    template <unsigned S>
    void store(Ref ea, Ref v) { access(IrOp::Store, ea, {.size = S, .value = v}); }
    template <unsigned S>
    void store_reversed(Ref ea, Ref v) { access(IrOp::Store, ea, {.size = S, .reversed = true, .value = v}); }
    void clear_line(Ref ea) {
        whole(ea, 32, true, 1);
        add_node({.op = IrOp::Zero, .c = whole_, .imm = at(ea).op == IrOp::Const ? at(ea).imm : 0});
    }

    void branch(const Insn& in, Ref to, const Flag& f) {
        const bool taken = step_->flow != Flow::NotTaken;
        if (f.bit != Flag::kValue) {
            guard(f.of, unsigned(f.bit), taken == f.when, [&] {
                if (taken || in.op == Op::Bc) {
                    const uint16_t other = exit(ExitKind::Link, taken ? pc_ + 4 : *constant_of(to), trace_.cycles);
                    trace_.exits[other].branch = pc_;
                    trace_.exits[other].taken = !taken;
                    return other;
                }
                return exit(ExitKind::Dynamic, 0, trace_.cycles, to);
            });
        }
        if (step_->flow == Flow::Return && !(constant_of(to) && (*constant_of(to) & ~3u) == step_->to)) {
            Node g{.op = IrOp::GuardSame, .a = to, .aux = step_->to};
            g.exit = exit(ExitKind::Dynamic, 0, trace_.cycles, to);
            add_node(g);
        }
        if (step_->flow == Flow::Dynamic) {
            Node n{.op = IrOp::EndDynamic, .a = to};
            n.exit = exit(ExitKind::Dynamic, 0, trace_.cycles, to);
            add_node(n);
        }
    }

    Ref special(uint16_t n) {
        if (n == spr::kLr || n == spr::kCtr) {
            return word(n == spr::kLr ? kWordLr : kWordCtr);
        }
        if (n == spr::kXer) {
            const Ref xer = add_node({.op = IrOp::Word, .imm = int32_t(kWordXer)});
            return !ca_dirty_ ? xer
                              : binary(IrOp::Or, binary(IrOp::And, xer, constant(~kXerCa)),
                                       binary(IrOp::Shl, ca_, constant(29)));
        }
        return state(*plain_spr(n));
    }
    void set_special(uint16_t n, Ref v) {
        if (n == spr::kLr || n == spr::kCtr) {
            set_word(n == spr::kLr ? kWordLr : kWordCtr, v);
        } else {
            add_node({.op = IrOp::SetState, .a = v, .imm = int32_t(*plain_spr(n))});
        }
    }
    Ref msr() { return state(offsetof(CpuState, msr)); }
    void enable_interrupts(Ref v) { may_matter_ = add_node({.op = IrOp::SetEe, .a = v}); }

    Ref sign_cleared(Ref a) { return binary(IrOp::And, a, constant(0x7FFFFFFF)); }
    Ref sign_set(Ref a) { return binary(IrOp::Or, a, constant(0x80000000)); }
    Ref sign_changed(Ref a) { return binary(IrOp::Xor, a, constant(0x80000000)); }
    template <Spe kOp>
    Ref floating(Ref a, Ref b) {
        constexpr std::optional<IrOp> kInlined = inlined(kOp);
        if (!mode_.inline_spe || !kInlined) {
            return spe_call(kOp, a, b);
        }
        const Ref r = add_node({.op = *kInlined, .sure = clean_[b], .a = a, .b = b, .imm = int32_t(kOp)});
        clean_[r] = *kInlined != IrOp::SpeToInt;
        spe_flags(kOp, a, b);
        return r;
    }
    template <Spe kOp>
    Ref relation(Ref a, Ref b) {
        if (!mode_.inline_spe) {
            return spe_call(kOp, a, b);
        }
        constexpr Spe kQuiet = quiet(kOp);
        if constexpr (kOp != kQuiet) {
            const bool ask_a = !clean_[a] && !touched_[a];
            const bool ask_b = !clean_[b] && !touched_[b];
            if (ask_a || ask_b) {
                touched_[a] = touched_[b] = true;
                add_node({.op = IrOp::SpeTouch, .expect = ask_a, .sure = ask_b, .a = a, .b = b, .imm = int32_t(kOp)});
            }
            spe_flags(kOp, a, b);
        }
        return add_node({.op = IrOp::SpeRelation, .a = a, .b = b, .imm = int32_t(kQuiet)});
    }

    // (never asked: is_interpreted())
    static Flag store_conditional(Ref, Ref) { return {}; }
    static void reserve(Ref) {}
    static Ref only_equal(const Flag&) { return kNoRef; }
    static Ref status_field() { return kNoRef; }
    static void clear_status() {}
    static void trap_if(const Flag&) {}

   private:
    // ------------------------------------------------------------------------------------------ values
    Ref add_node(const Node& n) {
        trace_.nodes.push_back(n);
        clean_.push_back(false);
        touched_.push_back(false);
        return Ref(trace_.nodes.size() - 1);
    }
    const Node& at(Ref r) const {
        return trace_.nodes[r];
    }
    std::optional<uint32_t> constant_of(Ref r) const {
        return at(r).op == IrOp::Const ? std::optional(uint32_t(at(r).imm)) : std::nullopt;
    }

    // a value as up to two others and a constant
    struct Terms {
        Ref a = kNoRef;
        Ref b = kNoRef;
        uint32_t imm = 0;
    };
    Terms terms_of(Ref r) const {
        const Node& n = at(r);
        if (n.op == IrOp::Const) {
            return {.imm = uint32_t(n.imm)};
        }
        if (n.op == IrOp::Add) {
            return {n.a, n.b, uint32_t(n.imm)};
        }
        return {.a = r};
    }
    Ref make(const Terms& s) {
        if (s.a == kNoRef) {
            return constant(s.imm);
        }
        if (s.b == kNoRef && s.imm == 0) {
            return s.a;
        }
        return add_node({.op = IrOp::Add, .a = s.a, .b = s.b, .imm = int32_t(s.imm)});
    }
    Terms plus(Ref x, Ref y) const {
        const Terms p = terms_of(x);
        const Terms q = terms_of(y);
        const int parts = int(p.a != kNoRef) + int(p.b != kNoRef) + int(q.a != kNoRef) + int(q.b != kNoRef);
        if (parts <= 2) {
            Terms out{.imm = p.imm + q.imm};
            for (const Ref r : {p.a, p.b, q.a, q.b}) {
                if (r != kNoRef) {
                    (out.a == kNoRef ? out.a : out.b) = r;
                }
            }
            return out;
        }
        // one of them has a constant to share
        if (p.b == kNoRef) {
            return {p.a, y, p.imm};
        }
        if (q.b == kNoRef) {
            return {x, q.a, q.imm};
        }
        return {x, y, 0};
    }
    static uint32_t compute(IrOp op, uint32_t a, uint32_t b) {
        switch (op) {
            case IrOp::Sub: return a - b;
            case IrOp::And: return a & b;
            case IrOp::Or: return a | b;
            case IrOp::Xor: return a ^ b;
            case IrOp::Shl: return b > 31 ? 0 : a << b;
            case IrOp::Shr: return b > 31 ? 0 : a >> b;
            case IrOp::Sar: return uint32_t(int32_t(a) >> std::min(b, 31u));
            case IrOp::Rotl: return std::rotl(a, int(b & 31));
            case IrOp::Mul: return a * b;
            case IrOp::Less: return a < b ? 1 : 0;
            case IrOp::Const: case IrOp::Word: case IrOp::State: case IrOp::Add: case IrOp::MulHigh: case IrOp::Divide:
            case IrOp::LeadingZeros: case IrOp::SignExtend: case IrOp::Wide: case IrOp::High: case IrOp::Low:
            case IrOp::SarCarry: case IrOp::Compare: case IrOp::SpeRelation: case IrOp::EntryField:
            case IrOp::FieldBit: case IrOp::Select: case IrOp::Host: case IrOp::CheckHost: case IrOp::Load:
            case IrOp::Store: case IrOp::Zero: case IrOp::SpeArith: case IrOp::SpeFromInt: case IrOp::SpeToInt:
            case IrOp::SpeTouch: case IrOp::SpeCall: case IrOp::SetState: case IrOp::SetEe: case IrOp::Interpret:
            case IrOp::Guard: case IrOp::GuardSame: case IrOp::End: case IrOp::EndDynamic:
                break;
        }
        return 0;
    }
    Ref binary(IrOp op, Ref a, Ref b) {
        const auto x = constant_of(a);
        const auto y = constant_of(b);
        if (x && y) {
            return constant(compute(op, *x, *y));
        }
        if (op == IrOp::Sub && y) {
            return step(a, 0u - *y);
        }
        if (x && (op == IrOp::And || op == IrOp::Or || op == IrOp::Xor || op == IrOp::Mul)) {
            return binary(op, b, a);
        }
        if (y) {
            const bool zero = *y == 0;
            if (zero && (op == IrOp::Or || op == IrOp::Xor || op == IrOp::Shl || op == IrOp::Shr || op == IrOp::Sar ||
                         op == IrOp::Rotl)) {
                return a;
            }
            if ((zero && op == IrOp::And) || (*y > 31 && (op == IrOp::Shl || op == IrOp::Shr))) {
                return constant(0);
            }
            if (op == IrOp::And && *y == ~0u) {
                return a;
            }
        }
        if (a == b) {
            if (op == IrOp::And || op == IrOp::Or) {
                return a;
            }
            if (op == IrOp::Xor || op == IrOp::Sub) {
                return constant(0);
            }
        }
        const Ref r = add_node({.op = op, .a = a, .b = b});
        // (a number's sign, changed, leaves it one)
        clean_[r] = clean_[a] && y && ((op == IrOp::And && *y == 0x7FFFFFFF) ||
                                       ((op == IrOp::Or || op == IrOp::Xor) && *y == 0x80000000));
        return r;
    }
    // As 0 or 1
    Ref value_of(const Flag& f) {
        Ref r = f.of;
        if (f.bit != Flag::kValue) {
            const auto v = constant_of(f.of);
            r = v ? constant((*v >> (3 - f.bit)) & 1) : add_node({.op = IrOp::FieldBit, .a = f.of, .imm = f.bit});
        }
        return f.when ? r : binary(IrOp::Xor, r, constant(1));
    }
    Flag logic(IrOp op, const Flag& f, const Flag& g) {
        const Ref a = value_of(f);
        return {binary(op, a, value_of(g))};
    }

    // ------------------------------------------------------------------------------------------ the guest's state
    Ref word(unsigned k) {
        if (words_[k] == kNoRef) {
            words_[k] = add_node({.op = IrOp::Word, .imm = int32_t(k)});
        }
        return words_[k];
    }
    void set_word(unsigned k, Ref r) {
        words_[k] = r;
        dirty_[k] = !(at(r).op == IrOp::Word && at(r).imm == int32_t(k));  // (one put back needs no store)
    }
    // ------------------------------------------------------------------------------------------ ways out
    uint16_t exit(ExitKind kind, uint32_t pc, uint32_t cycles, Ref target = kNoRef) {
        Exit e{.kind = kind, .pc = pc, .cycles = cycles, .ca = ca_dirty_ ? ca_ : kNoRef, .target = target};
        for (size_t k = 0; k < words_.size(); ++k) {
            e.words[k] = dirty_[k] ? words_[k] : kNoRef;
        }
        for (size_t k = 0; k < fields_.size(); ++k) {
            e.fields[k] = fields_dirty_[k] ? fields_[k] : kNoRef;
        }
        e.spe = spe_;
        e.spe_a = spe_a_;
        e.spe_b = spe_b_;
        trace_.exits.push_back(e);
        return uint16_t(trace_.exits.size() - 1);
    }
    uint16_t bail() {
        return exit(ExitKind::Bail, pc_, before_);
    }
    uint16_t event() {
        return exit(ExitKind::Event, pc_ + 4, trace_.cycles);
    }
    Node here(IrOp op) const {
        Node n{.op = op};
        n.pc = pc_;
        n.cycles = trace_.cycles;
        return n;
    }

    // Leave, for what `out` says, unless the bit of the CR field is `expect`.
    template <class Out>
    void guard(Ref f, unsigned bit, bool expect, Out&& out) {
        if (const auto v = constant_of(f); v && ((*v >> (3 - bit)) & 1) == (expect ? 1u : 0u)) {
            return;
        }
        // x + k == c is as good a question of x: the sum need not be made
        const Node n = at(f);
        if (n.op == IrOp::Compare && bit == unsigned(kEq) && constant_of(n.b)) {
            const Terms s = terms_of(n.a);
            if (s.a != kNoRef && s.b == kNoRef && s.imm != 0) {
                f = compare<false>(s.a, constant(*constant_of(n.b) - s.imm));
            }
        }
        Node g{.op = IrOp::Guard, .expect = expect, .a = f, .imm = int32_t(bit)};
        g.exit = out();
        add_node(g);
    }

    // ------------------------------------------------------------------------------------------ memory
    // The Host for `size` bytes at `address`: one there is already, stretched if need be, or a new one.
    Ref host(const Terms& address, uint32_t size, bool write) {
        const auto first = int64_t(int32_t(address.imm));
        for (const Ref r : hosts_) {
            Node& h = trace_.nodes[r];
            if (h.a != address.a || h.b != address.b || h.write != write) {
                continue;
            }
            const int64_t low = std::min(first, int64_t(h.imm));
            const int64_t high = std::max(first + size, int64_t(h.imm) + h.aux);
            if (high - low <= kHostSpan) {
                h.imm = int32_t(low);
                h.aux = uint32_t(high - low);
                return r;
            }
        }
        Node n{.op = IrOp::Host, .write = write, .a = address.a, .b = address.b, .imm = int32_t(address.imm), .aux = size};
        const Ref r = add_node(n);
        hosts_.push_back(r);
        return r;
    }
    struct Form {
        uint8_t size;
        bool algebraic = false;
        bool reversed = false;
        Ref value = kNoRef;
    };
    Ref access(IrOp op, Ref ea, const Form& form) {
        const Terms address = terms_of(ea);
        Node n = here(op);
        n.size = form.size;
        n.algebraic = form.algebraic;
        n.reversed = form.reversed;
        n.value = form.value;
        n.a = address.a;
        n.b = address.b;
        n.imm = int32_t(address.imm);
        if (whole_ != kNoRef) {
            n.sure = true;
            n.c = whole_;
            return add_node(n);
        }
        n.c = host(address, form.size, op == IrOp::Store);
        n.exit = bail();
        may_matter_ = add_node(n);
        return may_matter_;
    }

    // ------------------------------------------------------------------------------------------ the SPE
    void spe_flags(Spe op, Ref a, Ref b) {
        spe_ = op;
        spe_a_ = a;
        spe_b_ = b;
    }
    Ref spe_call(Spe op, Ref a, Ref b) {
        Node n = here(IrOp::SpeCall);
        n.a = a;
        n.b = b;
        n.imm = int32_t(op);
        spe_flags(Spe::None, kNoRef, kNoRef);
        may_matter_ = add_node(n);
        return may_matter_;
    }
    static constexpr std::optional<IrOp> inlined(Spe op) {
        switch (op) {
            case Spe::Add: case Spe::Sub: case Spe::Mul: case Spe::Div: return IrOp::SpeArith;
            case Spe::Cfsi: case Spe::Cfui: return IrOp::SpeFromInt;
            case Spe::Ctsi: case Spe::Ctui: case Spe::Ctsiz: case Spe::Ctuiz: return IrOp::SpeToInt;
            case Spe::None: case Spe::CmpGt: case Spe::CmpLt: case Spe::CmpEq: case Spe::TstGt: case Spe::TstLt:
            case Spe::TstEq: case Spe::Cfsf: case Spe::Cfuf: case Spe::Ctsf: case Spe::Ctuf: case Spe::Count_:
                break;
        }
        return std::nullopt;
    }
    // The same comparison without its flags
    static constexpr Spe quiet(Spe op) {
        return op == Spe::CmpGt ? Spe::TstGt : op == Spe::CmpLt ? Spe::TstLt : op == Spe::CmpEq ? Spe::TstEq : op;
    }

    // ------------------------------------------------------------------------------------------ the rest
    void interpret(const Insn& in) {
        Node n = here(IrOp::Interpret);
        n.aux = uint32_t(trace_.interpreted.size());
        n.exit = bail();  // (its state is stored first)
        trace_.interpreted.push_back(in);
        add_node(n);
        // all of the state is in memory now. What was constant still is, but for what the instruction may have written
        for (size_t k = 0; k < words_.size(); ++k) {
            if (words_[k] != kNoRef && (k == in.d || !constant_of(words_[k]))) {
                words_[k] = kNoRef;
            }
        }
        touched_.assign(touched_.size(), false);  // (it may have cleared the sticky flags)
        dirty_.fill(false);
        fields_.fill(kNoRef);
        fields_dirty_.fill(false);
        ca_ = kNoRef;
        ca_dirty_ = false;
        spe_flags(Spe::None, kNoRef, kNoRef);
        hosts_.clear();
    }
    // The CpuState's word behind an SPR that is no more than that, if this mode may use it.
    std::optional<size_t> plain_spr(uint16_t n) const {
        if ((mode_.space & kMsrPr) != 0) {
            return std::nullopt;
        }
        if (n == spr::kSrr0) {
            return offsetof(CpuState, srr0);
        }
        if (n == spr::kSrr1) {
            return offsetof(CpuState, srr1);
        }
        if (n >= spr::kSprg0 && n <= spr::kSprg7) {
            return offsetof(CpuState, sprg) + 4u * size_t(n - spr::kSprg0);
        }
        return std::nullopt;
    }
    Ref state(size_t offset) {
        return add_node({.op = IrOp::State, .imm = int32_t(offset)});
    }
    // What has no form here, or not in this mode: it is run by execute_insn.
    bool is_interpreted(const Insn& in) const {
        const bool user = (mode_.space & kMsrPr) != 0;
        if (!has_shared_semantics(in.op) || in.has(flag::kOe) || two_conditions(in)) {
            return true;
        }
        if (in.op == Op::Mfspr || in.op == Op::Mtspr) {
            const bool plain = in.spr == spr::kLr || in.spr == spr::kCtr || (in.spr == spr::kXer && in.op == Op::Mfspr);
            return !plain && !plain_spr(in.spr);
        }
        if (in.op == Op::Mfmsr || in.op == Op::Wrtee || in.op == Op::Wrteei) {
            return user;
        }
        return in.op == Op::Mcrxr || in.op == Op::Lwarx || in.op == Op::StwcxRc || in.op == Op::Tw || in.op == Op::Twi;
    }

    void instruction(const Insn& in) {
        if (is_interpreted(in)) {
            interpret(in);
            return;
        }
        may_matter_ = kNoRef;
        whole_ = kNoRef;
        perform(*this, in);
        if (may_matter_ != kNoRef) {
            trace_.nodes[may_matter_].after = event();
        }
    }

    const Path& path_;
    const Mode& mode_;
    Trace trace_;
    std::vector<bool> touched_;  // by node: what a compare of it adds to the sticky flags is there already
    std::vector<bool> clean_;  // by node: as an SPE number, a zero or neither special nor denormal
    const Step* step_ = nullptr;
    Ref whole_ = kNoRef;       // the Host that all of this instruction's accesses are in
    Ref may_matter_ = kNoRef;  // what in this instruction can have made an event due
    uint32_t pc_ = 0;
    uint32_t before_ = 0;  // cycles, up to the instruction at hand

    // what every register holds (kNoRef: what is in memory), and whether memory does not
    std::array<Ref, kWords> words_{};
    std::array<bool, kWords> dirty_{};
    std::array<Ref, 8> fields_{};
    std::array<bool, 8> fields_dirty_{};
    Ref ca_ = kNoRef;
    bool ca_dirty_ = false;
    Spe spe_ = Spe::None;
    Ref spe_a_ = kNoRef;
    Ref spe_b_ = kNoRef;
    std::vector<Ref> hosts_;
};

}  // namespace

Trace build_ir(const Path& path, const Mode& mode) {
    return Builder(path, mode).run();
}

}  // namespace sim::e200::jit
