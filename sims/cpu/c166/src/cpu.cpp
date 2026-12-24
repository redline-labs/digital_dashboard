#include "c166/cpu.h"

#include <bit>

#include "c166/machine.h"
#include "common/model_gap.h"

namespace sim::c166 {

namespace {

sim::model_gap::Once<1> mac_gap;
sim::model_gap::Once<1> power_down_gap;

// The flags of a result, for a source operand `source` (E: the lowest negative number, the end of a table).
template <bool Byte>
constexpr uint16_t zne(uint16_t result, uint16_t source) {
    constexpr uint16_t kSign = Byte ? 0x80 : 0x8000;
    return uint16_t((result == 0 ? psw::kZ : 0) | ((result & kSign) ? psw::kN : 0) | (source == kSign ? psw::kE : 0));
}

void set_flags(CpuState& s, uint16_t flags) {
    s.psw = uint16_t((s.psw & ~psw::kFlags) | flags);
}

enum class Alu : uint8_t { Add, Addc, Sub, Subc, Xor, And, Or };
enum class Shift : uint8_t { Shl, Shr, Rol, Ror, Ashr };

template <bool Byte>
uint16_t alu(CpuState& s, Alu op, uint16_t a, uint16_t b) {
    constexpr unsigned kTop = Byte ? 0x100 : 0x10000;
    constexpr unsigned kSign = kTop >> 1;
    const unsigned carry = (s.psw & psw::kC) ? 1 : 0;
    const bool was_zero = (s.psw & psw::kZ) != 0;
    const auto add = [&](unsigned c) {
        const unsigned sum = unsigned(a) + b + c;
        const auto r = uint16_t(sum & (kTop - 1));
        const bool v = ((a ^ r) & (b ^ r) & kSign) != 0;
        return std::pair{r, uint16_t(zne<Byte>(r, b) | (sum >= kTop ? psw::kC : 0) | (v ? psw::kV : 0))};
    };
    const auto subtract = [&](unsigned c) {
        const unsigned difference = unsigned(a) - b - c;
        const auto r = uint16_t(difference & (kTop - 1));
        const bool v = ((a ^ b) & (a ^ r) & kSign) != 0;
        return std::pair{r, uint16_t(zne<Byte>(r, b) | (difference >= kTop ? psw::kC : 0) | (v ? psw::kV : 0))};
    };
    std::pair<uint16_t, uint16_t> out;
    switch (op) {
        case Alu::Add: out = add(0); break;
        case Alu::Addc: out = add(carry); break;
        case Alu::Sub: out = subtract(0); break;
        case Alu::Subc: out = subtract(carry); break;
        case Alu::Xor: out.first = a ^ b; out.second = zne<Byte>(out.first, b); break;
        case Alu::And: out.first = a & b; out.second = zne<Byte>(out.first, b); break;
        case Alu::Or: out.first = a | b; out.second = zne<Byte>(out.first, b); break;
    }
    if ((op == Alu::Addc || op == Alu::Subc) && !was_zero) {
        out.second = uint16_t(out.second & ~psw::kZ);  // Z tells whether all of a long result is zero
    }
    set_flags(s, out.second);
    return out.first;
}

uint16_t shift(CpuState& s, Shift op, uint16_t a, unsigned count) {
    uint16_t r = a;
    bool carry = false;
    bool sticky = false;  // a one was shifted through the carry and lost
    if (count != 0) {
        switch (op) {
            case Shift::Shl: r = uint16_t(a << count); carry = ((a >> (16 - count)) & 1) != 0; break;
            case Shift::Rol: r = std::rotl(a, int(count)); carry = (r & 1) != 0; break;
            case Shift::Shr: r = uint16_t(a >> count); break;
            case Shift::Ashr: r = uint16_t(int16_t(a) >> count); break;
            case Shift::Ror: r = std::rotr(a, int(count)); break;
        }
        if (op != Shift::Shl && op != Shift::Rol) {
            carry = ((a >> (count - 1)) & 1) != 0;
            sticky = (a & ((1u << (count - 1)) - 1)) != 0;
        }
    }
    set_flags(s, uint16_t((r == 0 ? psw::kZ : 0) | ((r & 0x8000) ? psw::kN : 0) | (carry ? psw::kC : 0) |
                          (sticky ? psw::kV : 0)));
    return r;
}

void multiply(CpuState& s, bool is_signed, uint16_t a, uint16_t b) {
    const uint32_t p = is_signed ? uint32_t(int32_t(int16_t(a)) * int16_t(b)) : uint32_t(a) * b;
    s.mdl = uint16_t(p);
    s.mdh = uint16_t(p >> 16);
    s.mdc |= 0x10;
    const bool wide = is_signed ? int32_t(p) != int16_t(p) : p > 0xFFFF;
    set_flags(s, uint16_t((p == 0 ? psw::kZ : 0) | ((p >> 31) ? psw::kN : 0) | (wide ? psw::kV : 0)));
}

// The result of a division that overflows is not defined; here MD is left as it was.
void divide(CpuState& s, Op op, uint16_t divisor) {
    const uint32_t md = (uint32_t(s.mdh) << 16) | s.mdl;
    const bool is_signed = op == Op::Div || op == Op::Divl;
    const bool is_long = op == Op::Divl || op == Op::Divlu;
    int64_t dividend;
    int64_t by;
    if (is_signed) {
        dividend = is_long ? int64_t(int32_t(md)) : int64_t(int16_t(s.mdl));
        by = int16_t(divisor);
    } else {
        dividend = is_long ? int64_t(md) : int64_t(s.mdl);
        by = divisor;
    }
    s.mdc |= 0x10;
    const int64_t quotient = by == 0 ? 0 : dividend / by;
    if (by == 0 || quotient > (is_signed ? 0x7FFF : 0xFFFF) || quotient < -0x8000) {
        set_flags(s, psw::kV);
        return;
    }
    s.mdl = uint16_t(quotient);
    s.mdh = uint16_t(dividend % by);
    set_flags(s, uint16_t((s.mdl == 0 ? psw::kZ : 0) | ((s.mdl & 0x8000) ? psw::kN : 0)));
}

struct Exec {
    Core& c;
    Machine& m;
    CpuState& s;
    const Insn& in;

