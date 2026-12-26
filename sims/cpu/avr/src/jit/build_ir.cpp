#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>

#include "avr/interp.h"
#include "avr/semantics.h"
#include "jit/ir.h"

namespace sim::avr::jit {

namespace {

constexpr Flag constant(bool value) {
    return Flag{FlagKind::Const, uint8_t(value)};
}

class Builder {
   public:
    Builder(const Core& core, const Path& path) : core_(core), path_(path) {
        regs_.fill(kNoRef);
        flags_in_memory();
    }

    Trace build() {
        out_.head = path_.steps.front().pc;
        out_.guest_insns = path_.steps.size();
        for (step_ = 0; step_ < path_.steps.size(); step_++) {
            const Step& s = path_.steps[step_];
            pc_ = s.pc;
            before_ = cycles_;
            cycles_ += s.insn.cycles;
            if (s.flow == Flow::Taken) {
                cycles_ += s.skip_words != 0 ? s.skip_words : 1;
            }
            out_.last_start = before_;
            insn(s);
        }
        out_.cycles = cycles_;
        if (!path_.ends_dynamic) {
            Node end{.op = IrOp::End};
            end.exit = exit(ExitKind::Link, path_.next, cycles_);
            add(end);
        }
        return std::move(out_);
    }

   private:
    // ---------------------------------------------------------------------------------- values
    Ref add(Node n) {
        n.guest = uint16_t(step_);
        out_.nodes.push_back(n);
        return Ref(out_.nodes.size() - 1);
    }
    const Node& node(Ref r) const {
        return out_.nodes[r];
    }
    std::optional<uint32_t> value_of(Ref r) const {
        if (r != kNoRef && node(r).op == IrOp::Const) {
            return uint32_t(node(r).imm);
        }
        return std::nullopt;
    }
    Ref constant_value(uint32_t v, bool wide) {
        const auto [it, fresh] = constants_.try_emplace({v, wide}, kNoRef);
        if (fresh) {
            it->second = add(Node{.op = IrOp::Const, .wide = wide, .imm = int32_t(v)});
        }
        return it->second;
    }
    Ref c8(uint32_t v) {
        return constant_value(v & 0xFF, false);
    }
    Ref c16(uint32_t v) {
        return constant_value(v & 0xFFFF, true);
    }
    Ref reg(uint8_t r) {
        if (regs_[r] == kNoRef) {
            if (entry_[r] == kNoRef) {
                entry_[r] = add(Node{.op = IrOp::Reg, .imm = r});
            }
            return entry_[r];
        }
        return regs_[r];
    }
    void set_reg(uint8_t r, Ref v) {
        // a register given back the value it came in with needs no store
        regs_[r] = v == entry_[r] ? kNoRef : v;
    }
    Ref lo(Ref w) {
        const Node n = node(w);
        if (n.op == IrOp::Const) {
            return c8(uint32_t(n.imm));
        }
        if (n.op == IrOp::Pair) {
            return n.a;
        }
        return add(Node{.op = IrOp::Lo, .a = w});
    }
    Ref hi(Ref w) {
        const Node n = node(w);
        if (n.op == IrOp::Const) {
            return c8(uint32_t(n.imm) >> 8);
        }
        if (n.op == IrOp::Pair) {
            return n.b;
        }
        return add(Node{.op = IrOp::Hi, .a = w});
    }
    // The wide value whose halves these are, if there is one already (or it is free).
    std::optional<Ref> existing_pair(Ref l, Ref h) {
        const auto lv = value_of(l);
        const auto hv = value_of(h);
        if (lv && hv) {
            return c16(*lv | (*hv << 8));
        }
        if (node(l).op == IrOp::Lo && node(h).op == IrOp::Hi && node(l).a == node(h).a) {
            return node(l).a;
        }
        if (const auto it = pairs_.find({l, h}); it != pairs_.end()) {
            return it->second;
        }
        return std::nullopt;
    }
    Ref pair(Ref l, Ref h) {
        if (const auto p = existing_pair(l, h)) {
            return *p;
        }
        const Ref p = add(Node{.op = IrOp::Pair, .wide = true, .a = l, .b = h});
        pairs_[{l, h}] = p;
        return p;
    }
    Ref reg_pair(uint8_t low) {
        const Ref l = reg(low);
        const Ref h = reg(uint8_t(low + 1));
        return pair(l, h);
    }
    void set_reg_pair(uint8_t low, Ref w) {
        const Ref l = lo(w);
        const Ref h = hi(w);
        set_reg(low, l);
        set_reg(uint8_t(low + 1), h);
    }
    // w as a root and a constant: w = root + k, modulo 2^16
    std::pair<Ref, uint32_t> split(Ref w) const {
        uint32_t k = 0;
        while (node(w).wide && node(w).carry.kind == FlagKind::None) {
            const Node& n = node(w);
            const auto kb = value_of(n.b);
            if (n.op == IrOp::Add && kb) {
                k += *kb;
            } else if (n.op == IrOp::Sub && kb) {
                k -= *kb;
            } else {
                break;
            }
            w = n.a;
        }
        return {w, k & 0xFFFF};
    }
    // w + k, folded into one addition of a constant to a root, so accesses around one pointer share their range check
    Ref plus(Ref w, uint32_t k) {
        const auto [root, k0] = split(w);
        w = root;
        k = (k + k0) & 0xFFFF;
        if (k == 0) {
            return w;
        }
        if (const auto kw = value_of(w)) {
            return c16(*kw + k);
        }
        const Ref kr = c16(k);
        const auto key = std::pair{w, k};
        if (const auto it = sums_.find(key); it != sums_.end()) {
            return it->second;
        }
        const Ref sum = add(Node{.op = IrOp::Add, .wide = true, .a = w, .b = kr});
        sums_[key] = sum;
        return sum;
    }

