// The AVR core: running one instruction (execute_insn: semantics.h over numbers, and what is the machine's) and the run
// loop the interpreting engines share.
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
#include "avr/interp.h"
#include "avr/isa.h"
#include "avr/semantics.h"

namespace sim::avr {

// Interrupt entry: the pc is pushed, I cleared, four cycles (the vector's JMP adds its own three).
template <class Env>
inline void enter_interrupt(Core& c, Env& env, uint32_t vector_base) {
    CpuState& s = c.s;
    const auto vector = unsigned(std::countr_zero(c.irq_lines));
    env.acknowledge(vector);
    s.cycles += 4;
    Interp{env, s, c.flash}.push_pc();
    s.data[kSreg] = uint8_t(s.data[kSreg] & ~sreg::kI);
    s.pc = (vector_base + 2 * vector) & kPcMask;
}

template <class Env>
[[gnu::always_inline]] inline Stop execute_insn(Core& c, Env& env, const Insn& in) {
    CpuState& s = c.s;
    const uint32_t here = s.pc;
    s.pc = (here + in.words) & kPcMask;
    s.cycles += in.cycles;

    const Interp d{env, s, c.flash};
    if (perform(d, in)) {
        return Stop{};
    }
    switch (in.op) {
        case Op::Illegal:
            s.pc = here;
            s.cycles -= in.cycles;
            return Stop{StopKind::Illegal, uint16_t(here)};
        case Op::Reti:
            d.return_();
            s.data[kSreg] = uint8_t(s.data[kSreg] | sreg::kI);
            s.irq_inhibit = true;
            break;
        case Op::Sleep:
            if (env.sleep_enabled()) {
                return Stop{StopKind::Sleep, uint16_t(s.pc)};
            }
            break;
        case Op::Spm: env.spm(); break;
        case Op::Break: break;  // no debugger on the wire: a NOP
        case Op::Wdr: s.wdr_at = s.cycles; break;
        case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls: case Op::Fmulsu:
        case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cpse: case Op::Cp: case Op::Sub: case Op::Adc:
        case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci: case Op::Subi:
        case Op::Ori: case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com: case Op::Neg:
        case Op::Swap: case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld:
        case Op::Bst: case Op::Ldd: case Op::Std: case Op::LdX: case Op::LdInc: case Op::LdDec: case Op::StX:
        case Op::StInc: case Op::StDec: case Op::Lds: case Op::Sts: case Op::Push: case Op::Pop: case Op::Lpm:
        case Op::LpmInc: case Op::In: case Op::Out: case Op::Sbi: case Op::Cbi: case Op::Sbic: case Op::Sbis:
        case Op::Rjmp: case Op::Rcall: case Op::Jmp: case Op::Call: case Op::Ijmp: case Op::Icall: case Op::Ret:
        case Op::Brbs: case Op::Brbc: case Op::Sbrc: case Op::Sbrs: case Op::Bset: case Op::Bclr:
            break;  // perform() did it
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