    uint32_t near_address(uint16_t a) const {
        switch (s.ext) {
            case ExtKind::None: break;
            case ExtKind::Page: return (uint32_t(s.ext_value & 0x3FF) << 14) | (a & 0x3FFF);
            case ExtKind::Segment: return (uint32_t(s.ext_value & 0xFF) << 16) | a;
        }
        return (uint32_t(s.dpp[a >> 14] & 0x3FF) << 14) | (a & 0x3FFF);
    }

    uint8_t byte_register(unsigned r) const {
        return uint8_t(s.r[r >> 1] >> (8 * (r & 1)));
    }
    void set_byte_register(unsigned r, uint8_t v) const {
        uint16_t& w = s.r[r >> 1];
        w = (r & 1) ? uint16_t((w & 0x00FF) | (v << 8)) : uint16_t((w & 0xFF00) | v);
    }

    template <bool Byte>
    uint16_t load_at(uint32_t address) const {
        return Byte ? m.read8(address) : m.read16(address);
    }
    template <bool Byte>
    void store_at(uint32_t address, uint16_t v) const {
        if (Byte) {
            m.write8(address, uint8_t(v));
        } else {
            m.write16(address, v);
        }
    }

    template <bool Byte>
    uint16_t load(const Operand& o) const {
        constexpr uint16_t kStep = Byte ? 1 : 2;
        switch (o.mode) {
            case Mode::None: return 0;
            case Mode::Reg: return Byte ? byte_register(o.r) : s.r[o.r];
            case Mode::Imm: return o.v;
            case Mode::Mem: return load_at<Byte>(near_address(o.v));
            case Mode::Sfr: return load_at<Byte>(sfr_address(o.v, s.ext_regs));
            case Mode::BitWord: return m.read16(bit_word_address(o.v, s.ext_regs));
            case Mode::Ind: return load_at<Byte>(near_address(s.r[o.r]));
            case Mode::IndInc: {
                const uint16_t a = s.r[o.r];
                const uint16_t v = load_at<Byte>(near_address(a));
                s.r[o.r] = uint16_t(a + kStep);
                return v;
            }
            case Mode::IndDec:
                s.r[o.r] = uint16_t(s.r[o.r] - kStep);
                return load_at<Byte>(near_address(s.r[o.r]));
            case Mode::IndOff: return load_at<Byte>(near_address(uint16_t(s.r[o.r] + o.v)));
        }
        return 0;
    }
    template <bool Byte>
    void store(const Operand& o, uint16_t v) const {
        constexpr uint16_t kStep = Byte ? 1 : 2;
        switch (o.mode) {
            case Mode::None: case Mode::Imm: return;
            case Mode::Reg:
                if (Byte) {
                    set_byte_register(o.r, uint8_t(v));
                } else {
                    s.r[o.r] = v;
                }
                return;
            case Mode::Mem: store_at<Byte>(near_address(o.v), v); return;
            case Mode::Sfr: store_at<Byte>(sfr_address(o.v, s.ext_regs), v); return;
            case Mode::BitWord: m.write16(bit_word_address(o.v, s.ext_regs), v); return;
            case Mode::Ind: store_at<Byte>(near_address(s.r[o.r]), v); return;
            case Mode::IndInc: {
                const uint16_t a = s.r[o.r];
                store_at<Byte>(near_address(a), v);
                s.r[o.r] = uint16_t(a + kStep);
                return;
            }
            case Mode::IndDec:
                s.r[o.r] = uint16_t(s.r[o.r] - kStep);
                store_at<Byte>(near_address(s.r[o.r]), v);
                return;
            case Mode::IndOff: store_at<Byte>(near_address(uint16_t(s.r[o.r] + o.v)), v); return;
        }
    }