    // ---------------------------------------------------------------------------------- flags
    void flags_in_memory() {
        for (unsigned f = 0; f < kFlags; f++) {
            flags_[f] = Flag{FlagKind::Memory, uint8_t(f)};
        }
    }
    void set_flag(unsigned f, Flag v) {
        flags_[f] = v;
    }
    Flag zero(Ref v) const {
        if (const auto k = value_of(v)) {
            return constant(*k == 0);
        }
        return Flag{FlagKind::Zero, 0, v};
    }
    Flag sign(Ref v) const {
        if (const auto k = value_of(v)) {
            return constant((*k & (node(v).wide ? 0x8000u : 0x80u)) != 0);
        }
        return Flag{FlagKind::Sign, 0, v};
    }
    Flag bit(Ref v, unsigned b) const {
        if (const auto k = value_of(v)) {
            return constant(((*k >> b) & 1) != 0);
        }
        // (a bit of a half is a bit of the whole, which is likelier to be in a register)
        if (node(v).op == IrOp::Lo) {
            return Flag{FlagKind::Bit, uint8_t(b), node(v).a};
        }
        if (node(v).op == IrOp::Hi) {
            return Flag{FlagKind::Bit, uint8_t(b + 8), node(v).a};
        }
        return Flag{FlagKind::Bit, uint8_t(b), v};
    }
    using Result = Sum<Ref, Flag>;
    static constexpr Flag kNoCarry{FlagKind::None};

