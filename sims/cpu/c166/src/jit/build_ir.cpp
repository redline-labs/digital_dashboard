#include "jit/ir.h"

#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>
#include <tuple>

namespace sim::c166::jit {

namespace {

using Kind = Place::Kind;

constexpr Flag constant(bool value) {
    return Flag{FlagKind::Const, uint8_t(value)};
}
Flag inverted(Flag f) {
    if (f.kind == FlagKind::Const) {
        return constant(f.bit == 0);
    }
    f.invert = !f.invert;
    return f;
}

constexpr uint32_t mask_of(unsigned size) {
    return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : ~0u;
}

class Builder {
   public:
    Builder(const Machine& machine, const Context& context, const Path& path)
        : machine_(machine), context_(context), path_(path),
          io_(int32_t(machine.core().io.data() - reinterpret_cast<const uint8_t*>(&machine.core()))) {
        now_.words.fill(kNoRef);
        entry_.fill(kNoRef);
        flags_in_memory();
    }

    Trace build() {
        out_.head = path_.steps.front().pc;
        out_.guest_insns = path_.steps.size();
        for (const Step& s : path_.steps) {
            pc_ = s.pc;
            before_ = cycles_;
            cycles_ += s.insn.cycles;
            start_ = now_;
            start_ext_ = ext_;
            start_ext_value_ = ext_value_;
            bail_ = kNoExit;
            const bool covered = ext_.left != 0;
            insn(s);
            if (covered && --ext_.left == 0) {
                ext_ = {};
                ext_value_ = kNoRef;
            }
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
    static constexpr uint16_t kNoExit = 0xFFFF;
    struct State {
        std::array<Ref, kWords> words{};
        std::array<Flag, kFlags> flags{};
    };

    // ---------------------------------------------------------------------------------- values
    Ref add(const Node& n) {
        if (out_.nodes.size() >= kNoRef) {
            throw std::length_error("c166 jit: a trace is too long");
        }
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
    Ref constant_value(uint32_t v, uint8_t size) {
        const auto [it, fresh] = constants_.try_emplace({v & mask_of(size), size}, kNoRef);
        if (fresh) {
            it->second = add(Node{.op = IrOp::Const, .size = size, .imm = int32_t(v & mask_of(size))});
        }
        return it->second;
    }
    Ref c16(uint32_t v) {
        return constant_value(v, 2);
    }
    // An operation on one value whose operand is known, or that undoes the one before it, needs no code.
    Ref unary(IrOp op, uint8_t size, Ref a, int32_t k = 0) {
        const Node n = node(a);
        if (const auto v = value_of(a)) {
            switch (op) {
                case IrOp::Byte0: case IrOp::Half0: return constant_value(*v, size);
                case IrOp::Byte1: return constant_value(*v >> 8, size);
                case IrOp::Half1: return constant_value(*v >> 16, size);
                case IrOp::SignExtend: return constant_value(uint32_t(int32_t(int8_t(*v))), size);
                case IrOp::Bit: return constant_value(*v >> k & 1, size);
                case IrOp::Shl: return constant_value(*v << k, size);
                case IrOp::Shr: return constant_value(*v >> k, size);
                case IrOp::Const: case IrOp::Word: case IrOp::Add: case IrOp::Sub: case IrOp::And: case IrOp::Or:
                case IrOp::Xor: case IrOp::Sar: case IrOp::Rol: case IrOp::Ror: case IrOp::WideShl:
                case IrOp::WideShr: case IrOp::WideSar: case IrOp::WithByte0:
                case IrOp::WithByte1: case IrOp::Pair: case IrOp::Mul: case IrOp::Divide: case IrOp::Leading:
                case IrOp::WithBit: case IrOp::FlagValue: case IrOp::PswValue: case IrOp::Load: case IrOp::LoadNear:
                case IrOp::LoadFar: case IrOp::ReadDevice: case IrOp::Store: case IrOp::StoreNear: case IrOp::StoreFar:
                case IrOp::WriteDevice: case IrOp::CheckStack: case IrOp::Guard: case IrOp::GuardSame:
                case IrOp::GuardMemory: case IrOp::End: case IrOp::EndDynamic:
                    break;
            }
        }
        if (op == IrOp::Byte0 && (n.op == IrOp::WithByte0 || n.op == IrOp::WithByte1)) {
            return n.op == IrOp::WithByte0 ? n.b : unary(op, size, n.a);
        }
        if (op == IrOp::Byte1 && (n.op == IrOp::WithByte0 || n.op == IrOp::WithByte1)) {
            return n.op == IrOp::WithByte1 ? n.b : unary(op, size, n.a);
        }
        if ((op == IrOp::Half0 || op == IrOp::Half1) && n.op == IrOp::Pair) {
            return op == IrOp::Half0 ? n.a : n.b;
        }
        const auto key = std::tuple{op, a, k};
        const auto [it, fresh] = unaries_.try_emplace(key, kNoRef);
        if (fresh) {
            it->second = add(Node{.op = op, .size = size, .a = a, .imm = k});
        }
        return it->second;
    }
    Ref with_byte(Ref word, bool high, Ref byte) {
        const auto w = value_of(word);
        const auto b = value_of(byte);
        if (w && b) {
            return c16(high ? (*w & 0xFF) | (*b << 8) : (*w & 0xFF00) | *b);
        }
        const Node n = node(word);
        const IrOp op = high ? IrOp::WithByte1 : IrOp::WithByte0;
        return add(Node{.op = op, .a = n.op == op ? n.a : word, .b = byte});
    }
    // A byte as a word: registers hold bytes zero-extended, but an operation's size is its first operand's.
    Ref widen(Ref byte) {
        if (const auto v = value_of(byte)) {
            return c16(*v);
        }
        return add(Node{.op = IrOp::Half0, .a = byte});
    }

    Ref word(size_t k) {
        if (now_.words[k] != kNoRef) {
            return now_.words[k];
        }
        if (entry_[k] == kNoRef) {
            entry_[k] = add(Node{.op = IrOp::Word, .imm = int32_t(k)});
        }
        return entry_[k];
    }
    void set_word(size_t k, Ref v) {
        // a word given back the value it came in with needs no store
        now_.words[k] = v == entry_[k] ? kNoRef : v;
    }

    // w as a root and a constant: w = root + k, modulo 2^16
    std::pair<Ref, uint32_t> split(Ref w) const {
        uint32_t k = 0;
        while (node(w).size == 2 && node(w).carry.kind == FlagKind::None) {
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
    // w + k, folded into one addition of a constant to a root
    Ref plus(Ref w, uint32_t k) {
        const auto [root, k0] = split(w);
        k = (k + k0) & 0xFFFF;
        if (k == 0) {
            return root;
        }
        if (const auto v = value_of(root)) {
            return c16(*v + k);
        }
        const Ref kr = c16(k);
        const auto [it, fresh] = sums_.try_emplace({root, k}, kNoRef);
        if (fresh) {
            it->second = add(Node{.op = IrOp::Add, .a = root, .b = kr});
        }
        return it->second;
    }

    // ---------------------------------------------------------------------------------- flags
    void flags_in_memory() {
        for (unsigned f = 0; f < kFlags; f++) {
            now_.flags[f] = Flag{FlagKind::Memory, uint8_t(f)};
        }
    }
    void set_flags(Flag n, Flag c, Flag v, Flag z, Flag e) {
        now_.flags = {n, c, v, z, e};
    }
    Flag zero(Ref v) const {
        const auto k = value_of(v);
        return k ? constant(*k == 0) : Flag{.kind = FlagKind::Zero, .a = v};
    }
    Flag sign(Ref v) const {
        const auto k = value_of(v);
        return k ? constant((*k >> (8 * node(v).size - 1) & 1) != 0) : Flag{.kind = FlagKind::Sign, .a = v};
    }
    Flag least(Ref v) const {
        const auto k = value_of(v);
        return k ? constant(*k == (node(v).size == 1 ? 0x80u : 0x8000u)) : Flag{.kind = FlagKind::Least, .a = v};
    }
    Flag bit(Ref v, unsigned b) const {
        const auto k = value_of(v);
        return k ? constant((*k >> b & 1) != 0) : Flag{.kind = FlagKind::Bit, .bit = uint8_t(b), .a = v};
    }
    Flag any(Ref v, uint32_t mask) const {
        const auto k = value_of(v);
        return mask == 0 ? constant(false)
               : k       ? constant((*k & mask) != 0)
                         : Flag{.kind = FlagKind::Any, .a = v, .mask = mask};
    }
    // what a MOV sets: C and V stay
    void move_flags(Ref v) {
        now_.flags[kFlagN] = sign(v);
        now_.flags[kFlagZ] = zero(v);
        now_.flags[kFlagE] = least(v);
    }
    Ref flag_value(Flag f) {
        if (f.kind == FlagKind::Const) {
            return c16(f.bit);
        }
        return add(Node{.op = IrOp::FlagValue, .carry = f});
    }

    // a +- b +- carry with every flag. An operation on constants is not folded away: its flags are recipes that name it.
    Ref arithmetic(IrOp op, Ref a, Ref b, bool with_carry, bool compare) {
        Flag carry{FlagKind::None};
        if (with_carry && !(now_.flags[kFlagC].kind == FlagKind::Const && now_.flags[kFlagC].bit == 0)) {
            carry = now_.flags[kFlagC];
        }
        const Flag old_zero = now_.flags[kFlagZ];
        const Ref v = add(Node{.op = op, .size = node(a).size, .compare = compare, .a = a, .b = b, .carry = carry});
        set_flags({.kind = FlagKind::Sign, .a = v}, {.kind = FlagKind::Carry, .a = v}, {.kind = FlagKind::Overflow, .a = v},
                  {.kind = FlagKind::Zero, .a = v}, least(b));
        if (with_carry) {
            now_.flags[kFlagZ] = chained_zero(old_zero, v);
        }
        return v;
    }
    // Z after ADDC and SUBC: still set only if it was
    Flag chained_zero(Flag old, Ref v) {
        if (old.kind == FlagKind::Const) {
            return old.bit != 0 ? Flag{.kind = FlagKind::Zero, .a = v} : constant(false);
        }
        if (old.kind == FlagKind::Zero && !old.invert && node(old.a).size == node(v).size) {
            return zero(add(Node{.op = IrOp::Or, .size = node(v).size, .a = old.a, .b = v}));
        }
        const Ref was_not = flag_value(inverted(old));
        const Ref wide = node(v).size == 2 ? v : widen(v);
        return zero(add(Node{.op = IrOp::Or, .a = was_not, .b = wide}));
    }

    // Whether a condition code holds, as one flag.
    Flag condition(uint8_t code) {
        const auto& f = now_.flags;
        const auto user = [](unsigned b) { return Flag{FlagKind::Memory, uint8_t(b)}; };
        switch (code) {
            case cc::kUc: return constant(true);
            case cc::kZ: return f[kFlagZ];
            case cc::kNz: return inverted(f[kFlagZ]);
            case cc::kV: return f[kFlagV];
            case cc::kNv: return inverted(f[kFlagV]);
            case cc::kN: return f[kFlagN];
            case cc::kNn: return inverted(f[kFlagN]);
            case cc::kC: return f[kFlagC];
            case cc::kNc: return inverted(f[kFlagC]);
            case cc::kNet: return inverted(either(f[kFlagZ], f[kFlagE]));
            case cc::kSlt: return less(cc::kSlt);
            case cc::kSge: return inverted(less(cc::kSlt));
            case cc::kSle: return less(cc::kSle);
            case cc::kSgt: return inverted(less(cc::kSle));
            case cc::kUle: return below_or_same();
            case cc::kUgt: return inverted(below_or_same());
            case cc::kNusr0: return inverted(user(6));
            case cc::kNusr1: return inverted(user(7));
            case cc::kUsr0: return user(6);
            case cc::kUsr1: return user(7);
            default: return constant(false);
        }
    }
    bool from_arithmetic(unsigned flag, FlagKind kind, Ref v) const {
        const Flag& f = now_.flags[flag];
        return f.kind == kind && f.a == v && !f.invert;
    }
    Flag either(Flag x, Flag y) {
        if (x.kind == FlagKind::Const) {
            return x.bit != 0 ? x : y;
        }
        if (y.kind == FlagKind::Const) {
            return y.bit != 0 ? y : x;
        }
        const Ref a = flag_value(x);
        const Ref b = flag_value(y);
        return inverted(zero(add(Node{.op = IrOp::Or, .a = a, .b = b})));
    }
    // N != V, or that or Z
    Flag less(uint8_t code) {
        const auto& f = now_.flags;
        const Ref v = f[kFlagV].a;
        const bool with_zero = code == cc::kSle;
        if (f[kFlagV].kind == FlagKind::Overflow && !f[kFlagV].invert && from_arithmetic(kFlagN, FlagKind::Sign, v) &&
            (!with_zero || from_arithmetic(kFlagZ, FlagKind::Zero, v))) {
            return Flag{.kind = FlagKind::Compare, .bit = code, .a = v};
        }
        Flag differ;
        if (f[kFlagV].kind == FlagKind::Const) {
            differ = f[kFlagV].bit != 0 ? inverted(f[kFlagN]) : f[kFlagN];
        } else if (from_arithmetic(kFlagV, FlagKind::Overflow, v) && from_arithmetic(kFlagN, FlagKind::Sign, v)) {
            differ = Flag{.kind = FlagKind::Compare, .bit = cc::kSlt, .a = v};
        } else {
            const Ref a = flag_value(f[kFlagN]);
            const Ref b = flag_value(f[kFlagV]);
            differ = inverted(zero(add(Node{.op = IrOp::Xor, .a = a, .b = b})));
        }
        return with_zero ? either(now_.flags[kFlagZ], differ) : differ;
    }
    Flag below_or_same() {
        const auto& f = now_.flags;
        const Ref v = f[kFlagC].a;
        if (f[kFlagC].kind == FlagKind::Carry && !f[kFlagC].invert && from_arithmetic(kFlagZ, FlagKind::Zero, v)) {
            return Flag{.kind = FlagKind::Compare, .bit = cc::kUle, .a = v};
        }
        return either(f[kFlagZ], f[kFlagC]);
    }

    // ---------------------------------------------------------------------------------- ways out
    uint16_t make_exit(ExitKind kind, uint32_t pc, uint32_t cycles, const State& state, const ExtState& ext, Ref ext_value) {
        out_.exits.push_back(Exit{.kind = kind, .pc = pc, .cycles = cycles, .words = state.words, .flags = state.flags,
                                  .ext = ext, .ext_value = ext_value});
        return uint16_t(out_.exits.size() - 1);
    }
    // After the current instruction, which is not inside a sequence.
    uint16_t exit(ExitKind kind, uint32_t pc, uint32_t cycles) {
        return make_exit(kind, pc, cycles, now_, {}, kNoRef);
    }
    // In front of the current instruction.
    uint16_t bail() {
        if (bail_ == kNoExit) {
            bail_ = make_exit(ExitKind::Bail, pc_, before_, start_, start_ext_, start_ext_value_);
        }
        return bail_;
    }
    // After it, wherever it stands.
    uint16_t event(uint32_t next) {
        ExtState ext = ext_;
        Ref value = ext_value_;
        if (ext.left != 0 && --ext.left == 0) {
            ext = {};
            value = kNoRef;
        }
        return make_exit(ExitKind::Event, next, cycles_, now_, ext, value);
    }

    // ---------------------------------------------------------------------------------- operands
    struct Target {
        Place place;
        Ref pointer = kNoRef;  // Dynamic: the 16-bit address is pointer + offset
        int32_t offset = 0;
    };
    // Resolves an operand, and steps the pointer it goes through down; up() steps it up afterwards.
    Target target(const Operand& o, bool byte, Use use) {
        Target t{.place = find_place(machine_, context_, o, ext_, byte, use, pc_)};
        if (t.place.kind != Kind::Dynamic) {
            return t;
        }
        switch (o.mode) {
            case Mode::Mem: t.pointer = c16(o.v); return t;
            case Mode::IndDec: set_word(o.r, plus(word(o.r), byte ? 0xFFFFu : 0xFFFEu)); break;
            case Mode::None: case Mode::Reg: case Mode::Imm: case Mode::Sfr: case Mode::BitWord: case Mode::Ind:
            case Mode::IndInc: case Mode::IndOff:
                break;
        }
        const auto [root, k] = split(word(o.r));
        t.pointer = root;
        t.offset = int16_t(uint16_t(k + (o.mode == Mode::IndOff ? o.v : 0u)));
        if (const auto fixed = value_of(root)) {
            t.pointer = c16(*fixed + uint32_t(t.offset));
            t.offset = 0;
        }
        return t;
    }
    void up(const Operand& o, bool byte) {
        if (o.mode == Mode::IndInc) {
            set_word(o.r, plus(word(o.r), byte ? 1u : 2u));
        }
    }

    Ref read(const Target& t, bool byte) {
        const Place& p = t.place;
        const uint8_t size = byte ? 1 : 2;
        switch (p.kind) {
            case Kind::Word: {
                Ref w = word(p.index);
                if (p.index == kWordMdl) {
                    set_word(kWordMdc, md_in_use(word(kWordMdc), false));
                }
                if (byte) {
                    w = unary(p.high ? IrOp::Byte1 : IrOp::Byte0, 1, w);
                }
                return w;
            }
            case Kind::Constant: return constant_value(byte && p.high ? p.value >> 8u : p.value, size);
            case Kind::Memory:
                return add(Node{.op = IrOp::Load, .size = size, .imm = p.offset + (p.high ? 1 : 0)});
            case Kind::Psw: {
                Node n{.op = IrOp::PswValue};
                n.exit = make_exit(ExitKind::Bail, pc_, before_, now_, {}, kNoRef);
                const Ref v = add(n);
                flags_in_memory();
                start_.flags = now_.flags;  // (they are the same ones)
                bail_ = kNoExit;
                return byte ? unary(p.high ? IrOp::Byte1 : IrOp::Byte0, 1, v) : v;
            }
            case Kind::Device:
                return device_ = add(Node{.op = IrOp::ReadDevice, .imm = int32_t(p.address), .cycles = cycles_});
            case Kind::Dynamic: {
                Node n{.op = IrOp::LoadNear, .size = size, .a = t.pointer, .imm = t.offset};
                far(n, IrOp::LoadFar);
                n.exit = bail();
                return add(n);
            }
            case Kind::Never: case Kind::Dpp: case Kind::Discard: break;
        }
        throw std::logic_error("c166 jit: an operand nobody reads");
    }
    Ref read(const Operand& o, bool byte) {
        const Target t = target(o, byte, Use::Read);
        const Ref v = read(t, byte);
        up(o, byte);
        return v;
    }
    void far(Node& n, IrOp op) {
        if (ext_.kind != ExtKind::None) {
            n.op = op;
            n.b = ext_.known ? c16(ext_.value) : ext_value_;
            n.aux = uint32_t(ext_.kind);
        }
    }

    // MDC's MDRIU: set while MDL and MDH hold something nobody has read
    Ref md_in_use(Ref mdc, bool on) {
        const Node n = node(mdc);
        const auto k = value_of(n.b);
        const bool set = n.op == IrOp::Or && k && *k == 0x10;
        const bool cleared = n.op == IrOp::And && k && *k == 0xFFEF;
        if (on ? set : cleared) {
            return mdc;
        }
        const Ref root = set || cleared ? n.a : mdc;
        return logic(on ? IrOp::Or : IrOp::And, root, c16(on ? 0x10 : 0xFFEF));
    }

    void write(const Target& t, bool byte, Ref v) {
        const Place& p = t.place;
        switch (p.kind) {
            case Kind::Word: {
                Ref w = v;
                if (byte && p.whole) {
                    w = with_byte(c16(0), p.high, v);
                } else if (byte) {
                    w = with_byte(word(p.index), p.high, v);
                }
                if (p.whole) {
                    if (p.index == kWordSp) {
                        w = logic(IrOp::And, w, c16(0xFFFE));
                    } else if (p.index == kWordMdc) {
                        w = logic(IrOp::And, w, c16(0x00FF));
                    } else if (p.index == kWordMdl || p.index == kWordMdh) {
                        set_word(kWordMdc, md_in_use(word(kWordMdc), true));
                    }
                }
                set_word(p.index, w);
                return;
            }
            case Kind::Memory:
                if (byte && p.whole) {
                    const Ref w = with_byte(c16(0), p.high, v);
                    add(Node{.op = IrOp::Store, .c = w, .imm = p.offset});
                } else {
                    add(Node{.op = IrOp::Store, .size = node_size(byte), .c = v, .imm = p.offset + (p.high ? 1 : 0)});
                }
                return;
            case Kind::Device:
                device_ = add(Node{.op = IrOp::WriteDevice, .size = node_size(byte), .c = v,
                                   .imm = int32_t(p.address + (p.high ? 1u : 0u)), .cycles = cycles_});
                return;
            case Kind::Dpp: {
                const Ref now = logic(IrOp::And, v, c16(0x3FF));
                same(now, p.value);
                return;
            }
            case Kind::Discard: return;
            case Kind::Dynamic: {
                Node n{.op = IrOp::StoreNear, .size = node_size(byte), .a = t.pointer, .c = v, .imm = t.offset};
                far(n, IrOp::StoreFar);
                n.exit = bail();
                add(n);
                return;
            }
            case Kind::Never: case Kind::Constant: case Kind::Psw: break;
        }
        throw std::logic_error("c166 jit: an operand nobody writes");
    }
    static uint8_t node_size(bool byte) {
        return byte ? 1 : 2;
    }
    // Resolved after the value is made: a pointer steps down first, and up after the store.
    void write(const Operand& o, bool byte, Ref v) {
        const Target t = target(o, byte, Use::Write);
        write(t, byte, v);
        up(o, byte);
    }
    void same(Ref v, uint32_t expected) {
        if (const auto k = value_of(v); k && *k == expected) {
            return;
        }
        Node n{.op = IrOp::GuardSame, .a = v, .aux = expected};
        n.exit = bail();
        add(n);
    }

    Ref logic(IrOp op, Ref a, Ref b) {
        const auto ka = value_of(a);
        const auto kb = value_of(b);
        const uint8_t size = node(a).size;
        if (ka && kb) {
            return constant_value(op == IrOp::And ? *ka & *kb : op == IrOp::Or ? *ka | *kb : *ka ^ *kb, size);
        }
        if (a == b) {
            return op == IrOp::Xor ? constant_value(0, size) : a;
        }
        return add(Node{.op = op, .size = size, .a = a, .b = b});
    }

    // ---------------------------------------------------------------------------------- the stack
    // Both ends of a push or pop inside the stack's bounds: checked once for everything done from one root.
    void check_stack(Ref root, int32_t low, int32_t high) {
        if (const auto it = checks_.find(root); it != checks_.end()) {
            Node& check = out_.nodes[it->second];
            check.imm = std::min(check.imm, low);
            check.aux = uint32_t(std::max(int32_t(check.aux), high));
            return;
        }
        Node n{.op = IrOp::CheckStack, .a = root, .imm = low, .aux = uint32_t(high)};
        n.exit = bail();
        checks_[root] = add(n);
    }
    // 2 or 4 bytes below the stack pointer, and it goes there
    void push(Ref v) {
        const uint8_t size = node(v).size;
        const Ref sp = word(kWordSp);
        const auto [root, k0] = split(sp);
        const int32_t k = int16_t(uint16_t(k0));
        check_stack(root, k - size, k);
        add(Node{.op = IrOp::Store, .size = size, .a = root, .c = v, .imm = io_ + k - size});
        set_word(kWordSp, plus(sp, 0x10000u - size));
    }
    struct Popped {
        Ref root;
        int32_t offset;
    };
    Popped pop(int32_t size) {
        const Ref sp = word(kWordSp);
        const auto [root, k0] = split(sp);
        const int32_t k = int16_t(uint16_t(k0));
        check_stack(root, k, k + size);
        set_word(kWordSp, plus(sp, uint32_t(size)));
        return {root, io_ + k};
    }

    // ---------------------------------------------------------------------------------- instructions
    // Leaves unless the flag says the program goes where the path does.
    void guard(Flag f, bool value_if_followed, uint32_t other_pc) {
        if (f.kind == FlagKind::Const && (f.bit != 0) == value_if_followed) {
            return;
        }
        if (f.invert) {
            f.invert = false;
            value_if_followed = !value_if_followed;
        }
        Node g{.op = IrOp::Guard, .expect = value_if_followed, .carry = f};
        g.exit = exit(ExitKind::Link, other_pc, cycles_);
        add(g);
    }
    void branch(const Step& s, Flag taken_if) {
        if (s.flow == Flow::Next) {
            return;
        }
        const bool taken = s.flow == Flow::Taken;
        const uint32_t to = (s.pc & 0xFF'0000) | s.insn.target;
        guard(taken_if, taken, taken ? next_pc(s.pc, s.insn) : to);
    }
    void end_dynamic(Ref target, uint32_t segment, uint32_t mask) {
        Node n{.op = IrOp::EndDynamic, .a = target, .imm = int32_t(segment), .aux = mask};
        n.exit = exit(ExitKind::Dynamic, 0, cycles_);
        add(n);
    }

    void insn(const Step& s) {
        const Insn& in = s.insn;
        const uint32_t next = next_pc(s.pc, in);
        const uint32_t segment = s.pc & 0xFF'0000;
        const Flag off = constant(false);
        device_ = kNoRef;

        // `a` before `b`, and `b` stepped up before the result is stored
        const auto two = [&](auto&& make, bool store) {
            const Target ta = target(in.a, in.byte, Use::Read);
            const Ref a = read(ta, in.byte);
            const Ref b = read(in.b, in.byte);
            const Ref v = make(a, b);
            if (store) {
                write(target(in.a, in.byte, Use::Write), in.byte, v);
            }
        };
        const auto arithmetic_op = [&](IrOp op, bool with_carry, bool store) {
            two([&](Ref a, Ref b) { return arithmetic(op, a, b, with_carry, !store); }, store);
        };
        const auto logic_op = [&](IrOp op) {
            two([&](Ref a, Ref b) {
                const Ref v = logic(op, a, b);
                set_flags(sign(v), off, off, zero(v), least(b));
                return v;
            }, true);
        };
        const auto shift = [&](IrOp op) {
            const Ref a = word(in.a.r);
            const unsigned count = in.b.v & 15u;
            const Ref v = count == 0 ? a : unary(op, 2, a, int32_t(count));
            const bool left = op == IrOp::Shl || op == IrOp::Rol;
            const Flag carry = count == 0 ? off : bit(a, left ? 16 - count : count - 1);
            const Flag lost = left || count == 0 ? off : any(a, (1u << (count - 1)) - 1);
            set_flags(sign(v), carry, lost, zero(v), off);
            set_word(in.a.r, v);
        };
        // By a register's count. The bits shifted out stay in the other half, where the flags find them, and a count of
        // zero leaves that half empty: C and V come out clear without asking.
        const auto shift_by_register = [&](IrOp op) {
            const Ref a = word(in.a.r);
            const bool left = op == IrOp::WideShl;
            const Ref wide = left ? unary(IrOp::Half0, 4, a) : add(Node{.op = IrOp::Pair, .size = 4, .a = c16(0), .b = a});
            const Ref shifted = add(Node{.op = op, .size = 4, .a = wide, .b = word(in.b.r)});
            const Ref v = unary(left ? IrOp::Half0 : IrOp::Half1, 2, shifted);
            set_flags(sign(v), bit(shifted, left ? 16 : 15), left ? off : any(shifted, 0x7FFF), zero(v), off);
            set_word(in.a.r, v);
        };
        const auto single_bit = [&](Flag b) { set_flags(b, off, off, inverted(b), off); };
        const auto with_bit = [&](Ref w, unsigned b, bool on) {
            return logic(on ? IrOp::Or : IrOp::And, w, c16(on ? 1u << b : ~(1u << b)));
        };

        switch (in.op) {
            case Op::Nop: case Op::Jmps: break;

            case Op::Add: arithmetic_op(IrOp::Add, false, true); break;
            case Op::Addc: arithmetic_op(IrOp::Add, true, true); break;
            case Op::Sub: arithmetic_op(IrOp::Sub, false, true); break;
            case Op::Subc: arithmetic_op(IrOp::Sub, true, true); break;
            case Op::Cmp: arithmetic_op(IrOp::Sub, false, false); break;
            case Op::Xor: logic_op(IrOp::Xor); break;
            case Op::And: logic_op(IrOp::And); break;
            case Op::Or: logic_op(IrOp::Or); break;

            case Op::Mov: {
                const Ref v = read(in.b, in.byte);
                move_flags(v);
                write(in.a, in.byte, v);
                break;
            }
            case Op::MovBz: {
                const Ref b = read(in.b, true);
                now_.flags[kFlagN] = off;
                now_.flags[kFlagZ] = zero(b);
                now_.flags[kFlagE] = off;
                write(in.a, false, widen(b));
                break;
            }
            case Op::MovBs: {
                const Ref b = read(in.b, true);
                const Ref v = unary(IrOp::SignExtend, 2, b);
                now_.flags[kFlagN] = sign(b);
                now_.flags[kFlagZ] = zero(b);
                now_.flags[kFlagE] = off;
                write(in.a, false, v);
                break;
            }
            case Op::Neg: {
                const Ref a = read(in.a, in.byte);
                write(in.a, in.byte, arithmetic(IrOp::Sub, constant_value(0, node_size(in.byte)), a, false, false));
                break;
            }
            case Op::Cpl: {
                const Ref a = read(in.a, in.byte);
                const Ref v = logic(IrOp::Xor, a, constant_value(0xFFFF, node_size(in.byte)));
                set_flags(sign(v), off, off, zero(v), least(a));
                write(in.a, in.byte, v);
                break;
            }
            case Op::CmpAdd: {
                const Ref a = word(in.a.r);
                const Ref b = read(in.b, false);
                arithmetic(IrOp::Sub, a, b, false, true);
                set_word(in.a.r, plus(a, uint16_t(int8_t(in.aux))));
                break;
            }
            case Op::Shl: in.b.mode == Mode::Imm ? shift(IrOp::Shl) : shift_by_register(IrOp::WideShl); break;
            case Op::Shr: in.b.mode == Mode::Imm ? shift(IrOp::Shr) : shift_by_register(IrOp::WideShr); break;
            case Op::Rol: shift(IrOp::Rol); break;
            case Op::Ror: shift(IrOp::Ror); break;
            case Op::Ashr: in.b.mode == Mode::Imm ? shift(IrOp::Sar) : shift_by_register(IrOp::WideSar); break;

            case Op::Mul: case Op::Mulu: {
                const bool is_signed = in.op == Op::Mul;
                const Ref a = word(in.a.r);
                const Ref b = word(in.b.r);
                const Ref p = add(Node{.op = IrOp::Mul, .size = 4, .a = a, .b = b, .imm = is_signed ? 1 : 0});
                set_word(kWordMdl, unary(IrOp::Half0, 2, p));
                set_word(kWordMdh, unary(IrOp::Half1, 2, p));
                set_word(kWordMdc, md_in_use(word(kWordMdc), true));
                set_flags(sign(p), off, is_signed ? Flag{.kind = FlagKind::Wide, .a = p} : any(p, 0xFFFF'0000), zero(p), off);
                break;
            }
            case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: {
                const bool is_long = in.op == Op::Divl || in.op == Op::Divlu;
                const Ref low = word(kWordMdl);
                Node n{.op = IrOp::Divide, .size = 4, .a = is_long ? pair(low, word(kWordMdh)) : low, .b = word(in.a.r),
                       .imm = in.op == Op::Div || in.op == Op::Divl ? 1 : 0};
                n.exit = bail();
                const Ref v = add(n);
                const Ref quotient = unary(IrOp::Half0, 2, v);
                set_word(kWordMdl, quotient);
                set_word(kWordMdh, unary(IrOp::Half1, 2, v));
                set_word(kWordMdc, md_in_use(word(kWordMdc), true));
                set_flags(sign(quotient), off, off, zero(quotient), off);
                break;
            }
            case Op::Prior: {
                const Ref a = word(in.b.r);
                const Ref v = add(Node{.op = IrOp::Leading, .a = a});
                set_flags(off, off, off, zero(a), off);
                set_word(in.a.r, v);
                break;
            }

            case Op::Bclr: case Op::Bset: {
                const Ref w = read(in.a, false);
                const unsigned b = in.aux & 15u;
                single_bit(bit(w, b));
                write(in.a, false, with_bit(w, b, in.op == Op::Bset));
                break;
            }
            case Op::Bmov: case Op::Bmovn: {
                const Ref from = unary(IrOp::Bit, 2, read(in.b, false), in.aux >> 4);
                const Ref w = read(in.a, false);
                single_bit(bit(from, 0));
                const Ref v = in.op == Op::Bmov ? from : logic(IrOp::Xor, from, c16(1));
                write(in.a, false, insert_bit(w, in.aux & 15, v));
                break;
            }
            case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp: {
                const Ref from = unary(IrOp::Bit, 2, read(in.b, false), in.aux >> 4);
                const Ref w = read(in.a, false);
                const Ref to = unary(IrOp::Bit, 2, w, in.aux & 15);
                const Ref both = logic(IrOp::And, from, to);
                const Ref one = logic(IrOp::Or, from, to);
                const Ref differ = logic(IrOp::Xor, from, to);
                set_flags(bit(differ, 0), bit(both, 0), bit(one, 0), inverted(bit(one, 0)), off);
                if (in.op != Op::Bcmp) {
                    write(in.a, false,
                          insert_bit(w, in.aux & 15, in.op == Op::Band ? both : in.op == Op::Bor ? one : differ));
                }
                break;
            }
            case Op::Bfld: {
                const Ref w = read(in.a, false);
                const Ref v = logic(IrOp::Or, logic(IrOp::And, w, c16(~uint32_t(in.b.v))), c16(in.target));
                set_flags(sign(v), off, off, zero(v), off);
                write(in.a, false, v);
                break;
            }

            case Op::Jmpr: case Op::Jmpa: branch(s, condition(in.cc)); break;
            case Op::Jb: case Op::Jnb: {
                const Flag b = bit(read(in.a, false), in.aux);
                branch(s, in.op == Op::Jb ? b : inverted(b));
                break;
            }
            case Op::Jbc: case Op::Jnbs: {
                // the bit is toggled if the branch is taken
                const Ref w = read(in.a, false);
                const bool taken = s.flow == Flow::Taken;
                const bool was_set = (in.op == Op::Jbc) == taken;
                const Flag b = bit(w, in.aux);
                if (b.kind != FlagKind::Const || (b.bit != 0) != was_set) {
                    Node g{.op = IrOp::Guard, .expect = was_set, .carry = b};  // (a bit() is never inverted)
                    const Target to = target(in.a, false, Use::Write);
                    if (taken || to.place.kind == Kind::Word) {
                        const State here = now_;
                        single_bit(constant(!was_set));
                        if (!taken) {
                            write(to, false, with_bit(w, in.aux, was_set));
                        }
                        g.exit = exit(ExitKind::Link, taken ? next : segment | in.target, cycles_);
                        now_ = here;
                    } else {
                        g.exit = bail();  // the toggled bit would be stored on the path too
                    }
                    add(g);
                }
                single_bit(constant(was_set));
                if (taken) {
                    write(in.a, false, with_bit(w, in.aux, !was_set));
                }
                break;
            }

            case Op::Calla: {
                Flag called = condition(in.cc);
                if (s.flow != Flow::NotTaken) {
                    branch(s, called);
                    push(c16(next));
                } else if (called.kind != FlagKind::Const || called.bit != 0) {
                    // a call the path does not make pushes too: it is left to the interpreter
                    const bool expect = called.invert;
                    called.invert = false;
                    Node g{.op = IrOp::Guard, .expect = expect, .carry = called};
                    g.exit = bail();
                    add(g);
                }
                break;
            }
            case Op::Callr: push(c16(next)); break;
            case Op::Calls: push(constant_value(next, 4)); break;
            case Op::Calli: {
                const Ref to = word(in.b.r);
                push(c16(next));
                end_dynamic(to, segment, 0xFFFF);
                break;
            }
            case Op::Jmpi: end_dynamic(word(in.b.r), segment, 0xFFFF); break;
            case Op::Ret: case Op::Rets: {
                const uint8_t size = in.op == Op::Ret ? 2 : 4;
                const Popped p = pop(size);
                if (s.flow == Flow::Return) {
                    Node g{.op = IrOp::GuardMemory, .size = size, .a = p.root, .imm = p.offset,
                           .aux = s.return_to & mask_of(size)};
                    g.exit = bail();
                    add(g);
                } else {
                    const Ref to = add(Node{.op = IrOp::Load, .size = size, .a = p.root, .imm = p.offset});
                    end_dynamic(to, size == 2 ? segment : 0, size == 2 ? 0xFFFE : 0xFF'FFFE);
                }
                break;
            }

            case Op::Push: {
                const Ref v = read(in.a, false);
                move_flags(v);
                push(v);
                break;
            }
            case Op::Pop: {
                const Popped p = pop(2);
                const Ref v = add(Node{.op = IrOp::Load, .a = p.root, .imm = p.offset});
                move_flags(v);
                write(in.a, false, v);
                break;
            }
            case Op::Scxt: {
                const Ref old = read(in.a, false);
                const Ref v = read(in.b, false);
                const Target to = target(in.a, false, Use::Write);
                // Nothing may be stored ahead of a bail: the interpreter reads the operands again.
                const bool guarded = to.place.kind == Kind::Dpp;
                if (guarded) {
                    write(to, false, v);
                }
                push(old);
                if (!guarded) {
                    write(to, false, v);
                }
                break;
            }
            case Op::Ext:
                ext_ = {.left = in.aux, .regs = in.ext_regs, .kind = in.ext, .known = in.b.mode != Mode::Reg,
                        .value = in.b.v};
                if (!ext_.known) {
                    ext_value_ = word(in.b.r);
                }
                break;

            case Op::Illegal: case Op::Mac: case Op::Pcall: case Op::Trap: case Op::Retp: case Op::Reti: case Op::Idle:
            case Op::Pwrdn: case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt: case Op::Einit: case Op::Sbrk:
                throw std::logic_error("c166 jit: an instruction only the interpreter runs");
        }

        if (device_ != kNoRef) {
            if (size_t(device_) + 1 != out_.nodes.size()) {
                throw std::logic_error("c166 jit: a device access is not the last operation");
            }
            const uint16_t e = event(next);
            out_.nodes[device_].exit = e;
        }
    }
    Ref pair(Ref low, Ref high) {
        const auto l = value_of(low);
        const auto h = value_of(high);
        if (l && h) {
            return constant_value(*l | (*h << 16), 4);
        }
        const Node nl = node(low);
        const Node nh = node(high);
        if (nl.op == IrOp::Half0 && nh.op == IrOp::Half1 && nl.a == nh.a && node(nl.a).size == 4) {
            return nl.a;
        }
        return add(Node{.op = IrOp::Pair, .size = 4, .a = low, .b = high});
    }
    Ref insert_bit(Ref w, unsigned b, Ref v) {
        if (const auto k = value_of(v)) {
            return logic(*k ? IrOp::Or : IrOp::And, w, c16(*k ? 1u << b : ~(1u << b)));
        }
        return add(Node{.op = IrOp::WithBit, .a = w, .b = v, .imm = int32_t(b)});
    }

    const Machine& machine_;
    const Context& context_;
    const Path& path_;
    const int32_t io_;
    Trace out_;
    uint32_t pc_ = 0;
    uint32_t before_ = 0;  // the cycles up to the current instruction
    uint32_t cycles_ = 0;  // and after it

    State now_;
    State start_;  // before the current instruction
    ExtState ext_;
    Ref ext_value_ = kNoRef;
    ExtState start_ext_;
    Ref start_ext_value_ = kNoRef;
    std::array<Ref, kWords> entry_{};
    Ref device_ = kNoRef;
    uint16_t bail_ = kNoExit;

    std::map<std::pair<uint32_t, uint8_t>, Ref> constants_;
    std::map<std::tuple<IrOp, Ref, int32_t>, Ref> unaries_;
    std::map<std::pair<Ref, uint32_t>, Ref> sums_;
    std::map<Ref, Ref> checks_;  // by root of the stack pointer
};

}  // namespace

Trace build_ir(const Machine& machine, const Context& context, const Path& path) {
    return Builder(machine, context, path).build();
}

}  // namespace sim::c166::jit