    void go(uint16_t offset) const {
        s.pc = (s.pc & 0xFF'0000) | offset;
    }
    void single_bit(bool b) const {
        set_flags(s, uint16_t(b ? psw::kN : psw::kZ));
    }

    template <bool Byte>
    void arithmetic(Alu op) const {
        const uint16_t a = load<Byte>(in.a);
        const uint16_t b = load<Byte>(in.b);
        const uint16_t r = alu<Byte>(s, op, a, b);
        if (in.op != Op::Cmp) {
            store<Byte>(in.a, r);
        }
    }
    void arithmetic(Alu op) const {
        in.byte ? arithmetic<true>(op) : arithmetic<false>(op);
    }
    void shifted(Shift op) const {
        s.r[in.a.r] = shift(s, op, s.r[in.a.r], load<false>(in.b) & 15u);
    }
    template <bool Byte>
    void move() const {
        const uint16_t v = load<Byte>(in.b);
        // C and V stay
        set_flags(s, uint16_t((s.psw & (psw::kC | psw::kV)) | zne<Byte>(v, v)));
        store<Byte>(in.a, v);
    }
    void move_flags(uint16_t v) const {
        set_flags(s, uint16_t((s.psw & (psw::kC | psw::kV)) | zne<false>(v, v)));
    }

    Stop run() const;
};

Stop Exec::run() const {
    const uint32_t at = s.pc;
    s.cycles += in.cycles;
    s.pc = (at & 0xFF'0000) | uint16_t(at + 2u * in.words);
    const auto ip = [this] { return uint16_t(s.pc); };
    const auto csp = [this] { return uint16_t(s.pc >> 16); };

    switch (in.op) {
        case Op::Illegal:
        case Op::Mac:
            if (in.op == Op::Mac) {
                sim::model_gap::warn(mac_gap, "c166: a MAC instruction at {:06X}: that unit is not modelled", at);
            }
            s.pc = at;
            s.cycles -= in.cycles;
            return Stop{StopKind::Illegal, at};

        case Op::Add: arithmetic(Alu::Add); break;
        case Op::Addc: arithmetic(Alu::Addc); break;
        case Op::Sub: case Op::Cmp: arithmetic(Alu::Sub); break;
        case Op::Subc: arithmetic(Alu::Subc); break;
        case Op::Xor: arithmetic(Alu::Xor); break;
        case Op::And: arithmetic(Alu::And); break;
        case Op::Or: arithmetic(Alu::Or); break;
        case Op::Mov:
            in.byte ? move<true>() : move<false>();
            break;
        case Op::MovBz: {
            const uint16_t v = load<true>(in.b);
            set_flags(s, uint16_t((s.psw & (psw::kC | psw::kV)) | (v == 0 ? psw::kZ : 0)));
            store<false>(in.a, v);
            break;
        }
        case Op::MovBs: {
            const auto v = uint16_t(int8_t(load<true>(in.b)));
            set_flags(s, uint16_t((s.psw & (psw::kC | psw::kV)) | (v == 0 ? psw::kZ : 0) | ((v & 0x8000) ? psw::kN : 0)));
            store<false>(in.a, v);
            break;
        }
        case Op::Neg:
            if (in.byte) {
                const uint16_t v = load<true>(in.a);
                store<true>(in.a, alu<true>(s, Alu::Sub, 0, v));
            } else {
                const uint16_t v = load<false>(in.a);
                store<false>(in.a, alu<false>(s, Alu::Sub, 0, v));
            }
            break;
        case Op::Cpl:
            if (in.byte) {
                const uint16_t v = load<true>(in.a);
                const auto r = uint16_t(~v & 0xFF);
                set_flags(s, zne<true>(r, v));
                store<true>(in.a, r);
            } else {
                const uint16_t v = load<false>(in.a);
                const auto r = uint16_t(~v);
                set_flags(s, zne<false>(r, v));
                store<false>(in.a, r);
            }
            break;
        case Op::CmpAdd: {
            const uint16_t a = s.r[in.a.r];
            alu<false>(s, Alu::Sub, a, load<false>(in.b));
            s.r[in.a.r] = uint16_t(a + int8_t(in.aux));
            break;
        }
        case Op::Shl: shifted(Shift::Shl); break;
        case Op::Shr: shifted(Shift::Shr); break;
        case Op::Rol: shifted(Shift::Rol); break;
        case Op::Ror: shifted(Shift::Ror); break;
        case Op::Ashr: shifted(Shift::Ashr); break;
        case Op::Mul: case Op::Mulu:
            multiply(s, in.op == Op::Mul, s.r[in.a.r], s.r[in.b.r]);
            break;
        case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu:
            divide(s, in.op, s.r[in.a.r]);
            break;
        case Op::Prior: {
            const uint16_t v = s.r[in.b.r];
            set_flags(s, v == 0 ? psw::kZ : uint16_t{0});
            s.r[in.a.r] = v == 0 ? uint16_t{0} : uint16_t(std::countl_zero(v));
            break;
        }

        case Op::Bclr: case Op::Bset: {
            const uint16_t w = load<false>(in.a);
            const auto bit = uint16_t(1u << (in.aux & 15));
            single_bit((w & bit) != 0);
            store<false>(in.a, in.op == Op::Bset ? uint16_t(w | bit) : uint16_t(w & ~bit));
            break;
        }
        case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp: {
            const bool from = ((load<false>(in.b) >> (in.aux >> 4)) & 1) != 0;
            const uint16_t w = load<false>(in.a);
            const auto mask = uint16_t(1u << (in.aux & 15));
            const bool to = (w & mask) != 0;
            bool r = from;
            if (in.op == Op::Bmov || in.op == Op::Bmovn) {
                single_bit(from);
                r = from != (in.op == Op::Bmovn);
            } else {
                set_flags(s, uint16_t((!from && !to ? psw::kZ : 0) | (from || to ? psw::kV : 0) |
                                      (from && to ? psw::kC : 0) | (from != to ? psw::kN : 0)));
                r = in.op == Op::Band ? from && to : in.op == Op::Bor ? from || to : from != to;
            }
            if (in.op != Op::Bcmp) {
                store<false>(in.a, r ? uint16_t(w | mask) : uint16_t(w & ~mask));
            }
            break;
        }
        case Op::Bfld: {
            const auto r = uint16_t((load<false>(in.a) & ~in.b.v) | in.target);
            set_flags(s, zne<false>(r, 0));
            store<false>(in.a, r);
            break;
        }

        case Op::Jmpr:
            if (in.target == uint16_t(at) && condition(in.cc, s.psw) && s.ext_left == 0 && !m.watching()) {
                // `jmpr cc, $`: nothing but an interrupt ends it, and none comes before the limit
                s.pc = at;
                s.cycles = std::max(s.cycles, c.limit);
                break;
            }
            [[fallthrough]];
        case Op::Jmpa:
            if (condition(in.cc, s.psw)) {
                go(in.target);
            }
            break;
        case Op::Jmpi:
            if (condition(in.cc, s.psw)) {
                go(s.r[in.b.r]);
            }
            break;
        case Op::Jmps:
            s.pc = (uint32_t(in.segment) << 16) | in.target;
            break;
        case Op::Jb: case Op::Jnb:
            if ((((load<false>(in.a) >> in.aux) & 1) != 0) == (in.op == Op::Jb)) {
                go(in.target);
            }
            break;
        case Op::Jbc: case Op::Jnbs: {
            const uint16_t w = load<false>(in.a);
            const auto mask = uint16_t(1u << in.aux);
            const bool bit = (w & mask) != 0;
            single_bit(bit);
            if (bit == (in.op == Op::Jbc)) {
                store<false>(in.a, uint16_t(w ^ mask));
                go(in.target);
            }
            break;
        }

        case Op::Calla:
            if (condition(in.cc, s.psw)) {
                m.push(ip());
                go(in.target);
            }
            break;
        case Op::Calli:
            if (condition(in.cc, s.psw)) {
                const uint16_t to = s.r[in.b.r];
                m.push(ip());
                go(to);
            }
            break;
        case Op::Callr:
            m.push(ip());
            go(in.target);
            break;
        case Op::Calls:
            m.push(csp());
            m.push(ip());
            s.pc = (uint32_t(in.segment) << 16) | in.target;
            break;
        case Op::Pcall: {
            const uint16_t v = load<false>(in.a);
            move_flags(v);
            m.push(v);
            m.push(ip());
            go(in.target);
            break;
        }
        case Op::Trap:
            m.enter_trap(in.aux, false);
            break;
        case Op::Ret:
            go(uint16_t(m.pop() & 0xFFFE));
            break;
        case Op::Rets: {
            const uint16_t offset = m.pop();
            const uint16_t segment = m.pop();
            s.pc = (uint32_t(segment & 0xFF) << 16) | (offset & 0xFFFEu);
            break;
        }
        case Op::Retp: {
            const uint16_t offset = m.pop();
            const uint16_t v = m.pop();
            move_flags(v);
            store<false>(in.a, v);
            go(uint16_t(offset & 0xFFFE));
            break;
        }
        case Op::Reti: {
            const uint16_t offset = m.pop();
            if ((s.cpucon1 & 0x08) == 0) {  // SGTDIS: the segment is not on the stack
                const uint16_t segment = m.pop();
                s.pc = (uint32_t(segment & 0xFF) << 16) | (offset & 0xFFFEu);
            } else {
                go(uint16_t(offset & 0xFFFE));
            }
            m.write_psw(m.pop());
            break;
        }

        case Op::Push: {
            const uint16_t v = load<false>(in.a);
            move_flags(v);
            m.push(v);
            break;
        }
        case Op::Pop: {
            const uint16_t v = m.pop();
            move_flags(v);
            store<false>(in.a, v);
            break;
        }
        case Op::Scxt: {
            const uint16_t old = load<false>(in.a);
            const uint16_t v = load<false>(in.b);
            m.push(old);
            store<false>(in.a, v);
            break;
        }

        case Op::Ext:
            s.ext_left = in.aux;
            s.ext_regs = in.ext_regs;
            s.ext = in.ext;
            s.ext_value = in.ext == ExtKind::None ? uint16_t{0} : load<false>(in.b);
            return Stop{};
        case Op::Nop:
            break;
        case Op::Idle:
            return Stop{StopKind::Sleep, s.pc};
        case Op::Pwrdn:
            sim::model_gap::warn(power_down_gap, "c166: PWRDN at {:06X}: taken as IDLE", at);
            return Stop{StopKind::Sleep, s.pc};
        case Op::Srst:
            m.request_reset();
            break;
        case Op::Srvwdt:
            if (m.on_srvwdt) {
                m.on_srvwdt();
            }
            break;
        case Op::Diswdt:
            if (m.on_diswdt) {
                m.on_diswdt();
            }
            break;
        case Op::Einit:
            if (m.on_einit) {
                m.on_einit();
            }
            break;
        case Op::Enwdt:
            break;
        case Op::Sbrk:
            m.raise_trap(8, 0x1000);
            break;
    }

    if (s.ext_left != 0 && --s.ext_left == 0) {
        s.ext = ExtKind::None;
        s.ext_regs = false;
        s.ext_value = 0;
    }
    return Stop{};
}

template <class NextInsn>
Stop run_core(Core& c, Machine& m, NextInsn&& next_insn) {
    CpuState& s = c.s;
    for (;;) {
        if (s.cycles >= c.limit) {
            return Stop{StopKind::Limit, s.pc};
        }
        if (take_pending(c, m)) {
            continue;
        }
        if (m.watching() && int32_t(s.pc) != s.skip_watch_pc && m.pc_watched(s.pc)) {
            return Stop{StopKind::Watch, s.pc};
        }
        s.skip_watch_pc = -1;
        const Insn* const in = next_insn(s.pc);
        if (in == nullptr) {
            return Stop{StopKind::Illegal, s.pc};
        }
        const Stop stop = execute(c, m, *in);
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

uint16_t code_word(const Core& c, uint32_t address) {
    if (in_flash(address)) {
        const uint32_t k = address - kFlashBase;
        return uint16_t(c.flash[k] | (c.flash[k + 1] << 8));
    }
    const uint8_t* const page = c.page_read[(address & 0xFF'FFFF) >> kPageShift];
    if (page == nullptr) {
        return 0;
    }
    const uint32_t k = address & ((1u << kPageShift) - 1);
    return uint16_t(page[k] | (page[k + 1] << 8));
}

}  // namespace

bool take_pending(Core& c, Machine& m) {
    if (c.s.ext_left != 0) {
        return false;
    }
    if (c.s.trap != 0) [[unlikely]] {
        const unsigned trap = c.s.trap;
        c.s.trap = 0;
        m.enter_trap(trap, true);
        return true;
    }
    if (c.irq_due) {
        m.take_request();
        return true;
    }
    return false;
}

bool fetch(const Core& c, uint32_t pc, Insn& out) {
    if (!in_flash(pc) && c.page_read[(pc & 0xFF'FFFF) >> kPageShift] == nullptr) {
        return false;
    }
    out = decode(pc, code_word(c, pc), code_word(c, (pc & 0xFF'0000) | uint16_t(pc + 2)));
    return true;
}

void DecodeCache::fill(const Core& c, uint32_t pc, Insn& in) {
    in = decode(pc, code_word(c, pc), code_word(c, (pc & 0xFF'0000) | uint16_t(pc + 2)));
}

Stop execute(Core& c, Machine& m, const Insn& in) {
    return Exec{c, m, c.s, in}.run();
}

Stop interpret(Core& c, Machine& m) {
    Insn in;
    return run_core(c, m, [&](uint32_t pc) { return fetch(c, pc, in) ? &in : nullptr; });
}

Stop run_blocks(Core& c, Machine& m) {
    DecodeCache& cache = m.decode_cache();
    Insn in;
    return run_core(c, m, [&](uint32_t pc) -> const Insn* {
        if (in_flash(pc)) {
            return &cache.get(c, pc);
        }
        return fetch(c, pc, in) ? &in : nullptr;
    });
}

}  // namespace sim::c166