    // a +- b +- carry. An operation on constants is not folded away: its flags are recipes that name it, and the emitter
    // computes constants cheaply enough.
    Result arithmetic(IrOp op, Ref a, Ref b, Flag carry, bool compare) {
        if (carry.kind == FlagKind::Const && carry.bit == 0) {
            carry = kNoCarry;
        }
        const Ref v = add(Node{.op = op, .wide = node(a).wide, .compare = compare, .a = a, .b = b, .carry = carry});
        return {v, Flag{FlagKind::Carry, 0, v}, Flag{FlagKind::Half, 0, v}, Flag{FlagKind::Overflow, 0, v},
                Flag{FlagKind::Less, 0, v}};
    }
    Ref logic(IrOp op, Ref a, Ref b) {
        const auto ka = value_of(a);
        const auto kb = value_of(b);
        if (a == b) {
            return op == IrOp::Xor ? c8(0) : a;
        }
        if (ka && kb) {
            return c8(op == IrOp::And ? *ka & *kb : op == IrOp::Or ? *ka | *kb : *ka ^ *kb);
        }
        return add(Node{.op = op, .a = a, .b = b});
    }
    // Z after CPC, SBC and SBCI: set if v is zero and it was set
    Flag chained_zero(Flag old_zero, Ref v) {
        switch (old_zero.kind) {
            case FlagKind::Const: return old_zero.bit == 0 ? constant(false) : zero(v);
            case FlagKind::Zero:
                if (node(old_zero.a).wide == node(v).wide) {
                    return Flag{FlagKind::Zero, 0, add(Node{.op = IrOp::Or, .wide = node(v).wide, .a = old_zero.a, .b = v})};
                }
                break;
            case FlagKind::None: case FlagKind::Memory: case FlagKind::Bit: case FlagKind::Sign: case FlagKind::Carry:
            case FlagKind::Half: case FlagKind::Overflow: case FlagKind::Less: case FlagKind::SignXorBit0:
                break;
        }
        // SREG in memory, or a mix of widths: make both halves of the question bytes that are 0 when Z holds
        const Ref was = add(Node{.op = IrOp::Xor, .a = flag_byte(old_zero), .b = c8(1)});
        const Ref now = node(v).wide ? add(Node{.op = IrOp::Or, .a = lo(v), .b = hi(v)}) : v;
        return Flag{FlagKind::Zero, 0, add(Node{.op = IrOp::Or, .a = was, .b = now})};
    }
    // A flag as a byte, 0 or 1: 0 + 0 + flag
    Ref flag_byte(Flag f) {
        return add(Node{.op = IrOp::Add, .a = c8(0), .b = c8(0), .carry = f});
    }

    // ---------------------------------------------------------------------------------- ways out
    uint16_t exit(ExitKind kind, uint16_t pc, uint32_t cycles) {
        Exit e{.kind = kind, .pc = pc, .cycles = cycles, .sp = sp_, .flags = flags_};
        e.regs = regs_;
        out_.exits.push_back(e);
        return uint16_t(out_.exits.size() - 1);
    }
    // In front of the current instruction. The guest state must not have been changed yet.
    uint16_t bail() {
        if (bail_step_ != step_) {
            bail_ = exit(ExitKind::Bail, pc_, before_);
            bail_step_ = step_;
        }
        return bail_;
    }

    // ---------------------------------------------------------------------------------- memory
    struct Address {
        Ref root = kNoRef;  // kNoRef: `offset` is the address
        int32_t offset = 0;
    };
    // The address of `size` bytes at w + k, checked to be in the SRAM.
    Address checked(Ref w, int32_t k, uint32_t size) {
        const auto [root, k0] = split(w);
        if (const auto fixed = value_of(root)) {
            // the caller looks at a fixed address itself
            return Address{kNoRef, int32_t((*fixed + k0) & 0xFFFF) + int32_t(k)};
        }
        const int32_t offset = int16_t(uint16_t(k0)) + int32_t(k);
        // Extend the check made for this pointer before, unless that would make it cover much more than was accessed.
        if (const auto it = checks_.find(root); it != checks_.end()) {
            Node& check = out_.nodes[it->second];
            const int32_t low = std::min(check.imm, offset);
            const int32_t high = std::max(check.imm + int32_t(check.aux), offset + int32_t(size));
            if (high - low <= kMaxCheckedSpan) {
                check.imm = low;
                check.aux = uint32_t(high - low);
                return Address{root, offset};
            }
        }
        Node check{.op = IrOp::Check, .a = root, .imm = offset, .aux = size};
        check.exit = bail();
        checks_[root] = add(check);
        return Address{root, offset};
    }

