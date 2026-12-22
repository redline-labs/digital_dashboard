// The AVR core: the semantics of every instruction (execute_insn) and the run loop the interpreting engines share.
//
// The environment is a template parameter, so accesses inline. It provides:
//
//   uint8_t read(uint16_t address)              a data-space access (a register may have side effects)
//   void    write(uint16_t address, uint8_t)
//   void    write_bit(uint16_t address, uint8_t bit, bool set)   SBI/CBI: that bit alone
//   void    acknowledge(unsigned vector)        the interrupt is being taken: its flag clears where hardware clears it
//   bool    sleep_enabled()                     SMCR.SE
//   void    spm()                               SPM, with r0, r1 and Z as they are
//   uint32_t vector_base()                      the first vector's word address
//   bool    watching(), pc_watched(uint16_t pc)
//
// An access sees s.cycles as it will be at the instruction's end (before a branch's or skip's extra cycles).
#pragma once

#include <bit>
#include <cstdint>

#include "avr/core.h"
#include "avr/isa.h"

namespace sim::avr {

namespace detail {

[[gnu::always_inline]] inline uint8_t zns(uint8_t r, bool v) {
    const bool n = (r & 0x80) != 0;
    return uint8_t((r == 0 ? sreg::kZ : 0) | (n ? sreg::kN : 0) | (v ? sreg::kV : 0) | (n != v ? sreg::kS : 0));
}

[[gnu::always_inline]] inline void set_flags(CpuState& s, uint8_t mask, uint8_t bits) {
    s.data[kSreg] = uint8_t((s.data[kSreg] & ~mask) | bits);
}

[[gnu::always_inline]] inline uint8_t add(CpuState& s, uint8_t a, uint8_t b, unsigned carry) {
    const unsigned sum = unsigned(a) + b + carry;
    const auto r = uint8_t(sum);
    const bool v = ((a ^ r) & (b ^ r) & 0x80) != 0;
    const bool h = ((a ^ b ^ r) & 0x10) != 0;
    set_flags(s, sreg::kArithmetic, uint8_t(zns(r, v) | (sum > 0xFF ? sreg::kC : 0) | (h ? sreg::kH : 0)));
    return r;
}

// a - b - borrow. `keep_zero`: Z stays clear once a lower byte cleared it (CPC, SBC, SBCI)
[[gnu::always_inline]] inline uint8_t subtract(CpuState& s, uint8_t a, uint8_t b, unsigned borrow, bool keep_zero) {
    const unsigned diff = unsigned(a) - b - borrow;
    const auto r = uint8_t(diff);
    const bool v = ((a ^ b) & (a ^ r) & 0x80) != 0;
    const bool h = ((a ^ b ^ r) & 0x10) != 0;
    uint8_t f = uint8_t(zns(r, v) | (diff > 0xFF ? sreg::kC : 0) | (h ? sreg::kH : 0));
    if (keep_zero && !s.flag(sreg::kZ)) {
        f = uint8_t(f & ~sreg::kZ);
    }
    set_flags(s, sreg::kArithmetic, f);
    return r;
}

[[gnu::always_inline]] inline uint8_t logic(CpuState& s, uint8_t r) {
    set_flags(s, sreg::kZ | sreg::kN | sreg::kV | sreg::kS, zns(r, false));
    return r;
}

// a right shift: V = N ^ C
[[gnu::always_inline]] inline uint8_t shifted(CpuState& s, uint8_t r, bool carry) {
    const bool n = (r & 0x80) != 0;
    set_flags(s, sreg::kC | sreg::kZ | sreg::kN | sreg::kV | sreg::kS, uint8_t(zns(r, n != carry) | (carry ? 1 : 0)));
    return r;
}

[[gnu::always_inline]] inline void product(CpuState& s, uint16_t p, bool fractional) {
    const bool c = (p & 0x8000) != 0;
    if (fractional) {
        p = uint16_t(p << 1);
    }
    s.set_word(0, p);
    set_flags(s, sreg::kC | sreg::kZ, uint8_t((c ? sreg::kC : 0) | (p == 0 ? sreg::kZ : 0)));
}

template <class Env>
[[gnu::always_inline]] inline void push(CpuState& s, Env& env, uint8_t value) {
    const uint16_t sp = s.sp();
    env.write(sp, value);
    s.set_word(kSpl, uint16_t(sp - 1));
}

template <class Env>
[[gnu::always_inline]] inline uint8_t pop(CpuState& s, Env& env) {
    const auto sp = uint16_t(s.sp() + 1);
    s.set_word(kSpl, sp);
    return env.read(sp);
}

template <class Env>
inline void push_pc(CpuState& s, Env& env, uint16_t pc) {
    push(s, env, uint8_t(pc));
    push(s, env, uint8_t(pc >> 8));
}

template <class Env>
inline uint16_t pop_pc(CpuState& s, Env& env) {
    const uint8_t high = pop(s, env);
    const uint8_t low = pop(s, env);
    return uint16_t(((high << 8) | low) & kPcMask);
}

[[gnu::always_inline]] inline uint8_t flash_byte(const Core& c, uint16_t address) {
    const uint16_t w = c.flash[(address >> 1) & kPcMask];
    return uint8_t((address & 1) ? w >> 8 : w);
}

}  // namespace detail

// Interrupt entry: the pc is pushed, I cleared, four cycles (the vector's JMP adds its own three).
template <class Env>
inline void enter_interrupt(Core& c, Env& env, uint32_t vector_base) {
    CpuState& s = c.s;
    const auto vector = unsigned(std::countr_zero(c.irq_lines));
    env.acknowledge(vector);
    s.cycles += 4;
    detail::push_pc(s, env, uint16_t(s.pc));
    s.data[kSreg] = uint8_t(s.data[kSreg] & ~sreg::kI);
    s.pc = (vector_base + 2 * vector) & kPcMask;
}

template <class Env>
[[gnu::always_inline]] inline Stop execute_insn(Core& c, Env& env, const Insn& in) {
    using namespace detail;
    CpuState& s = c.s;
    uint8_t* const r = s.data.data();
    const uint32_t here = s.pc;
    s.pc = (here + in.words) & kPcMask;
    s.cycles += in.cycles;

    const auto relative = [&] { s.pc = (s.pc + in.k) & kPcMask; };
    const auto skip_if = [&](bool taken) {
        if (taken) {
            const uint32_t words = two_words(c.flash[s.pc]) ? 2 : 1;
            s.pc = (s.pc + words) & kPcMask;
            s.cycles += words;
        }
    };
    const unsigned carry = r[kSreg] & sreg::kC;

    switch (in.op) {
        case Op::Illegal:
            s.pc = here;
            s.cycles -= in.cycles;
            return Stop{StopKind::Illegal, uint16_t(here)};
        case Op::Nop: break;

        case Op::Movw: s.set_word(in.rd, s.word(in.rr)); break;
        case Op::Mov: r[in.rd] = r[in.rr]; break;
        case Op::Ldi: r[in.rd] = uint8_t(in.k); break;
        case Op::Add: r[in.rd] = add(s, r[in.rd], r[in.rr], 0); break;
        case Op::Adc: r[in.rd] = add(s, r[in.rd], r[in.rr], carry); break;
        case Op::Sub: r[in.rd] = subtract(s, r[in.rd], r[in.rr], 0, false); break;
        case Op::Sbc: r[in.rd] = subtract(s, r[in.rd], r[in.rr], carry, true); break;
        case Op::Cp: subtract(s, r[in.rd], r[in.rr], 0, false); break;
        case Op::Cpc: subtract(s, r[in.rd], r[in.rr], carry, true); break;
        case Op::Subi: r[in.rd] = subtract(s, r[in.rd], uint8_t(in.k), 0, false); break;
        case Op::Sbci: r[in.rd] = subtract(s, r[in.rd], uint8_t(in.k), carry, true); break;
        case Op::Cpi: subtract(s, r[in.rd], uint8_t(in.k), 0, false); break;
        case Op::And: r[in.rd] = logic(s, r[in.rd] & r[in.rr]); break;
        case Op::Or: r[in.rd] = logic(s, r[in.rd] | r[in.rr]); break;
        case Op::Eor: r[in.rd] = logic(s, r[in.rd] ^ r[in.rr]); break;
        case Op::Andi: r[in.rd] = logic(s, uint8_t(r[in.rd] & in.k)); break;
        case Op::Ori: r[in.rd] = logic(s, uint8_t(r[in.rd] | in.k)); break;

        case Op::Mul: product(s, uint16_t(r[in.rd] * r[in.rr]), false); break;
        case Op::Muls: product(s, uint16_t(int8_t(r[in.rd]) * int8_t(r[in.rr])), false); break;
        case Op::Mulsu: product(s, uint16_t(int8_t(r[in.rd]) * int(r[in.rr])), false); break;
        case Op::Fmul: product(s, uint16_t(r[in.rd] * r[in.rr]), true); break;
        case Op::Fmuls: product(s, uint16_t(int8_t(r[in.rd]) * int8_t(r[in.rr])), true); break;
        case Op::Fmulsu: product(s, uint16_t(int8_t(r[in.rd]) * int(r[in.rr])), true); break;

        case Op::Adiw:
        case Op::Sbiw: {
            const uint16_t a = s.word(in.rd);
            const bool plus = in.op == Op::Adiw;
            const auto v16 = uint16_t(plus ? a + in.k : a - in.k);
            const bool n = (v16 & 0x8000) != 0;
            const bool was = (a & 0x8000) != 0;
            const bool v = plus ? (!was && n) : (was && !n);
            const bool cy = plus ? (was && !n) : (!was && n);
            s.set_word(in.rd, v16);
            set_flags(s, sreg::kC | sreg::kZ | sreg::kN | sreg::kV | sreg::kS,
                      uint8_t((cy ? sreg::kC : 0) | (v16 == 0 ? sreg::kZ : 0) | (n ? sreg::kN : 0) |
                              (v ? sreg::kV : 0) | (n != v ? sreg::kS : 0)));
            break;
        }

        case Op::Com:
            r[in.rd] = logic(s, uint8_t(~r[in.rd]));
            set_flags(s, sreg::kC, sreg::kC);
            break;
        case Op::Neg: r[in.rd] = subtract(s, 0, r[in.rd], 0, false); break;
        case Op::Swap: r[in.rd] = uint8_t((r[in.rd] << 4) | (r[in.rd] >> 4)); break;
        case Op::Inc: {
            const auto v = uint8_t(r[in.rd] + 1);
            r[in.rd] = v;
            set_flags(s, sreg::kZ | sreg::kN | sreg::kV | sreg::kS, zns(v, v == 0x80));
            break;
        }
        case Op::Dec: {
            const auto v = uint8_t(r[in.rd] - 1);
            r[in.rd] = v;
            set_flags(s, sreg::kZ | sreg::kN | sreg::kV | sreg::kS, zns(v, v == 0x7F));
            break;
        }
        case Op::Asr: r[in.rd] = shifted(s, uint8_t((r[in.rd] >> 1) | (r[in.rd] & 0x80)), (r[in.rd] & 1) != 0); break;
        case Op::Lsr: r[in.rd] = shifted(s, uint8_t(r[in.rd] >> 1), (r[in.rd] & 1) != 0); break;
        case Op::Ror: r[in.rd] = shifted(s, uint8_t((r[in.rd] >> 1) | (carry << 7)), (r[in.rd] & 1) != 0); break;
        case Op::Bld:
            r[in.rd] = uint8_t((r[in.rd] & ~(1u << in.bit)) | (s.flag(sreg::kT) ? 1u << in.bit : 0));
            break;
        case Op::Bst: set_flags(s, sreg::kT, ((r[in.rd] >> in.bit) & 1) ? sreg::kT : 0); break;

        // A load reads, then moves the pointer, then writes the register, so what the manual leaves undefined
        // (LD r30,Z+) is at least the same everywhere here.
        case Op::Ldd: r[in.rd] = env.read(uint16_t(s.word(in.rr) + in.k)); break;
        case Op::LdX: r[in.rd] = env.read(s.word(in.rr)); break;
        case Op::LdInc: {
            const uint16_t p = s.word(in.rr);
            const uint8_t v = env.read(p);
            s.set_word(in.rr, uint16_t(p + 1));
            r[in.rd] = v;
            break;
        }
        case Op::LdDec: {
            const auto p = uint16_t(s.word(in.rr) - 1);
            const uint8_t v = env.read(p);
            s.set_word(in.rr, p);
            r[in.rd] = v;
            break;
        }
        case Op::Std: env.write(uint16_t(s.word(in.rr) + in.k), r[in.rd]); break;
        case Op::StX: env.write(s.word(in.rr), r[in.rd]); break;
        case Op::StInc: {
            const uint16_t p = s.word(in.rr);
            env.write(p, r[in.rd]);
            s.set_word(in.rr, uint16_t(p + 1));
            break;
        }
        case Op::StDec: {
            const auto p = uint16_t(s.word(in.rr) - 1);
            env.write(p, r[in.rd]);
            s.set_word(in.rr, p);
            break;
        }
        case Op::In:
        case Op::Lds: r[in.rd] = env.read(in.k); break;
        case Op::Out:
        case Op::Sts: env.write(in.k, r[in.rd]); break;
        case Op::Push: push(s, env, r[in.rd]); break;
        case Op::Pop: r[in.rd] = pop(s, env); break;

        case Op::Lpm: r[in.rd] = flash_byte(c, s.word(kZ)); break;
        case Op::LpmInc: {
            const uint16_t z = s.word(kZ);
            s.set_word(kZ, uint16_t(z + 1));
            r[in.rd] = flash_byte(c, z);
            break;
        }
        case Op::Spm: env.spm(); break;

        case Op::Sbi: env.write_bit(in.k, in.bit, true); break;
        case Op::Cbi: env.write_bit(in.k, in.bit, false); break;
        case Op::Sbic: skip_if(((env.read(in.k) >> in.bit) & 1) == 0); break;
        case Op::Sbis: skip_if(((env.read(in.k) >> in.bit) & 1) != 0); break;
        case Op::Sbrc: skip_if(((r[in.rd] >> in.bit) & 1) == 0); break;
        case Op::Sbrs: skip_if(((r[in.rd] >> in.bit) & 1) != 0); break;
        case Op::Cpse: skip_if(r[in.rd] == r[in.rr]); break;

        case Op::Rjmp: relative(); break;
        case Op::Jmp: s.pc = in.k & kPcMask; break;
        case Op::Ijmp: s.pc = s.word(kZ) & kPcMask; break;
        case Op::Rcall:
            push_pc(s, env, uint16_t(s.pc));
            relative();
            break;
        case Op::Call:
            push_pc(s, env, uint16_t(s.pc));
            s.pc = in.k & kPcMask;
            break;
        case Op::Icall: {
            const uint16_t z = s.word(kZ);
            push_pc(s, env, uint16_t(s.pc));
            s.pc = z & kPcMask;
            break;
        }
        case Op::Ret: s.pc = pop_pc(s, env); break;
        case Op::Reti:
            s.pc = pop_pc(s, env);
            r[kSreg] = uint8_t(r[kSreg] | sreg::kI);
            s.irq_inhibit = true;
            break;
        case Op::Brbs:
            if ((r[kSreg] >> in.bit) & 1) {
                relative();
                s.cycles++;
            }
            break;
        case Op::Brbc:
            if (!((r[kSreg] >> in.bit) & 1)) {
                relative();
                s.cycles++;
            }
            break;

        case Op::Bset:
            if (in.bit == 7 && !s.flag(sreg::kI)) {
                s.irq_inhibit = true;
            }
            r[kSreg] = uint8_t(r[kSreg] | (1u << in.bit));
            break;
        case Op::Bclr: r[kSreg] = uint8_t(r[kSreg] & ~(1u << in.bit)); break;
        case Op::Sleep:
            if (env.sleep_enabled()) {
                return Stop{StopKind::Sleep, uint16_t(s.pc)};
            }
            break;
        case Op::Break: break;  // no debugger on the wire: a NOP
        case Op::Wdr: s.wdr_at = s.cycles; break;
    }
    return Stop{};
}

// Whether what comes next is not simply the next instruction.
constexpr bool transfers_control(Op op) {
    switch (op) {
        case Op::Rjmp: case Op::Rcall: case Op::Jmp: case Op::Call: case Op::Ijmp: case Op::Icall: case Op::Ret:
        case Op::Reti: case Op::Brbs: case Op::Brbc: case Op::Sbrc: case Op::Sbrs: case Op::Sbic: case Op::Sbis:
        case Op::Cpse: case Op::Sleep: case Op::Spm: case Op::Illegal:
            return true;
        case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls: case Op::Fmulsu:
        case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cp: case Op::Sub: case Op::Adc: case Op::And:
        case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci: case Op::Subi: case Op::Ori:
        case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com: case Op::Neg: case Op::Swap:
        case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld: case Op::Bst: case Op::Ldd:
        case Op::Std: case Op::LdX: case Op::LdInc: case Op::LdDec: case Op::StX: case Op::StInc: case Op::StDec:
        case Op::Lds: case Op::Sts: case Op::Push: case Op::Pop: case Op::Lpm: case Op::LpmInc: case Op::In:
        case Op::Out: case Op::Sbi: case Op::Cbi: case Op::Bset: case Op::Bclr: case Op::Break: case Op::Wdr:
            return false;
    }
    return true;
}

// The interpreting engines' loop: the limit, interrupts and pc watches before every instruction, in that order,
// whatever supplies the decoded instruction (`next_insn(pc)`).
template <class Env, class NextInsn>
inline Stop run_core(Core& c, Env& env, NextInsn&& next_insn) {
    CpuState& s = c.s;
    for (;;) {
        if (s.cycles >= c.limit) {
            return Stop{StopKind::Limit, uint16_t(s.pc)};
        }
        const bool inhibit = s.irq_inhibit;
        s.irq_inhibit = false;
        if (!inhibit && c.irq_ready()) {
            enter_interrupt(c, env, env.vector_base());
            continue;
        }
        if (env.watching() && int32_t(s.pc) != s.skip_watch_pc && env.pc_watched(uint16_t(s.pc))) {
            return Stop{StopKind::Watch, uint16_t(s.pc)};
        }
        s.skip_watch_pc = -1;
        const Stop stop = execute_insn(c, env, next_insn(s.pc));
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

[[gnu::always_inline]] inline Insn decode_at(const Core& c, uint32_t pc) {
    return decode(c.flash[pc], c.flash[(pc + 1) & kPcMask]);
}

// The interpreter: decodes every instruction as it runs it.
template <class Env>
inline Stop interpret(Core& c, Env& env) {
    return run_core(c, env, [&c](uint32_t pc) { return decode_at(c, pc); });
}

// The flash, decoded once. Only programming the flash changes it.
class DecodeCache {
   public:
    [[gnu::always_inline]] const Insn& get(const Core& c, uint32_t pc) {
        Insn& in = insns_[pc];
        if (in.words == 0) [[unlikely]] {
            in = decode_at(c, pc);
        }
        return in;
    }
    void clear() {
        for (Insn& in : insns_) {
            in.words = 0;
        }
    }
    DecodeCache() {
        clear();
    }

   private:
    std::array<Insn, kFlashWords> insns_;
};

template <class Env>
inline Stop run_blocks(Core& c, Env& env, DecodeCache& cache) {
    return run_core(c, env, [&c, &cache](uint32_t pc) -> const Insn& { return cache.get(c, pc); });
}

}  // namespace sim::avr
