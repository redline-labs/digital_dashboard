// The e200 core: every instruction run (execute_insn), and the loop that every engine shares (run_core). What an
// instruction does to values is in e200/semantics.h; the MMU, interrupts and SPRs are in e200/system.h.
//
// The environment is a template parameter, so memory accesses inline and the loop has no virtual calls. It must
// provide (duck-typed):
//
//   Fault    fetch(uint32_t ea, uint32_t* word)      an instruction word, through the MMU (no side effects)
//   Fault    load(uint32_t ea, unsigned size, uint32_t* value)   a big-endian data read of 1, 2 or 4 bytes, through
//                                                    the MMU; device registers may have side effects
//   Fault    store(uint32_t ea, unsigned size, uint32_t value)
//   void     translation_changed()                   the TLB, PID or MSR[PR/IS/DS] changed (drop cached translations)
//   uint64_t cycle_limit() const                     run until CpuState::cycles reaches it (re-read every instruction)
//   bool     external_pending() const                the external input (the interrupt controller's request) is high
//   bool     critical_pending() const                the critical input is high
//   bool     watching() const                        any pc watch is set (cheap test before pc_watched)
//   bool     pc_watched(uint32_t pc) const
//   Stop     on_interrupt(Vector, uint32_t pc)       told before every interrupt is taken; a Stop other than None
//                                                    ends the run after the entry (the debugger's catch)
//
// `Fault` says why an access did not happen; the core raises the interrupt it calls for (a TLB miss, a permission
// violation, a bus error) with the MMU's helpers below. The environment's MMU walk is mmu_translate().
//
// Timing: one cycle per instruction. The timebase and the decrementer count core cycles while HID0[TBEN] is set.
//
// Semantics follow the Book E PEM, the e200z6 Reference Manual (instruction set and interrupts) and the SPE PEM
// (e200/spe.h).
#pragma once

#include <cstdint>

#include "e200/cpu_state.h"
#include "e200/decode.h"
#include "e200/interp.h"
#include "e200/isa.h"
#include "e200/system.h"