    // Whether an access at a fixed address is one the translator does itself or through a device.
    enum class Fixed : uint8_t { Memory, Device, Gated, Special, Interpret };
    Fixed classify(int32_t address, bool write) const {
        if (address < 0x20 || address > 0xFFFF) {
            return Fixed::Interpret;
        }
        const auto a = uint16_t(address);
        if (core_.sram(a)) {
            return Fixed::Memory;
        }
        if (a >= 0x100) {
            return Fixed::Interpret;
        }
        if (a == kSpl || a == kSph || a == kSreg) {
            return Fixed::Special;
        }
        switch (write ? core_.write_access[a] : core_.read_access[a]) {
            case Access::Plain: return Fixed::Memory;
            case Access::Device: return Fixed::Device;
            case Access::Gated: return Fixed::Gated;
            case Access::Sreg: return Fixed::Special;
        }
        return Fixed::Interpret;
    }

    Ref sp() {
        if (sp_ != kNoRef) {
            return sp_;
        }
        if (entry_sp_ == kNoRef) {
            entry_sp_ = add(Node{.op = IrOp::Sp, .wide = true});
        }
        return entry_sp_;
    }
    void set_sp(Ref v) {
        sp_ = v == entry_sp_ ? kNoRef : v;
    }

    // Leave in front of this instruction, whatever happens: an access only the interpreter can do.
    void always_bail() {
        Node g{.op = IrOp::Guard, .expect = true, .carry = constant(false)};
        g.exit = bail();
        add(g);
    }

    Ref load_fixed(int32_t address) {
        switch (classify(address, false)) {
            case Fixed::Memory: return add(Node{.op = IrOp::Load, .imm = address});
            case Fixed::Special:
                if (address == kSreg) {
                    Node n{.op = IrOp::SregValue};
                    n.exit = exit(ExitKind::Bail, pc_, before_);
                    const Ref v = add(n);
                    flags_in_memory();
                    return v;
                }
                return address == kSpl ? lo(sp()) : hi(sp());
            case Fixed::Device: case Fixed::Gated: {
                // (its exit needs the state after the instruction: finish_device())
                device_node_ = add(Node{.op = IrOp::ReadDevice, .imm = address, .cycles = before_ + insn_cycles()});
                return device_node_;
            }
            case Fixed::Interpret: break;
        }
        always_bail();
        return c8(0);
    }
    void store_fixed(int32_t address, Ref v) {
        switch (classify(address, true)) {
            case Fixed::Memory: add(Node{.op = IrOp::Store, .b = v, .imm = address}); return;
            case Fixed::Special:
                if (address == kSreg) {
                    if (irqs_possible_) {
                        Node n{.op = IrOp::CheckIrq};
                        n.exit = bail();
                        add(n);
                    }
                    add(Node{.op = IrOp::SregStore, .a = v});
                    flags_in_memory();
                } else if (address == kSpl) {
                    set_sp(pair(v, hi(sp())));
                } else {
                    set_sp(pair(lo(sp()), v));
                }
                return;
            case Fixed::Gated: {
                Node n{.op = IrOp::CheckGate, .b = v, .imm = address};
                n.exit = bail();
                add(n);
                add(Node{.op = IrOp::Store, .b = v, .imm = address});
                return;
            }
            case Fixed::Device: {
                const Ref w = add(Node{.op = IrOp::WriteDevice, .b = v, .imm = address, .cycles = before_ + insn_cycles()});
                device_node_ = w;
                return;
            }
            case Fixed::Interpret: break;
        }
        always_bail();
    }
    uint32_t insn_cycles() const {
        return path_.steps[step_].insn.cycles;
    }
    // The device access of this instruction gets its exit: the state after it.
    void finish_device(Ref access, uint16_t next) {
        const uint16_t e = exit(ExitKind::Event, next, cycles_);
        out_.nodes[access].exit = e;
    }

