// From a path to the intermediate form: what each instruction does to the map of which value every register holds. Each
// form computes exactly what execute_insn does (e200/cpu.h); e200_engine_diff holds them to it.
#include <algorithm>
#include <bit>
#include <cstddef>
#include <optional>

#include "e200/cpu_state.h"
#include "jit/ir.h"

namespace sim::e200::jit {

namespace {

constexpr unsigned kEq = 2;  // the bit of a CR field

constexpr uint32_t rotate_mask(unsigned mb, unsigned me) {
    const uint32_t from_mb = 0xFFFFFFFFu >> mb;
    const uint32_t to_me = 0xFFFFFFFFu << (31 - me);
    return mb <= me ? (from_mb & to_me) : (from_mb | to_me);
}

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
            instruction(step);
        }
        if (!path_.ends_dynamic) {
            Node n{.op = IrOp::End};
            n.exit = exit(ExitKind::Link, path_.next, trace_.cycles);
            add(n);
        }
        return std::move(trace_);
    }

   private:
    // ------------------------------------------------------------------------------------------ values
    Ref add(const Node& n) {
        trace_.nodes.push_back(n);
        clean_.push_back(false);
        touched_.push_back(false);
        return Ref(trace_.nodes.size() - 1);
    }
    const Node& at(Ref r) const {
        return trace_.nodes[r];
    }
    Ref constant(uint32_t v) {
        const Ref r = add({.op = IrOp::Const, .imm = int32_t(v)});
        const uint32_t exponent = v & 0x7F800000;
        clean_[r] = (exponent != 0 && exponent != 0x7F800000) || (v & 0x7FFFFFFF) == 0;
        return r;
    }
    std::optional<uint32_t> known(Ref r) const {
        return at(r).op == IrOp::Const ? std::optional(uint32_t(at(r).imm)) : std::nullopt;
    }
    bool is(Ref r, uint32_t v) const {
        return known(r) == v;
    }

    // a value as up to two others and a constant
    struct Sum {
        Ref a = kNoRef;
        Ref b = kNoRef;
        uint32_t imm = 0;
    };
    Sum sum_of(Ref r) const {
        const Node& n = at(r);
        if (n.op == IrOp::Const) {
            return {.imm = uint32_t(n.imm)};
        }
        if (n.op == IrOp::Add) {
            return {n.a, n.b, uint32_t(n.imm)};
        }
        return {.a = r};
    }
    Ref make(const Sum& s) {
        if (s.a == kNoRef) {
            return constant(s.imm);
        }
        if (s.b == kNoRef && s.imm == 0) {
            return s.a;
        }
        return add({.op = IrOp::Add, .a = s.a, .b = s.b, .imm = int32_t(s.imm)});
    }
    Sum plus(Ref x, Ref y) const {
        const Sum p = sum_of(x);
        const Sum q = sum_of(y);
        const int parts = int(p.a != kNoRef) + int(p.b != kNoRef) + int(q.a != kNoRef) + int(q.b != kNoRef);
        if (parts <= 2) {
            Sum out{.imm = p.imm + q.imm};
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
    Ref plus_constant(Ref x, uint32_t k) {
        Sum s = sum_of(x);
        s.imm += k;
        return make(s);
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
        const auto x = known(a);
        const auto y = known(b);
        if (x && y) {
            return constant(compute(op, *x, *y));
        }
        if (op == IrOp::Sub && y) {
            return plus_constant(a, 0u - *y);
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
        const Ref r = add({.op = op, .a = a, .b = b});
        // (a number's sign, changed, leaves it one)
        clean_[r] = clean_[a] && y && ((op == IrOp::And && *y == 0x7FFFFFFF) ||
                                       ((op == IrOp::Or || op == IrOp::Xor) && *y == 0x80000000));
        return r;
    }
    Ref invert(Ref a) {
        return binary(IrOp::Xor, a, constant(~0u));
    }

    // ------------------------------------------------------------------------------------------ the guest's state
    Ref word(unsigned k) {
        if (words_[k] == kNoRef) {
            words_[k] = add({.op = IrOp::Word, .imm = int32_t(k)});
        }
        return words_[k];
    }
    void set_word(unsigned k, Ref r) {
        words_[k] = r;
        dirty_[k] = !(at(r).op == IrOp::Word && at(r).imm == int32_t(k));  // (one put back needs no store)
    }
    Ref ra0(const Insn& in) {
        return in.a == 0 ? constant(0) : word(in.a);
    }
    Ref field(unsigned k) {
        if (fields_[k] == kNoRef) {
            fields_[k] = add({.op = IrOp::EntryField, .imm = int32_t(k)});
        }
        return fields_[k];
    }
    void set_field(unsigned k, Ref r) {
        fields_[k] = r;
        fields_dirty_[k] = !(at(r).op == IrOp::EntryField && at(r).imm == int32_t(k));
    }
    Ref carry() {
        if (ca_ == kNoRef) {
            ca_ = binary(IrOp::And, binary(IrOp::Shr, add({.op = IrOp::Word, .imm = int32_t(kWordXer)}), constant(29)),
                         constant(1));
        }
        return ca_;
    }
    void set_carry(Ref r) {
        ca_ = r;
        ca_dirty_ = true;
    }
    Ref compare(Ref a, Ref b, bool is_signed) {
        return add({.op = IrOp::Compare, .a = a, .b = b, .imm = is_signed ? 1 : 0});
    }
    void record(const Insn& in, Ref r) {
        if (in.has(flag::kRc)) {
            set_field(0, compare(r, constant(0), true));
        }
    }
    // rD = r, or rA = r for the logical ones; and CR0
    void result(unsigned n, const Insn& in, Ref r) {
        set_word(n, r);
        record(in, r);
    }
    Ref field_bit(unsigned bit) {
        return field_bit(field(bit / 4), bit % 4);
    }
    Ref field_bit(Ref f, unsigned bit) {
        if (const auto v = known(f)) {
            return constant((*v >> (3 - bit)) & 1);
        }
        return add({.op = IrOp::FieldBit, .a = f, .imm = int32_t(bit)});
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
        if (const auto v = known(f); v && ((*v >> (3 - bit)) & 1) == (expect ? 1u : 0u)) {
            return;
        }
        // x + k == c is as good a question of x: the sum need not be made
        const Node n = at(f);
        if (n.op == IrOp::Compare && bit == kEq && known(n.b)) {
            const Sum s = sum_of(n.a);
            if (s.a != kNoRef && s.b == kNoRef && s.imm != 0) {
                f = compare(s.a, constant(*known(n.b) - s.imm), false);
            }
        }
        Node g{.op = IrOp::Guard, .expect = expect, .a = f, .imm = int32_t(bit)};
        g.exit = out();
        add(g);
    }

    void branch(const Step& step) {
        const Insn& in = step.insn;
        const uint32_t next = pc_ + 4;
        // (read before LR is written)
        const Ref target = in.op == Op::Bclr ? word(kWordLr) : in.op == Op::Bcctr ? word(kWordCtr) : kNoRef;
        const unsigned bo = in.op == Op::B ? 0x14 : in.d;
        const bool counts = (bo & 0x04) == 0 && in.op != Op::Bcctr;
        if (counts) {
            set_word(kWordCtr, plus_constant(word(kWordCtr), ~0u));
        }
        const Ref tested = counts ? compare(word(kWordCtr), constant(0), false)
                           : (bo & 0x10) == 0 ? field(in.a / 4u) : kNoRef;
        if (in.has(flag::kLk)) {
            set_word(kWordLr, constant(next));
        }

        if (tested != kNoRef) {
            const bool taken = step.flow != Flow::NotTaken;
            const unsigned bit = counts ? kEq : in.a % 4u;
            const bool when = counts ? (bo & 0x02) != 0 : (bo & 0x08) != 0;  // the bit for which it is taken
            guard(tested, bit, taken == when, [&] {
                if (taken || in.op == Op::Bc) {
                    const uint32_t to = in.has(flag::kAa) ? uint32_t(in.imm) : pc_ + uint32_t(in.imm);
                    const uint16_t other = exit(ExitKind::Link, taken ? next : to, trace_.cycles);
                    trace_.exits[other].branch = pc_;
                    trace_.exits[other].taken = !taken;
                    return other;
                }
                return exit(ExitKind::Dynamic, 0, trace_.cycles, target);
            });
        }
        if (step.flow == Flow::Return && !(known(target) && (*known(target) & ~3u) == step.to)) {
            Node g{.op = IrOp::GuardSame, .a = target, .aux = step.to};
            g.exit = exit(ExitKind::Dynamic, 0, trace_.cycles, target);
            add(g);
        }
        if (step.flow == Flow::Dynamic) {
            Node n{.op = IrOp::EndDynamic, .a = target};
            n.exit = exit(ExitKind::Dynamic, 0, trace_.cycles, target);
            add(n);
        }
    }

    // ------------------------------------------------------------------------------------------ memory
    // The Host for `size` bytes at `address`: one there is already, stretched if need be, or a new one.
    Ref host(const Sum& address, uint32_t size, bool write) {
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
        const Ref r = add(n);
        hosts_.push_back(r);
        return r;
    }
    Sum address_of(const Insn& in, bool indexed, bool update) {
        const Ref base = update ? word(in.a) : ra0(in);
        if (indexed) {
            return plus(base, word(in.b));
        }
        Sum s = sum_of(base);
        s.imm += uint32_t(in.imm);
        return s;
    }
    Node access(IrOp op, const Sum& address, uint8_t size, bool write) {
        const Ref h = host(address, size, write);
        Node n = here(op);
        n.size = size;
        n.a = address.a;
        n.b = address.b;
        n.imm = int32_t(address.imm);
        n.c = h;
        return n;
    }

    struct Form {
        uint8_t size;
        bool indexed = false;
        bool update = false;
        bool algebraic = false;
        bool reversed = false;
    };
    void load(const Insn& in, const Form& form) {
        const Sum address = address_of(in, form.indexed, form.update);
        Node n = access(IrOp::Load, address, form.size, false);
        n.algebraic = form.algebraic;
        n.reversed = form.reversed;
        n.exit = bail();
        const Ref updated = form.update ? make(address) : kNoRef;  // (before the access, whose own exit has it)
        const Ref r = add(n);
        if (form.update) {
            set_word(in.a, updated);
        }
        set_word(in.d, r);
        trace_.nodes[r].after = event();
    }
    void store(const Insn& in, const Form& form) {
        const Sum address = address_of(in, form.indexed, form.update);
        const Ref v = word(in.d);
        Node n = access(IrOp::Store, address, form.size, true);
        n.reversed = form.reversed;
        n.value = v;
        n.exit = bail();
        const Ref updated = form.update ? make(address) : kNoRef;  // (before the access, whose own exit has it)
        const Ref r = add(n);
        if (form.update) {
            set_word(in.a, updated);
        }
        trace_.nodes[r].after = event();
    }

    // The accesses of one instruction that all have to work, or none is made.
    Ref whole_host(const Sum& address, uint32_t bytes, bool write, uint32_t alignment) {
        const Ref h = host(address, bytes, write);
        Node n{.op = IrOp::CheckHost, .a = h, .b = address.a, .c = address.b, .imm = int32_t(address.imm), .aux = alignment};
        n.exit = bail();
        add(n);
        return h;
    }
    void multiple(const Insn& in, bool write) {
        Sum address = address_of(in, false, false);
        const Ref h = whole_host(address, 4 * (32u - in.d), write, 4);
        for (unsigned r = in.d; r < 32; ++r, address.imm += 4) {
            Node n = here(write ? IrOp::Store : IrOp::Load);
            n.sure = true;
            n.a = address.a;
            n.b = address.b;
            n.imm = int32_t(address.imm);
            n.c = h;
            if (write) {
                n.value = word(r);
                add(n);
            } else {
                set_word(r, add(n));
            }
        }
    }

    // ------------------------------------------------------------------------------------------ arithmetic
    // rD = a + b + CA, or with ~a, and CA
    void extended(const Insn& in, Ref a, Ref b, bool negated) {
        const Ref wide = add({.op = IrOp::Wide, .a = negated ? invert(a) : a, .b = b, .c = carry()});
        const Ref r = add({.op = IrOp::Low, .a = wide});
        set_carry(add({.op = IrOp::High, .a = wide}));
        result(in.d, in, r);
    }
    void add_carrying(const Insn& in, Ref a, Ref b) {
        const Ref r = make(plus(a, b));
        set_carry(binary(IrOp::Less, r, a));
        set_word(in.d, r);
    }
    void subtract_carrying(const Insn& in, Ref from, Ref a) {  // from - a; CA: no borrow
        const Ref r = binary(IrOp::Sub, from, a);
        set_carry(binary(IrOp::Xor, binary(IrOp::Less, from, a), constant(1)));
        set_word(in.d, r);
    }
    void rotate_and_mask(const Insn& in, Ref amount) {
        const uint32_t mask = rotate_mask(in.c, in.e);
        const Ref s = word(in.d);
        if (const auto k = known(amount); k && *k > 31) {
            amount = constant(*k & 31);
        }
        const auto n = known(amount);
        if (n && *n != 0 && mask == ~0u << *n) {
            result(in.a, in, binary(IrOp::Shl, s, amount));
        } else if (n && *n != 0 && mask == ~0u >> (32 - *n)) {
            result(in.a, in, binary(IrOp::Shr, s, constant(32 - *n)));
        } else {
            result(in.a, in, binary(IrOp::And, binary(IrOp::Rotl, s, amount), constant(mask)));
        }
    }
    void shift_algebraic(const Insn& in, Ref amount) {
        const Ref s = word(in.d);
        set_carry(is(amount, 0) ? constant(0) : add({.op = IrOp::SarCarry, .a = s, .b = amount}));
        result(in.a, in, binary(IrOp::Sar, s, amount));
    }
    void cr_logic(const Insn& in) {
        const Ref a = field_bit(in.a);
        const Ref b = field_bit(in.b);
        const Ref one = constant(1);
        Ref r = kNoRef;
        if (in.op == Op::Crand || in.op == Op::Crnand) {
            r = binary(IrOp::And, a, b);
        } else if (in.op == Op::Cror || in.op == Op::Crnor) {
            r = binary(IrOp::Or, a, b);
        } else if (in.op == Op::Crandc) {
            r = binary(IrOp::And, a, binary(IrOp::Xor, b, one));
        } else if (in.op == Op::Crorc) {
            r = binary(IrOp::Or, a, binary(IrOp::Xor, b, one));
        } else {
            r = in.a == in.b ? constant(0) : binary(IrOp::Xor, a, b);
        }
        if (in.op == Op::Crnand || in.op == Op::Crnor || in.op == Op::Creqv) {
            r = binary(IrOp::Xor, r, one);
        }
        const unsigned k = in.d / 4u;
        const unsigned shift = 3 - in.d % 4u;
        const Ref others = binary(IrOp::And, field(k), constant(0xFu & ~(1u << shift)));
        set_field(k, binary(IrOp::Or, others, binary(IrOp::Shl, r, constant(shift))));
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
        return add(n);
    }
    // rD = op(a, b), inline as `inlined` where that can be
    void spe(const Insn& in, Spe op, std::optional<IrOp> inlined) {
        const Ref b = word(in.b);
        const Ref a = inlined == IrOp::SpeArith ? word(in.a) : b;
        if (mode_.inline_spe && inlined) {
            const Ref r = add({.op = *inlined, .sure = clean_[b], .a = a, .b = b, .imm = int32_t(op)});
            clean_[r] = *inlined != IrOp::SpeToInt;
            spe_flags(op, a, b);
            set_word(in.d, r);
        } else {
            const Ref r = spe_call(op, inlined == IrOp::SpeArith ? word(in.a) : b, b);
            set_word(in.d, r);
            trace_.nodes[r].after = event();
        }
    }
    void spe_compare(const Insn& in, Spe op, Spe quiet) {
        const Ref a = word(in.a);
        const Ref b = word(in.b);
        const unsigned k = in.d / 4u;
        if (!mode_.inline_spe) {
            const Ref r = spe_call(op, a, b);
            set_field(k, r);
            trace_.nodes[r].after = event();
            return;
        }
        if (op != quiet) {
            const bool ask_a = !clean_[a] && !touched_[a];
            const bool ask_b = !clean_[b] && !touched_[b];
            if (ask_a || ask_b) {
                touched_[a] = touched_[b] = true;
                add({.op = IrOp::SpeTouch, .expect = ask_a, .sure = ask_b, .a = a, .b = b, .imm = int32_t(op)});
            }
            spe_flags(op, a, b);
        }
        set_field(k, add({.op = IrOp::SpeRelation, .a = a, .b = b, .imm = int32_t(quiet)}));
    }

    // ------------------------------------------------------------------------------------------ the rest
    void interpret(const Insn& in) {
        Node n = here(IrOp::Interpret);
        n.aux = uint32_t(trace_.interpreted.size());
        n.exit = bail();  // (its state is stored first)
        trace_.interpreted.push_back(in);
        add(n);
        // all of the state is in memory now. What was constant still is, but for what the instruction may have written
        for (size_t k = 0; k < words_.size(); ++k) {
            if (words_[k] != kNoRef && (k == in.d || !known(words_[k]))) {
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
        return add({.op = IrOp::State, .imm = int32_t(offset)});
    }
    void move_from_spr(const Insn& in) {
        if (in.spr == spr::kLr || in.spr == spr::kCtr) {
            set_word(in.d, word(in.spr == spr::kLr ? kWordLr : kWordCtr));
        } else if (in.spr == spr::kXer) {
            const Ref xer = add({.op = IrOp::Word, .imm = int32_t(kWordXer)});
            set_word(in.d, !ca_dirty_ ? xer
                                      : binary(IrOp::Or, binary(IrOp::And, xer, constant(~kXerCa)),
                                               binary(IrOp::Shl, ca_, constant(29))));
        } else if (const auto offset = plain_spr(in.spr)) {
            set_word(in.d, state(*offset));
        } else {
            interpret(in);
        }
    }
    void move_to_spr(const Insn& in) {
        if (in.spr == spr::kLr || in.spr == spr::kCtr) {
            set_word(in.spr == spr::kLr ? kWordLr : kWordCtr, word(in.d));
        } else if (const auto offset = plain_spr(in.spr)) {
            add({.op = IrOp::SetState, .a = word(in.d), .imm = int32_t(*offset)});
        } else {
            interpret(in);
        }
    }
    void set_ee(Ref v) {
        const Ref r = add({.op = IrOp::SetEe, .a = v});
        trace_.nodes[r].after = event();
    }
    void move_from_cr(const Insn& in) {
        uint32_t kept = 0;
        for (unsigned k = 0; k < 8; ++k) {
            kept |= fields_dirty_[k] ? 0 : 0xF0000000u >> (4 * k);
        }
        Ref r = kept == 0 ? constant(0) : binary(IrOp::And, add({.op = IrOp::Word, .imm = int32_t(kWordCr)}), constant(kept));
        for (unsigned k = 0; k < 8; ++k) {
            if (fields_dirty_[k]) {
                r = binary(IrOp::Or, r, binary(IrOp::Shl, fields_[k], constant(28 - 4 * k)));
            }
        }
        set_word(in.d, r);
    }

    void instruction(const Step& step) {
        const Insn& in = step.insn;
        const auto imm = uint32_t(in.imm);
        switch (in.op) {
            case Op::Addi: set_word(in.d, plus_constant(ra0(in), imm)); return;
            case Op::Addis: set_word(in.d, plus_constant(ra0(in), imm << 16)); return;
            case Op::Addic:
            case Op::AddicRc:
                add_carrying(in, word(in.a), constant(imm));
                if (in.op == Op::AddicRc) {
                    set_field(0, compare(word(in.d), constant(0), true));
                }
                return;
            case Op::Subfic: subtract_carrying(in, constant(imm), word(in.a)); return;
            case Op::Mulli: set_word(in.d, binary(IrOp::Mul, word(in.a), constant(imm))); return;
            case Op::Add: case Op::Addc: case Op::Adde: case Op::Addme: case Op::Addze: case Op::Subf: case Op::Subfc:
            case Op::Subfe: case Op::Subfme: case Op::Subfze: case Op::Neg: case Op::Mullw: case Op::Mulhw:
            case Op::Mulhwu: case Op::Divw: case Op::Divwu:
                if (in.has(flag::kOe)) {
                    interpret(in);
                } else {
                    arithmetic(in);
                }
                return;

            case Op::AndiRc:
            case Op::AndisRc:
                set_word(in.a, binary(IrOp::And, word(in.d), constant(in.op == Op::AndisRc ? imm << 16 : imm)));
                set_field(0, compare(word(in.a), constant(0), true));
                return;
            case Op::Ori: set_word(in.a, binary(IrOp::Or, word(in.d), constant(imm))); return;
            case Op::Oris: set_word(in.a, binary(IrOp::Or, word(in.d), constant(imm << 16))); return;
            case Op::Xori: set_word(in.a, binary(IrOp::Xor, word(in.d), constant(imm))); return;
            case Op::Xoris: set_word(in.a, binary(IrOp::Xor, word(in.d), constant(imm << 16))); return;
            case Op::And: result(in.a, in, binary(IrOp::And, word(in.d), word(in.b))); return;
            case Op::Andc: result(in.a, in, binary(IrOp::And, word(in.d), invert(word(in.b)))); return;
            case Op::Or: result(in.a, in, binary(IrOp::Or, word(in.d), word(in.b))); return;
            case Op::Orc: result(in.a, in, binary(IrOp::Or, word(in.d), invert(word(in.b)))); return;
            case Op::Xor: result(in.a, in, binary(IrOp::Xor, word(in.d), word(in.b))); return;
            case Op::Nand: result(in.a, in, invert(binary(IrOp::And, word(in.d), word(in.b)))); return;
            case Op::Nor: result(in.a, in, invert(binary(IrOp::Or, word(in.d), word(in.b)))); return;
            case Op::Eqv: result(in.a, in, invert(binary(IrOp::Xor, word(in.d), word(in.b)))); return;
            case Op::Extsb:
            case Op::Extsh:
                result(in.a, in, add({.op = IrOp::SignExtend, .a = word(in.d), .imm = in.op == Op::Extsb ? 8 : 16}));
                return;
            case Op::Cntlzw: result(in.a, in, add({.op = IrOp::LeadingZeros, .a = word(in.d)})); return;

            case Op::Rlwinm: rotate_and_mask(in, constant(in.b)); return;
            case Op::Rlwnm: rotate_and_mask(in, word(in.b)); return;
            case Op::Rlwimi: {
                const uint32_t mask = rotate_mask(in.c, in.e);
                const Ref inserted = binary(IrOp::And, binary(IrOp::Rotl, word(in.d), constant(in.b)), constant(mask));
                result(in.a, in, binary(IrOp::Or, binary(IrOp::And, word(in.a), constant(~mask)), inserted));
                return;
            }
            case Op::Slw:
            case Op::Srw:
                result(in.a, in, binary(in.op == Op::Slw ? IrOp::Shl : IrOp::Shr, word(in.d),
                                        binary(IrOp::And, word(in.b), constant(63))));
                return;
            case Op::Sraw: shift_algebraic(in, binary(IrOp::And, word(in.b), constant(63))); return;
            case Op::Srawi: shift_algebraic(in, constant(in.b)); return;

            case Op::Cmp:
            case Op::Cmpl: set_field(in.d / 4u, compare(word(in.a), word(in.b), in.op == Op::Cmp)); return;
            case Op::Cmpi:
            case Op::Cmpli: set_field(in.d / 4u, compare(word(in.a), constant(imm), in.op == Op::Cmpi)); return;

            case Op::B: case Op::Bc: case Op::Bclr: case Op::Bcctr:
                if (two_conditions(in)) {
                    interpret(in);
                } else {
                    branch(step);
                }
                return;

            case Op::Mcrf: set_field(in.d / 4u, field(in.a / 4u)); return;
            case Op::Crand: case Op::Crandc: case Op::Creqv: case Op::Crnand: case Op::Crnor: case Op::Cror:
            case Op::Crorc: case Op::Crxor:
                cr_logic(in);
                return;
            case Op::Mfcr: move_from_cr(in); return;
            case Op::Mtcrf: {
                const Ref s = word(in.d);
                for (unsigned k = 0; k < 8; ++k) {
                    if ((imm & (0x80u >> k)) != 0) {
                        set_field(k, binary(IrOp::And, binary(IrOp::Shr, s, constant(28 - 4 * k)), constant(15)));
                    }
                }
                return;
            }
            case Op::Isel: {
                const Ref a = ra0(in);
                const Ref b = word(in.b);
                const Ref f = field(in.c / 4u);
                if (const auto v = known(f)) {
                    set_word(in.d, ((*v >> (3 - in.c % 4u)) & 1) != 0 ? a : b);
                } else {
                    set_word(in.d, a == b ? a : add({.op = IrOp::Select, .a = a, .b = b, .c = f, .imm = in.c % 4}));
                }
                return;
            }

            case Op::Lbz: load(in, {.size = 1}); return;
            case Op::Lbzu: load(in, {.size = 1, .update = true}); return;
            case Op::Lbzx: load(in, {.size = 1, .indexed = true}); return;
            case Op::Lbzux: load(in, {.size = 1, .indexed = true, .update = true}); return;
            case Op::Lhz: load(in, {.size = 2}); return;
            case Op::Lhzu: load(in, {.size = 2, .update = true}); return;
            case Op::Lhzx: load(in, {.size = 2, .indexed = true}); return;
            case Op::Lhzux: load(in, {.size = 2, .indexed = true, .update = true}); return;
            case Op::Lha: load(in, {.size = 2, .algebraic = true}); return;
            case Op::Lhau: load(in, {.size = 2, .update = true, .algebraic = true}); return;
            case Op::Lhax: load(in, {.size = 2, .indexed = true, .algebraic = true}); return;
            case Op::Lhaux: load(in, {.size = 2, .indexed = true, .update = true, .algebraic = true}); return;
            case Op::Lwz: load(in, {.size = 4}); return;
            case Op::Lwzu: load(in, {.size = 4, .update = true}); return;
            case Op::Lwzx: load(in, {.size = 4, .indexed = true}); return;
            case Op::Lwzux: load(in, {.size = 4, .indexed = true, .update = true}); return;
            case Op::Lhbrx: load(in, {.size = 2, .indexed = true, .reversed = true}); return;
            case Op::Lwbrx: load(in, {.size = 4, .indexed = true, .reversed = true}); return;
            case Op::Stb: store(in, {.size = 1}); return;
            case Op::Stbu: store(in, {.size = 1, .update = true}); return;
            case Op::Stbx: store(in, {.size = 1, .indexed = true}); return;
            case Op::Stbux: store(in, {.size = 1, .indexed = true, .update = true}); return;
            case Op::Sth: store(in, {.size = 2}); return;
            case Op::Sthu: store(in, {.size = 2, .update = true}); return;
            case Op::Sthx: store(in, {.size = 2, .indexed = true}); return;
            case Op::Sthux: store(in, {.size = 2, .indexed = true, .update = true}); return;
            case Op::Stw: store(in, {.size = 4}); return;
            case Op::Stwu: store(in, {.size = 4, .update = true}); return;
            case Op::Stwx: store(in, {.size = 4, .indexed = true}); return;
            case Op::Stwux: store(in, {.size = 4, .indexed = true, .update = true}); return;
            case Op::Sthbrx: store(in, {.size = 2, .indexed = true, .reversed = true}); return;
            case Op::Stwbrx: store(in, {.size = 4, .indexed = true, .reversed = true}); return;
            case Op::Lmw: multiple(in, false); return;
            case Op::Stmw: multiple(in, true); return;
            case Op::Dcbz: {
                const Ref line = binary(IrOp::And, make(plus(ra0(in), word(in.b))), constant(~31u));
                add({.op = IrOp::Zero, .c = whole_host(sum_of(line), 32, true, 0), .imm = at(line).op == IrOp::Const ? at(line).imm : 0});
                return;
            }

            case Op::Mfspr: move_from_spr(in); return;
            case Op::Mtspr: move_to_spr(in); return;
            case Op::Mfmsr:
                if ((mode_.space & kMsrPr) != 0) {
                    interpret(in);
                } else {
                    set_word(in.d, state(offsetof(CpuState, msr)));
                }
                return;
            case Op::Wrtee:
            case Op::Wrteei:
                if ((mode_.space & kMsrPr) != 0) {
                    interpret(in);
                } else {
                    set_ee(in.op == Op::Wrteei ? constant(in.imm != 0 ? kMsrEe : 0) : word(in.d));
                }
                return;
            case Op::CacheNop: case Op::Msync: case Op::Mbar: case Op::Isync: return;

            case Op::Efsadd: spe(in, Spe::Add, IrOp::SpeArith); return;
            case Op::Efssub: spe(in, Spe::Sub, IrOp::SpeArith); return;
            case Op::Efsmul: spe(in, Spe::Mul, IrOp::SpeArith); return;
            case Op::Efsdiv: spe(in, Spe::Div, IrOp::SpeArith); return;
            case Op::Efsabs: set_word(in.d, binary(IrOp::And, word(in.a), constant(0x7FFFFFFF))); return;
            case Op::Efsnabs: set_word(in.d, binary(IrOp::Or, word(in.a), constant(0x80000000))); return;
            case Op::Efsneg: set_word(in.d, binary(IrOp::Xor, word(in.a), constant(0x80000000))); return;
            case Op::Efscmpgt: spe_compare(in, Spe::CmpGt, Spe::TstGt); return;
            case Op::Efscmplt: spe_compare(in, Spe::CmpLt, Spe::TstLt); return;
            case Op::Efscmpeq: spe_compare(in, Spe::CmpEq, Spe::TstEq); return;
            case Op::Efststgt: spe_compare(in, Spe::TstGt, Spe::TstGt); return;
            case Op::Efststlt: spe_compare(in, Spe::TstLt, Spe::TstLt); return;
            case Op::Efststeq: spe_compare(in, Spe::TstEq, Spe::TstEq); return;
            case Op::Efscfsi: spe(in, Spe::Cfsi, IrOp::SpeFromInt); return;
            case Op::Efscfui: spe(in, Spe::Cfui, IrOp::SpeFromInt); return;
            case Op::Efscfsf: spe(in, Spe::Cfsf, std::nullopt); return;
            case Op::Efscfuf: spe(in, Spe::Cfuf, std::nullopt); return;
            case Op::Efsctsi: spe(in, Spe::Ctsi, IrOp::SpeToInt); return;
            case Op::Efsctui: spe(in, Spe::Ctui, IrOp::SpeToInt); return;
            case Op::Efsctsiz: spe(in, Spe::Ctsiz, IrOp::SpeToInt); return;
            case Op::Efsctuiz: spe(in, Spe::Ctuiz, IrOp::SpeToInt); return;
            case Op::Efsctsf: spe(in, Spe::Ctsf, std::nullopt); return;
            case Op::Efsctuf: spe(in, Spe::Ctuf, std::nullopt); return;

            case Op::Mcrxr: case Op::Lwarx: case Op::StwcxRc: case Op::Tw: case Op::Twi: case Op::Mtmsr:
            case Op::Tlbre: case Op::Tlbsx: case Op::Tlbsync:
            // (the last of their paths)
            case Op::Illegal: case Op::Count_: case Op::Sc: case Op::Rfi: case Op::Rfci: case Op::Rfdi: case Op::Rfmci:
            case Op::Wait: case Op::Tlbwe: case Op::Tlbivax:
                interpret(in);
                return;
        }
    }

    void arithmetic(const Insn& in) {
        const Ref a = word(in.a);
        const Ref b = word(in.b);
        const auto high = [&](bool is_signed) {
            return add({.op = IrOp::MulHigh, .a = a, .b = b, .imm = is_signed ? 1 : 0});
        };
        if (in.op == Op::Add) {
            result(in.d, in, make(plus(a, b)));
        } else if (in.op == Op::Subf) {
            result(in.d, in, binary(IrOp::Sub, b, a));
        } else if (in.op == Op::Neg) {
            result(in.d, in, binary(IrOp::Sub, constant(0), a));
        } else if (in.op == Op::Addc) {
            add_carrying(in, a, b);
            record(in, word(in.d));
        } else if (in.op == Op::Subfc) {
            subtract_carrying(in, b, a);
            record(in, word(in.d));
        } else if (in.op == Op::Adde || in.op == Op::Subfe) {
            extended(in, a, b, in.op == Op::Subfe);
        } else if (in.op == Op::Addme || in.op == Op::Subfme) {
            extended(in, a, constant(~0u), in.op == Op::Subfme);
        } else if (in.op == Op::Addze || in.op == Op::Subfze) {
            extended(in, a, constant(0), in.op == Op::Subfze);
        } else if (in.op == Op::Mullw) {
            result(in.d, in, binary(IrOp::Mul, a, b));
        } else if (in.op == Op::Mulhw || in.op == Op::Mulhwu) {
            result(in.d, in, high(in.op == Op::Mulhw));
        } else {
            result(in.d, in, add({.op = IrOp::Divide, .a = a, .b = b, .imm = in.op == Op::Divw ? 1 : 0}));
        }
    }

    const Path& path_;
    const Mode& mode_;
    Trace trace_;
    std::vector<bool> touched_;  // by node: what a compare of it adds to the sticky flags is there already
    std::vector<bool> clean_;  // by node: as an SPE number, a zero or neither special nor denormal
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
