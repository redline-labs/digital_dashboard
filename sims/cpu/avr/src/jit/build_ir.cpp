#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>

#include "avr/cpu.h"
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
    void zn(Ref v) {
        set_flag(kFlagZ, zero(v));
        set_flag(kFlagN, sign(v));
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
    void logic_flags(Ref v) {
        zn(v);
        set_flag(kFlagV, constant(false));
        set_flag(kFlagS, flags_[kFlagN]);
    }
    void arithmetic_flags(Ref v, bool carry_and_half) {
        zn(v);
        set_flag(kFlagV, Flag{FlagKind::Overflow, 0, v});
        set_flag(kFlagS, Flag{FlagKind::Less, 0, v});
        if (carry_and_half) {
            set_flag(kFlagC, Flag{FlagKind::Carry, 0, v});
            set_flag(kFlagH, Flag{FlagKind::Half, 0, v});
        }
    }

    // a +- b +- carry with every flag. An operation on constants is not folded away: its flags are recipes that name
    // it, and the emitter computes constants cheaply enough.
    Ref arithmetic(IrOp op, Ref a, Ref b, Flag carry, bool compare, bool chained_zero) {
        if (carry.kind == FlagKind::Const && carry.bit == 0) {
            carry = Flag{FlagKind::None};
        }
        const bool wide = node(a).wide;
        const Flag old_zero = flags_[kFlagZ];
        const Ref v = add(Node{.op = op, .wide = wide, .compare = compare, .a = a, .b = b, .carry = carry});
        arithmetic_flags(v, true);
        if (chained_zero) {
            chain_zero(old_zero, v);
        }
        return v;
    }
    // Z after CPC, SBC and SBCI: still set only if it was
    void chain_zero(Flag old_zero, Ref v) {
        switch (old_zero.kind) {
            case FlagKind::Const:
                if (old_zero.bit == 0) {
                    set_flag(kFlagZ, constant(false));
                }
                return;
            case FlagKind::Zero:
                if (node(old_zero.a).wide == node(v).wide) {
                    const Ref both = add(Node{.op = IrOp::Or, .wide = node(v).wide, .a = old_zero.a, .b = v});
                    set_flag(kFlagZ, Flag{FlagKind::Zero, 0, both});
                    return;
                }
                break;
            case FlagKind::None: case FlagKind::Memory: case FlagKind::Bit: case FlagKind::Sign: case FlagKind::Carry:
            case FlagKind::Half: case FlagKind::Overflow: case FlagKind::Less: case FlagKind::SignXorBit0:
                break;
        }
        // SREG in memory, or a mix of widths: make both halves of the question bytes that are 0 when Z holds
        const Ref was = add(Node{.op = IrOp::Xor, .a = flag_byte(old_zero), .b = c8(1)});
        const Ref now = node(v).wide ? add(Node{.op = IrOp::Or, .a = lo(v), .b = hi(v)}) : v;
        const Ref both = add(Node{.op = IrOp::Or, .a = was, .b = now});
        set_flag(kFlagZ, Flag{FlagKind::Zero, 0, both});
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
                Node n{.op = IrOp::ReadDevice, .imm = address, .cycles = before_ + insn_cycles()};
                return add(n);  // the caller gives it its exit, which needs the state after the instruction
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
        const Ref v = arithmetic(add_pair ? IrOp::Add : IrOp::Sub, *a, *b, Flag{FlagKind::None}, !writes, false);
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

    void insn(const Step& s) {
        const Insn& in = s.insn;
        const auto next_pc = uint16_t((s.pc + in.words) & kPcMask);
        const Flag no_carry{FlagKind::None};
        device_node_ = kNoRef;

        const auto binary = [&](IrOp op, Ref b, Flag carry, bool store_it, bool chained) {
            const Ref v = arithmetic(op, reg(in.rd), b, carry, !store_it, chained);
            if (store_it) {
                set_reg(in.rd, v);
            }
        };
        const auto logic = [&](IrOp op, Ref a, Ref b) {
            Ref v = kNoRef;
            const auto ka = value_of(a);
            const auto kb = value_of(b);
            if (op == IrOp::Xor && a == b) {
                v = c8(0);
            } else if (op != IrOp::Xor && a == b) {
                v = a;
            } else if (ka && kb) {
                v = c8(op == IrOp::And ? *ka & *kb : op == IrOp::Or ? *ka | *kb : *ka ^ *kb);
            } else {
                v = add(Node{.op = op, .a = a, .b = b});
            }
            logic_flags(v);
            set_reg(in.rd, v);
        };
        const auto multiply = [&](int signs, bool fractional) {
            const Ref p = add(Node{.op = IrOp::Mul, .wide = true, .a = reg(in.rd), .b = reg(in.rr), .imm = signs});
            const Ref v = fractional ? add(Node{.op = IrOp::Shl1, .wide = true, .a = p}) : p;
            set_reg_pair(0, v);
            set_flag(kFlagC, bit(p, 15));
            set_flag(kFlagZ, zero(v));
        };
        const auto load_to = [&](Ref v) {
            set_reg(in.rd, v);
            if (node(v).op == IrOp::ReadDevice && node(v).exit == 0xFFFF) {
                device_node_ = v;
            }
        };

        switch (in.op) {
            case Op::Nop: case Op::Break: case Op::Rjmp: case Op::Jmp: break;

            case Op::Movw: {
                const Ref l = reg(in.rr);
                const Ref h = reg(uint8_t(in.rr + 1));
                set_reg(in.rd, l);
                set_reg(uint8_t(in.rd + 1), h);
                break;
            }
            case Op::Mov: set_reg(in.rd, reg(in.rr)); break;
            case Op::Ldi: set_reg(in.rd, c8(in.k)); break;

            case Op::Add:
                if (!fuse(s)) {
                    binary(IrOp::Add, reg(in.rr), no_carry, true, false);
                }
                break;
            case Op::Adc: binary(IrOp::Add, reg(in.rr), flags_[kFlagC], true, false); break;
            case Op::Sub:
                if (!fuse(s)) {
                    binary(IrOp::Sub, reg(in.rr), no_carry, true, false);
                }
                break;
            case Op::Sbc: binary(IrOp::Sub, reg(in.rr), flags_[kFlagC], true, true); break;
            case Op::Subi:
                if (!fuse(s)) {
                    binary(IrOp::Sub, c8(in.k), no_carry, true, false);
                }
                break;
            case Op::Sbci: binary(IrOp::Sub, c8(in.k), flags_[kFlagC], true, true); break;
            case Op::Cp:
                if (!fuse(s)) {
                    binary(IrOp::Sub, reg(in.rr), no_carry, false, false);
                }
                break;
            case Op::Cpc: binary(IrOp::Sub, reg(in.rr), flags_[kFlagC], false, true); break;
            case Op::Cpi:
                if (!fuse(s)) {
                    binary(IrOp::Sub, c8(in.k), no_carry, false, false);
                }
                break;

            case Op::And: logic(IrOp::And, reg(in.rd), reg(in.rr)); break;
            case Op::Or: logic(IrOp::Or, reg(in.rd), reg(in.rr)); break;
            case Op::Eor: logic(IrOp::Xor, reg(in.rd), reg(in.rr)); break;
            case Op::Andi: logic(IrOp::And, reg(in.rd), c8(in.k)); break;
            case Op::Ori: logic(IrOp::Or, reg(in.rd), c8(in.k)); break;
            case Op::Com:
                logic(IrOp::Xor, reg(in.rd), c8(0xFF));
                set_flag(kFlagC, constant(true));
                break;
            case Op::Neg: set_reg(in.rd, arithmetic(IrOp::Sub, c8(0), reg(in.rd), no_carry, false, false)); break;
            case Op::Inc: case Op::Dec: {
                const Ref v =
                    add(Node{.op = in.op == Op::Inc ? IrOp::Add : IrOp::Sub, .a = reg(in.rd), .b = c8(1)});
                arithmetic_flags(v, false);
                set_reg(in.rd, v);
                break;
            }
            case Op::Adiw: case Op::Sbiw: {
                const Ref w = reg_pair(in.rd);
                const Ref k = c16(in.k);
                const Ref v = add(Node{.op = in.op == Op::Adiw ? IrOp::Add : IrOp::Sub, .wide = true, .a = w, .b = k});
                arithmetic_flags(v, false);
                set_flag(kFlagC, Flag{FlagKind::Carry, 0, v});
                set_reg_pair(in.rd, v);
                break;
            }
            case Op::Swap: set_reg(in.rd, add(Node{.op = IrOp::Swap, .a = reg(in.rd)})); break;
            case Op::Lsr: case Op::Asr: case Op::Ror: {
                const Ref a = reg(in.rd);
                Node n{.op = in.op == Op::Lsr ? IrOp::Shr1 : in.op == Op::Asr ? IrOp::Sar1 : IrOp::Ror, .a = a};
                if (in.op == Op::Ror) {
                    n.carry = flags_[kFlagC];
                }
                const Ref v = add(n);
                zn(v);
                const Flag out = bit(a, 0);
                // V = N ^ C, and S = N ^ V = C
                if (in.op == Op::Lsr) {
                    set_flag(kFlagN, constant(false));
                    set_flag(kFlagV, out);
                } else {
                    set_flag(kFlagV, Flag{FlagKind::SignXorBit0, 0, v, a});
                }
                set_flag(kFlagC, out);
                set_flag(kFlagS, out);
                set_reg(in.rd, v);
                break;
            }

            case Op::Mul: multiply(0, false); break;
            case Op::Muls: multiply(3, false); break;
            case Op::Mulsu: multiply(1, false); break;
            case Op::Fmul: multiply(0, true); break;
            case Op::Fmuls: multiply(3, true); break;
            case Op::Fmulsu: multiply(1, true); break;

            case Op::Bst: add(Node{.op = IrOp::SetT, .a = reg(in.rd), .imm = in.bit}); break;
            case Op::Bld: set_reg(in.rd, add(Node{.op = IrOp::Bld, .a = reg(in.rd), .imm = in.bit})); break;

            case Op::Ldd: load_to(load(reg_pair(in.rr), in.k)); break;
            case Op::LdX: load_to(load(reg_pair(in.rr), 0)); break;
            case Op::LdInc: {
                const Ref p = reg_pair(in.rr);
                const Ref v = load(p, 0);
                set_reg_pair(in.rr, plus(p, 1));
                load_to(v);
                break;
            }
            case Op::LdDec: {
                const Ref p = plus(reg_pair(in.rr), 0xFFFF);
                const Ref v = load(p, 0);
                set_reg_pair(in.rr, p);
                load_to(v);
                break;
            }
            case Op::Std: store(reg_pair(in.rr), in.k, reg(in.rd)); break;
            case Op::StX: store(reg_pair(in.rr), 0, reg(in.rd)); break;
            case Op::StInc: {
                const Ref p = reg_pair(in.rr);
                store(p, 0, reg(in.rd));
                set_reg_pair(in.rr, plus(p, 1));
                break;
            }
            case Op::StDec: {
                const Ref p = plus(reg_pair(in.rr), 0xFFFF);
                store(p, 0, reg(in.rd));
                set_reg_pair(in.rr, p);
                break;
            }
            case Op::In: case Op::Lds: load_to(load_fixed(in.k)); break;
            case Op::Out: case Op::Sts: store_fixed(in.k, reg(in.rd)); break;
            case Op::Push: {
                const Ref p = sp();
                store(p, 0, reg(in.rd));
                set_sp(plus(p, 0xFFFF));
                break;
            }
            case Op::Pop: {
                const Ref p = plus(sp(), 1);
                const Ref v = load(p, 0);
                set_sp(p);
                load_to(v);
                break;
            }
            case Op::Lpm: case Op::LpmInc: {
                const Ref z = reg_pair(kZ);
                const auto k = value_of(z);
                const Ref v = k ? c8(detail::flash_byte(core_, uint16_t(*k))) : add(Node{.op = IrOp::Lpm, .a = z});
                if (in.op == Op::LpmInc) {
                    set_reg_pair(kZ, plus(z, 1));
                }
                set_reg(in.rd, v);
                break;
            }

            case Op::Sbi: case Op::Cbi: {
                const bool on = in.op == Op::Sbi;
                if (core_.write_access[in.k] == Access::Plain) {
                    add(Node{.op = on ? IrOp::SetBits : IrOp::ClearBits, .imm = in.k, .aux = 1u << in.bit});
                } else if (core_.write_access[in.k] == Access::Device) {
                    device_node_ = add(Node{.op = IrOp::WriteBit, .expect = on, .imm = in.k, .aux = in.bit,
                                            .cycles = before_ + in.cycles});
                } else {
                    always_bail();
                }
                break;
            }
            case Op::Sbic: case Op::Sbis: {
                const Ref v = load_fixed(in.k);
                if (node(v).op == IrOp::ReadDevice) {
                    // the event, if there is one, falls between the read and the skip: let the engine end the trace
                    // only after the instruction, whose outcome is then known
                    device_skip(s, v);
                    break;
                }
                skip(s, bit(v, in.bit), in.op == Op::Sbis);
                break;
            }
            case Op::Sbrc: skip(s, bit(reg(in.rd), in.bit), false); break;
            case Op::Sbrs: skip(s, bit(reg(in.rd), in.bit), true); break;
            case Op::Cpse: {
                const Ref a = reg(in.rd);
                const Ref b = reg(in.rr);
                const Ref d = add(Node{.op = IrOp::Sub, .compare = true, .a = a, .b = b});
                skip(s, a == b ? constant(true) : Flag{FlagKind::Zero, 0, d}, true);
                break;
            }
            case Op::Brbs: branch(s, status_bit(in.bit), true); break;
            case Op::Brbc: branch(s, status_bit(in.bit), false); break;

            case Op::Rcall: case Op::Call: push_return(next_pc); break;
            case Op::Icall: {
                const Ref z = reg_pair(kZ);
                push_return(next_pc);
                end_dynamic(z);
                break;
            }
            case Op::Ijmp: end_dynamic(reg_pair(kZ)); break;
            case Op::Ret: {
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
                } else {
                    // the high byte is the lower one
                    const Ref h = add(Node{.op = IrOp::Load, .a = a.root, .imm = a.offset});
                    const Ref l = add(Node{.op = IrOp::Load, .a = a.root, .imm = a.offset + 1});
                    const Ref target = pair(l, h);
                    set_sp(plus(p, 2));
                    end_dynamic(target);
                }
                break;
            }

            case Op::Bset: case Op::Bclr: {
                const bool on = in.op == Op::Bset;
                if (in.bit < kFlags) {
                    set_flag(in.bit, constant(on));
                    break;
                }
                if (in.bit == 7 && on && irqs_possible_) {
                    Node n{.op = IrOp::CheckIrq};
                    n.exit = bail();
                    add(n);
                }
                add(Node{.op = on ? IrOp::SetBits : IrOp::ClearBits, .imm = kSreg, .aux = 1u << in.bit});
                break;
            }
            case Op::Wdr: add(Node{.op = IrOp::Wdr, .cycles = cycles_}); break;

            case Op::Illegal: case Op::Spm: case Op::Sleep: case Op::Reti:
                always_bail();  // (select_path leaves them out)
                break;
        }

        if (device_node_ != kNoRef) {
            finish_device(device_node_, next_pc);
        }
    }

    // SBIC/SBIS on a device's register: the read is made by the interpreter, which also sees to the skip. Rare enough.
    void device_skip(const Step&, Ref read) {
        if (size_t(read) + 1 != out_.nodes.size()) {
            throw std::logic_error("avr jit: a device read is not the last operation");
        }
        out_.nodes.pop_back();
        always_bail();
    }

    Flag status_bit(uint8_t b) const {
        return b < kFlags ? flags_[b] : Flag{FlagKind::Bit, b, kNoRef};  // T and I live in memory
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