    Ref load(Ref pointer, int32_t k) {
        const Address a = checked(pointer, k, 1);
        if (a.root == kNoRef) {
            return load_fixed(a.offset);
        }
        return add(Node{.op = IrOp::Load, .a = a.root, .imm = a.offset});
    }
    void store(Ref pointer, int32_t k, Ref v) {
        const Address a = checked(pointer, k, 1);
        if (a.root == kNoRef) {
            store_fixed(a.offset, v);
            return;
        }
        add(Node{.op = IrOp::Store, .a = a.root, .b = v, .imm = a.offset});
    }

    void push_return(uint16_t to) {
        const Ref s = sp();
        const Address a = checked(s, -1, 2);  // the high byte at SP - 1, the low one at SP
        const auto swapped = uint16_t((to << 8) | (to >> 8));
        if (a.root == kNoRef && !(classify(a.offset, true) == Fixed::Memory && classify(a.offset + 1, true) == Fixed::Memory)) {
            always_bail();
        }
        add(Node{.op = IrOp::Store, .wide = true, .a = a.root, .b = c16(swapped), .imm = a.offset});
        set_sp(plus(s, 0xFFFE));
    }

    // ---------------------------------------------------------------------------------- instructions
    void guard(Flag f, bool value_if_followed, uint16_t other_pc, uint32_t other_cycles) {
        if (f.kind == FlagKind::Const) {
            if ((f.bit != 0) != value_if_followed) {
                // the path goes where the program cannot: leave here, always
                Node g{.op = IrOp::Guard, .expect = value_if_followed, .carry = f};
                g.exit = exit(ExitKind::Link, other_pc, other_cycles);
                add(g);
            }
            return;
        }
        Node g{.op = IrOp::Guard, .expect = value_if_followed, .carry = f};
        g.exit = exit(ExitKind::Link, other_pc, other_cycles);
        add(g);
    }
    void branch(const Step& s, Flag f, bool taken_when) {
        const auto next = uint16_t((s.pc + 1u) & kPcMask);
        const auto target = uint16_t((next + s.insn.k) & kPcMask);
        const bool taken = s.flow == Flow::Taken;
        guard(f, taken ? taken_when : !taken_when, taken ? next : target, before_ + (taken ? 1 : 2));
    }
    void skip(const Step& s, Flag f, bool skips_when) {
        const auto next = uint16_t((s.pc + 1u) & kPcMask);
        const auto over = uint16_t((next + s.skip_words) & kPcMask);
        const bool taken = s.flow == Flow::Taken;
        guard(f, taken ? skips_when : !skips_when, taken ? next : over, before_ + (taken ? 1u : 1u + s.skip_words));
    }

    // ADD/ADC, SUB/SBC, ... on two registers in a row whose halves are already together: one 16-bit operation. Returns
    // whether it consumed the next instruction as well.
    bool fuse(const Step& s) {
        if (step_ + 1 >= path_.steps.size()) {
            return false;
        }
        const Insn& x = s.insn;
        const Insn& y = path_.steps[step_ + 1].insn;
        const auto both = [&](Op first, Op second) { return x.op == first && y.op == second; };
        const bool add_pair = both(Op::Add, Op::Adc);
        const bool sub_pair = both(Op::Sub, Op::Sbc);
        const bool imm_pair = both(Op::Subi, Op::Sbci);
        const bool cp_pair = both(Op::Cp, Op::Cpc);
        const bool cpi_pair = both(Op::Cpi, Op::Cpc);
        if (!add_pair && !sub_pair && !imm_pair && !cp_pair && !cpi_pair) {
            return false;
        }
        // the second must read what the first did not write
        const bool writes = add_pair || sub_pair || imm_pair;
        if (writes && (y.rd == x.rd || (!imm_pair && y.rr == x.rd))) {
            return false;
        }
        const auto a = existing_pair(reg(x.rd), reg(y.rd));
        const Ref low = imm_pair || cpi_pair ? c8(x.k) : reg(x.rr);
        const Ref high = imm_pair ? c8(y.k) : reg(y.rr);
        const auto b = existing_pair(low, high);
        if (!a || !b) {
            return false;
        }
        const auto [v, carry, half, overflow, less] = arithmetic(add_pair ? IrOp::Add : IrOp::Sub, *a, *b, kNoCarry, !writes);
        set_flag(kFlagC, carry);
        set_flag(kFlagH, half);
        set_flag(kFlagV, overflow);
        set_flag(kFlagS, less);
        set_flag(kFlagN, sign(v));
        set_flag(kFlagZ, zero(v));
        if (writes) {
            const Ref l = lo(v);
            const Ref h = hi(v);
            if (add_pair) {
                set_flag(kFlagZ, zero(h));  // ADC does not look at the Z before it, as SBC and CPC do
            }
            set_reg(x.rd, l);
            set_reg(y.rd, h);
        }
        step_++;
        before_ = cycles_;
        cycles_ += y.cycles;
        pc_ = path_.steps[step_].pc;
        out_.last_start = before_;
        return true;
    }