namespace sim::e200 {

// Runs one instruction at s.pc. Returns StopKind::None to continue, or why the run must stop. An interrupt an
// instruction raises (a fault, sc, a trap, an illegal instruction) is taken here and is not a stop.
template <class Env>
inline Stop execute_insn(CpuState& s, Env& env, const Insn& in) {
    const uint32_t pc = s.pc;
    s.cycles += 1;
    s.instructions += 1;

    Interp d{env, s, pc};
    if (perform(d, in)) [[likely]] {
        if (d.stopped()) [[unlikely]] {
            return d.stop;
        }
        s.pc = d.next;
        return Stop{};
    }

    const uint32_t next = pc + 4;
    if (in.op == Op::Sc) {
        s.pc = next;
        return enter_interrupt(s, env, Vector::SystemCall, next);
    }
    if (in.op == Op::Wait) {
        s.pc = next;
        return Stop{StopKind::Sleep, next, 0};
    }
    if (in.op == Op::Illegal || in.op == Op::Count_) {
        return program_interrupt(s, env, pc, kEsrPil);
    }
    if (d.privileged()) {
        return d.stop;
    }
    s.pc = next;
    const auto return_to = [&](uint32_t at, uint32_t msr) {
        write_msr(s, env, msr);
        s.pc = at & ~3u;
    };
    switch (in.op) {
        case Op::Mtmsr:
            write_msr(s, env, s.gpr[in.d]);
            if (s.msr & kMsrWe) {
                return Stop{StopKind::Sleep, next, 0};
            }
            break;
        case Op::Rfi: return_to(s.srr0, s.srr1); break;
        case Op::Rfci: return_to(s.csrr0, s.csrr1); break;
        case Op::Rfdi: return_to(s.dsrr0, s.dsrr1); break;
        case Op::Rfmci: return_to(s.mcsrr0, s.mcsrr1); break;
        case Op::Tlbwe: tlb_write(s, env); break;
        case Op::Tlbre: tlb_read(s); break;
        case Op::Tlbsx: tlb_search(s, d.add(semantics::base(d, in), d.gpr(in.b))); break;
        case Op::Tlbivax: tlb_invalidate(s, env, d.add(semantics::base(d, in), d.gpr(in.b))); break;
        case Op::Tlbsync: break;
        case Op::Illegal: case Op::Count_: case Op::Sc: case Op::Wait: case Op::Addi: case Op::Addis: case Op::Addic:
        case Op::AddicRc: case Op::Subfic: case Op::Mulli: case Op::Add: case Op::Addc: case Op::Adde:
        case Op::Addme: case Op::Addze: case Op::Subf: case Op::Subfc: case Op::Subfe: case Op::Subfme:
        case Op::Subfze: case Op::Neg: case Op::Mullw: case Op::Mulhw: case Op::Mulhwu: case Op::Divw:
        case Op::Divwu: case Op::AndiRc: case Op::AndisRc: case Op::Ori: case Op::Oris: case Op::Xori:
        case Op::Xoris: case Op::And: case Op::Andc: case Op::Or: case Op::Orc: case Op::Xor: case Op::Nand:
        case Op::Nor: case Op::Eqv: case Op::Extsb: case Op::Extsh: case Op::Cntlzw: case Op::Rlwinm: case Op::Rlwnm:
        case Op::Rlwimi: case Op::Slw: case Op::Srw: case Op::Sraw: case Op::Srawi: case Op::Cmp: case Op::Cmpi:
        case Op::Cmpl: case Op::Cmpli: case Op::B: case Op::Bc: case Op::Bclr: case Op::Bcctr: case Op::Mcrf:
        case Op::Crand: case Op::Crandc: case Op::Creqv: case Op::Crnand: case Op::Crnor: case Op::Cror:
        case Op::Crorc: case Op::Crxor: case Op::Mfcr: case Op::Mtcrf: case Op::Mcrxr: case Op::Isel: case Op::Lbz:
        case Op::Lbzu: case Op::Lbzx: case Op::Lbzux: case Op::Lhz: case Op::Lhzu: case Op::Lhzx: case Op::Lhzux:
        case Op::Lha: case Op::Lhau: case Op::Lhax: case Op::Lhaux: case Op::Lwz: case Op::Lwzu: case Op::Lwzx:
        case Op::Lwzux: case Op::Stb: case Op::Stbu: case Op::Stbx: case Op::Stbux: case Op::Sth: case Op::Sthu:
        case Op::Sthx: case Op::Sthux: case Op::Stw: case Op::Stwu: case Op::Stwx: case Op::Stwux: case Op::Lhbrx:
        case Op::Lwbrx: case Op::Sthbrx: case Op::Stwbrx: case Op::Lmw: case Op::Stmw: case Op::Lwarx:
        case Op::StwcxRc: case Op::Tw: case Op::Twi: case Op::Mfspr: case Op::Mtspr: case Op::Mfmsr: case Op::Wrtee:
        case Op::Wrteei: case Op::Isync: case Op::Msync: case Op::Mbar: case Op::CacheNop: case Op::Dcbz:
        case Op::Efsadd: case Op::Efssub: case Op::Efsmul: case Op::Efsdiv: case Op::Efsabs: case Op::Efsnabs:
        case Op::Efsneg: case Op::Efscmpgt: case Op::Efscmplt: case Op::Efscmpeq: case Op::Efststgt:
        case Op::Efststlt: case Op::Efststeq: case Op::Efscfsi: case Op::Efscfui: case Op::Efscfsf: case Op::Efscfuf:
        case Op::Efsctsi: case Op::Efsctui: case Op::Efsctsiz: case Op::Efsctuiz: case Op::Efsctsf: case Op::Efsctuf:
            break;  // done above
    }
    return Stop{};
}

// ---------------------------------------------------------------------------------------------- run_core

// The interrupt the core takes now, if any, in priority order: critical input, external input, decrementer.
// True when an interrupt would be taken now (the wait state ends on one).
template <class Env>
inline bool interrupt_ready(const CpuState& s, const Env& env) {
    return ((s.msr & kMsrCe) && env.critical_pending()) ||
           ((s.msr & kMsrEe) && (env.external_pending() || ((s.tsr & kTsrDis) && (s.tcr & kTcrDie))));
}

// An interrupt's entry costs one cycle (as does the instruction that raised a synchronous one).
template <class Env>
[[gnu::always_inline]] inline bool take_pending_interrupt(CpuState& s, Env& env, Stop* stop) {
    if (!interrupt_ready(s, env)) {
        return false;
    }
    s.cycles += 1;
    if ((s.msr & kMsrCe) && env.critical_pending()) {
        *stop = enter_interrupt(s, env, Vector::CriticalInput, s.pc);
        return true;
    }
    if (s.msr & kMsrEe) {
        if (env.external_pending()) {
            *stop = enter_interrupt(s, env, Vector::ExternalInput, s.pc);
            return true;
        }
        if ((s.tsr & kTsrDis) && (s.tcr & kTcrDie)) {
            *stop = enter_interrupt(s, env, Vector::Decrementer, s.pc);
            return true;
        }
    }
    return false;
}

// The loop every engine shares: the cycle limit, the decrementer, interrupts, pc watches, then one instruction from
// `next_insn(s, pc, &insn)` (which returns a Fault for an instruction it could not fetch).
template <class Env, class NextInsn>
inline Stop run_core(CpuState& s, Env& env, NextInsn&& next_insn) {
    for (;;) {
        if (s.cycles >= s.timer_event) {
            timer_expired(s);
        }
        if (s.cycles >= env.cycle_limit()) {
            return Stop{StopKind::Limit, s.pc, 0};
        }

        Stop stop;
        if (take_pending_interrupt(s, env, &stop)) {
            if (stop.kind != StopKind::None) {
                return stop;
            }
            continue;
        }

        if (env.watching() && int64_t(s.pc) != s.skip_watch_pc && env.pc_watched(s.pc)) {
            return Stop{StopKind::Watch, s.pc, 0};
        }
        s.skip_watch_pc = -1;

        Insn in;
        const Fault fault = next_insn(s.pc, &in);
        if (fault != Fault::None) [[unlikely]] {
            s.cycles += 1;
            stop = fetch_fault(s, env, fault, s.pc);
        } else {
            stop = execute_insn(s, env, in);
        }
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

// The interpreter: decodes every instruction as it runs it.
template <class Env>
inline Stop interpret(CpuState& s, Env& env) {
    return run_core(s, env, [&env](uint32_t pc, Insn* in) {
        uint32_t word = 0;
        const Fault f = env.fetch(pc, &word);
        if (f == Fault::None) {
            *in = decode(word);
        }
        return f;
    });
}

// The state after a reset: supervisor, interrupts off, the boot page mapped, pc at the reset vector 0xFFFFFFFC.
inline void reset_core(CpuState& s) {
    s = CpuState{};
    mmu_reset(s);
    s.pc = 0xFFFFFFFC;
}

}  // namespace sim::e200
