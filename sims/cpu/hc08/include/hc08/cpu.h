// The CPU08 core: running one instruction (execute_insn: semantics.h over numbers, and what is the machine's) and the run
// loop every engine shares (run_core).
//
// The environment is a template parameter, so memory accesses inline and the loop has no virtual calls. It must
// provide (duck-typed, as mk60e5's Env):
//
//   uint8_t  fetch(uint16_t addr)          a code byte (no side effects)
//   uint8_t  read(uint16_t addr)           a data read (device registers may have side effects)
//   void     write(uint16_t addr, uint8_t)
//   uint64_t cycle_limit() const           run until CpuState::cycles reaches it (re-read every instruction: the
//                                          machine lowers it when a device access moves an event earlier)
//   bool     irq_pending() const           an enabled interrupt source is asserted
//   uint16_t irq_vector() const            the vector address of the highest-priority one ($FFxx)
//   bool     watching() const              any pc watch is set (cheap test before pc_watched)
//   bool     pc_watched(uint16_t pc) const
//   uint16_t swi_vector() const            optional: the SWI's vector address, if it is not $FFFC
//   bool     irq_pin() const               the IRQ pin level, for BIL/BIH
//
// Interrupt entry stacks PCL, PCH, X, A, CCR
// (not H: the firmware's handlers push it themselves) and sets I; RTI unstacks in reverse.
#pragma once

#include <cstdint>

#include "hc08/cpu_state.h"
#include "hc08/interp.h"
#include "hc08/isa.h"
#include "hc08/semantics.h"

namespace sim::hc08 {

// Interrupt (or SWI) entry: stack PCL, PCH, X, A, CCR, set I, jump through the vector. 9 cycles.
template <class Env>
inline void enter_interrupt(CpuState& s, Env& env, uint16_t vector, uint16_t return_pc) {
    const Interp d{env, s};
    s.pc = return_pc;
    d.push_pc();
    d.push(s.x());
    d.push(s.a);
    d.push(d.ccr());
    s.set_flag(ccr::kI, true);
    s.pc = d.load_word(vector);
    s.cycles += 9;
}

// Executes one decoded instruction at s.pc: semantics.h over numbers, and what is the machine's. Returns
// StopKind::None, or Wait/StopMode/Illegal.
template <class Env>
[[gnu::always_inline]] inline Stop execute_insn(CpuState& s, Env& env, const Insn& in) {
    const uint16_t pc = s.pc;
    s.pc = uint16_t(pc + in.length);
    s.cycles += in.cycles;

    const Interp d{env, s};
    if (perform(d, in)) {
        return Stop{};
    }
    switch (in.op) {
        case Op::Illegal:
            s.pc = pc;
            s.cycles -= in.cycles;
            return Stop{StopKind::Illegal, pc, uint16_t((uint16_t(in.b[0]) << 8) | in.b[1])};
        case Op::Rti:
            s.ccr = uint8_t(d.pull() | ccr::kOnes);
            s.a = uint8_t(d.pull());
            d.set_x(d.pull());
            d.return_();
            break;
        case Op::Swi:
            s.cycles -= in.cycles;  // enter_interrupt counts the 9
            if constexpr (requires { env.swi_vector(); }) {
                enter_interrupt(s, env, env.swi_vector(), s.pc);
            } else {
                enter_interrupt(s, env, 0xFFFC, s.pc);
            }
            break;
        case Op::Stop:
            s.set_flag(ccr::kI, false);
            return Stop{StopKind::StopMode, s.pc, 0};
        case Op::Wait:
            s.set_flag(ccr::kI, false);
            return Stop{StopKind::Sleep, s.pc, 0};
        case Op::Brset: case Op::Brclr: case Op::Bset: case Op::Bclr: case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne: case Op::Beq: case Op::Bhcc: case Op::Bhcs: case Op::Bpl:
        case Op::Bmi: case Op::Bmc: case Op::Bms: case Op::Bil: case Op::Bih: case Op::Bge: case Op::Blt: case Op::Bgt: case Op::Ble: case Op::Bsr: case Op::Neg: case Op::Com: case Op::Lsr: case Op::Ror: case Op::Asr:
        case Op::Lsl: case Op::Rol: case Op::Dec: case Op::Inc: case Op::Tst: case Op::Clr: case Op::Cbeq: case Op::Dbnz: case Op::Mov: case Op::Ldhx: case Op::Sthx: case Op::Cphx: case Op::Aix: case Op::Ais: case Op::Sub: case Op::Cmp: case Op::Sbc: case Op::Cpx: case Op::And: case Op::Bit: case Op::Lda: case Op::Sta:
        case Op::Eor: case Op::Adc: case Op::Ora: case Op::Add: case Op::Jmp: case Op::Jsr: case Op::Ldx: case Op::Stx: case Op::Mul: case Op::Div: case Op::Nsa: case Op::Daa: case Op::Rts: case Op::Tap: case Op::Tpa:
        case Op::Pula: case Op::Psha: case Op::Pulx: case Op::Pshx: case Op::Pulh: case Op::Pshh: case Op::Clrh:
        case Op::Txs: case Op::Tsx: case Op::Tax: case Op::Txa: case Op::Clc: case Op::Sec: case Op::Cli: case Op::Sei: case Op::Rsp: case Op::Nop:
            break;  // perform() did it
    }
    return Stop{};
}

// The run loop of every engine: interrupts, pc watches and the cycle limit are checked before each instruction, in
// the same order whatever supplies the decoded instruction (`next_insn(pc)`). Identical steps and stops across engines
// are the engines' contract (hc08/engines.h).
template <class Env, class NextInsn>
inline Stop run_core(CpuState& s, Env& env, NextInsn&& next_insn) {
    for (;;) {
        if (s.cycles >= env.cycle_limit()) {
            return Stop{StopKind::Limit, s.pc, 0};
        }

        const bool inhibit = s.irq_inhibit;
        s.irq_inhibit = false;

        if (!inhibit && !s.flag(ccr::kI) && env.irq_pending()) {
            enter_interrupt(s, env, env.irq_vector(), s.pc);
            continue;
        }

        if (env.watching() && int32_t(s.pc) != s.skip_watch_pc && env.pc_watched(s.pc)) {
            return Stop{StopKind::Watch, s.pc, 0};
        }
        s.skip_watch_pc = -1;

        const Stop stop = execute_insn(s, env, next_insn(s.pc));
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

// The interpreter: decodes every instruction as it runs it.
template <class Env>
inline Stop interpret(CpuState& s, Env& env) {
    return run_core(s, env,
                    [&env](uint16_t pc) { return decode(pc, [&env](uint16_t addr) { return env.fetch(addr); }); });
}

}  // namespace sim::hc08