    // semantics.h over this translator's values: arithmetic makes a node, and its flags are recipes that name it.
    struct Domain {
        Builder& b;
        const Step& step_of;

        Ref reg(uint8_t r) { return b.reg(r); }
        void set_reg(uint8_t r, Ref v) { b.set_reg(r, v); }
        Ref pair(uint8_t r) { return b.reg_pair(r); }
        void set_pair(uint8_t r, Ref w) { b.set_reg_pair(r, w); }
        void copy_pair(uint8_t to, uint8_t from) {
            const Ref l = b.reg(from);
            const Ref h = b.reg(uint8_t(from + 1));
            b.set_reg(to, l);
            b.set_reg(uint8_t(to + 1), h);
        }

        template <unsigned S>
        Ref constant(uint32_t v) { return S == 1 ? b.c8(v) : b.c16(v); }
        template <unsigned S>
        Result add(Ref x, Ref y, Flag carry = kNoCarry) { return b.arithmetic(IrOp::Add, x, y, carry, false); }
        template <unsigned S>
        Result subtract(Ref x, Ref y, Flag carry = kNoCarry) { return b.arithmetic(IrOp::Sub, x, y, carry, false); }
        Result compare(Ref x, Ref y, Flag carry = kNoCarry) { return b.arithmetic(IrOp::Sub, x, y, carry, true); }
        Ref both_bits(Ref x, Ref y) { return b.logic(IrOp::And, x, y); }
        Ref either_bit(Ref x, Ref y) { return b.logic(IrOp::Or, x, y); }
        Ref one_bit(Ref x, Ref y) { return b.logic(IrOp::Xor, x, y); }
        Ref complement(Ref a) { return b.logic(IrOp::Xor, a, b.c8(0xFF)); }
        Ref swapped(Ref a) { return b.add(Node{.op = IrOp::Swap, .a = a}); }
        Ref step(Ref w, int by) { return b.plus(w, uint16_t(by)); }
        template <Op kOp>
        Ref shifted(Ref a) {
            Node n{.op = kOp == Op::Lsr ? IrOp::Shr1 : kOp == Op::Asr ? IrOp::Sar1 : IrOp::Ror, .a = a};
            if (kOp == Op::Ror) {
                n.carry = c();
            }
            return b.add(n);
        }
        Ref multiply(bool a_signed, bool b_signed, Ref x, Ref y) {
            return b.add(Node{.op = IrOp::Mul, .wide = true, .a = x, .b = y, .imm = (a_signed ? 1 : 0) | (b_signed ? 2 : 0)});
        }
        Ref doubled(Ref w) { return b.add(Node{.op = IrOp::Shl1, .wide = true, .a = w}); }
        Ref with_t(Ref a, uint8_t n) { return b.add(Node{.op = IrOp::Bld, .a = a, .imm = n}); }
        void set_t(Ref a, uint8_t n) { b.add(Node{.op = IrOp::SetT, .a = a, .imm = n}); }

        static Flag known(bool f) { return ::sim::avr::jit::constant(f); }
        template <unsigned S>
        Flag zero(Ref v) { return b.zero(v); }
        template <unsigned S>
        Flag sign(Ref v) { return b.sign(v); }
        template <unsigned S>
        Flag bit(Ref v, unsigned n) { return b.bit(v, n); }
        Flag equal(Ref x, Ref y) {
            const Ref d = b.add(Node{.op = IrOp::Sub, .compare = true, .a = x, .b = y});
            return x == y ? known(true) : Flag{FlagKind::Zero, 0, d};
        }
        Flag still_zero(Ref v) { return b.chained_zero(b.flags_[kFlagZ], v); }
        static Flag shift_overflow(Ref v, Ref a) { return Flag{FlagKind::SignXorBit0, 0, v, a}; }
        Flag c() const { return b.flags_[kFlagC]; }
        Flag status(uint8_t n) const {
            return n < kFlags ? b.flags_[n] : Flag{FlagKind::Bit, n, kNoRef};  // T and I live in memory
        }
        template <uint8_t kMask>
        void set_flags(const Status<Flag>& f) {
            const std::array<const Flag*, kFlags> by_bit{&f.c, &f.z, &f.n, &f.v, &f.s, &f.h};
            for (unsigned n = 0; n < kFlags; n++) {
                if ((kMask >> n) & 1) {
                    b.set_flag(n, *by_bit[n]);
                }
            }
        }
        void set_status(uint8_t n, bool on) {
            if (n < kFlags) {
                b.set_flag(n, known(on));
                return;
            }
            if (n == 7 && on && irqs_possible_) {
                Node check{.op = IrOp::CheckIrq};
                check.exit = b.bail();
                b.add(check);
            }
            b.add(Node{.op = on ? IrOp::SetBits : IrOp::ClearBits, .imm = kSreg, .aux = 1u << n});
        }

        Ref load(Ref p, uint16_t k) { return b.load(p, k); }
        void store(Ref p, uint16_t k, Ref v) { b.store(p, k, v); }
        Ref load_at(uint16_t address) { return b.load_fixed(address); }
        void store_at(uint16_t address, Ref v) { b.store_fixed(address, v); }
        void write_bit(uint16_t address, uint8_t n, bool on) {
            const Access access = b.core_.write_access[address];
            if (access == Access::Plain) {
                b.add(Node{.op = on ? IrOp::SetBits : IrOp::ClearBits, .imm = address, .aux = 1u << n});
            } else if (access == Access::Device) {
                b.device_node_ = b.add(Node{.op = IrOp::WriteBit, .expect = on, .imm = address, .aux = n,
                                            .cycles = b.before_ + b.insn_cycles()});
            } else {
                b.always_bail();
            }
        }
        Ref load_flash(Ref z) {
            const auto k = b.value_of(z);
            return k ? b.c8(flash_byte(b.core_.flash, uint16_t(*k))) : b.add(Node{.op = IrOp::Lpm, .a = z});
        }
        void push(Ref v) {
            const Ref p = b.sp();
            b.store(p, 0, v);
            b.set_sp(b.plus(p, 0xFFFF));
        }
        // (the load first: a way out in front of this instruction needs the stack pointer as it was)
        Ref pop() {
            const Ref p = b.plus(b.sp(), 1);
            const Ref v = b.load(p, 0);
            b.set_sp(p);
            return v;
        }

        void branch(const Insn&, Flag f, bool when) { b.branch(step_of, f, when); }
        void skip(const Insn&, Flag f, bool when) {
            if (b.device_node_ != kNoRef) {
                b.device_skip();
                return;
            }
            b.skip(step_of, f, when);
        }
        static void jump(const Insn&) {}  // (the path follows it)
        void jump_indirect(Ref z) { b.end_dynamic(z); }
        void call(const Insn&) { b.push_return(b.next_pc()); }
        void call_indirect(Ref z) {
            b.push_return(b.next_pc());
            b.end_dynamic(z);
        }
        void return_() { b.return_from(step_of); }
    };

    void insn(const Step& s) {
        device_node_ = kNoRef;
        Domain domain{*this, s};
        if (!fuse(s) && !perform(domain, s.insn)) {
            if (s.insn.op == Op::Wdr) {
                add(Node{.op = IrOp::Wdr, .cycles = cycles_});
            } else if (s.insn.op != Op::Break) {
                always_bail();  // (select_path leaves them out)
            }
        }
        if (device_node_ != kNoRef) {
            finish_device(device_node_, next_pc());
        }
    }

    // The current instruction's.
    uint16_t next_pc() const {
        const Step& s = path_.steps[step_];
        return uint16_t((s.pc + s.insn.words) & kPcMask);
    }

    void return_from(const Step& s) {
        const Ref p = sp();
        const Address a = checked(p, 1, 2);
        if (a.root == kNoRef && !(classify(a.offset, false) == Fixed::Memory && classify(a.offset + 1, false) == Fixed::Memory)) {
            always_bail();
        }
        if (s.flow == Flow::Return) {
            Node g{.op = IrOp::GuardWord, .a = a.root, .imm = a.offset};
            g.aux = uint16_t((s.return_to << 8) | (s.return_to >> 8));
            g.exit = bail();
            add(g);
            set_sp(plus(p, 2));
            return;
        }
        // the high byte is the lower one
        const Ref h = add(Node{.op = IrOp::Load, .a = a.root, .imm = a.offset});
        const Ref l = add(Node{.op = IrOp::Load, .a = a.root, .imm = a.offset + 1});
        const Ref target = pair(l, h);
        set_sp(plus(p, 2));
        end_dynamic(target);
    }

    // SBIC/SBIS on a device's register: the event, if there is one, falls between the read and the skip, so the
    // interpreter makes the read and sees to the skip. Rare enough.
    void device_skip() {
        if (size_t(device_node_) + 1 != out_.nodes.size()) {
            throw std::logic_error("avr jit: a device read is not the last operation");
        }
        out_.nodes.pop_back();
        device_node_ = kNoRef;
        always_bail();
    }

    void end_dynamic(Ref target) {
        Node n{.op = IrOp::EndDynamic, .a = target};
        n.exit = exit(ExitKind::Dynamic, 0, cycles_);
        add(n);
    }

    static constexpr int32_t kMaxCheckedSpan = 80;

    const Core& core_;
    const Path& path_;
    Trace out_;
    size_t step_ = 0;
    uint16_t pc_ = 0;
    uint32_t before_ = 0;  // the cycles up to the current instruction
    uint32_t cycles_ = 0;  // and after it

    std::array<Ref, 32> regs_{};
    std::array<Ref, 32> entry_ = [] {
        std::array<Ref, 32> none{};
        none.fill(kNoRef);
        return none;
    }();
    Ref sp_ = kNoRef;
    Ref entry_sp_ = kNoRef;
    std::array<Flag, kFlags> flags_{};
    Ref device_node_ = kNoRef;
    size_t bail_step_ = ~size_t(0);
    uint16_t bail_ = 0;
    // whether an interrupt line can be up here: always, as an ISR and a CLI section run with lines up
    static constexpr bool irqs_possible_ = true;

    std::map<std::pair<uint32_t, bool>, Ref> constants_;
    std::map<std::pair<Ref, Ref>, Ref> pairs_;
    std::map<std::pair<Ref, uint32_t>, Ref> sums_;
    std::map<Ref, Ref> checks_;  // by root pointer
};

}  // namespace

Trace build_ir(const Core& core, const Path& path) {
    return Builder(core, path).build();
}

}  // namespace sim::avr::jit
