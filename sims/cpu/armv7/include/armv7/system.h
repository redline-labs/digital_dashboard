// The core around its instructions: the condition codes, writes of the PC and the CPSR, the exceptions, CP15 and the
// gate before the VFP. Everything is a template over the environment (cpu.h says what that provides).
#pragma once

#include <bit>
#include <cstdint>

#include "armv7/cpu_state.h"
#include "armv7/mmu.h"
#include "common/model_gap.h"

namespace sim::armv7 {

// The model gaps the core can report, each once per run.
namespace detail_gap {
inline sim::model_gap::Once<1> big_endian;
inline sim::model_gap::Once<1> big_endian_exceptions;
inline sim::model_gap::Once<4096> cp15_read;
inline sim::model_gap::Once<4096> cp15_write;
}  // namespace detail_gap

// ------------------------------------------------------------------------------------------------- helpers

inline bool condition_passed(uint32_t cpsr, uint32_t cond) {
    const bool n = (cpsr & kCpsrN) != 0;
    const bool z = (cpsr & kCpsrZ) != 0;
    const bool c = (cpsr & kCpsrC) != 0;
    const bool v = (cpsr & kCpsrV) != 0;
    bool r = true;
    switch (cond >> 1) {
        case 0: r = z; break;
        case 1: r = c; break;
        case 2: r = n; break;
        case 3: r = v; break;
        case 4: r = c && !z; break;
        case 5: r = n == v; break;
        case 6: r = !z && n == v; break;
        default: return true;  // AL, and the unconditional space
    }
    return (cond & 1) ? !r : r;
}

inline uint32_t neg32(uint32_t v) {
    return v ^ 0x80000000u;
}
inline uint64_t neg64(uint64_t v) {
    return v ^ 0x8000000000000000ull;
}

inline int32_t sext(uint32_t v, unsigned bits) {
    const unsigned shift = 32 - bits;
    return std::bit_cast<int32_t>(v << shift) >> shift;
}

// ITAdvance (A7.3.3 ... A2.5.2).
inline void it_advance(CpuState& s) {
    const uint32_t it = s.itstate();
    s.set_itstate((it & 7) == 0 ? 0 : (it & 0xE0) | ((it << 1) & 0x1F));
}

// ---------------------------------------------------------------------------------------- PC and the CPSR

inline void branch_write_pc(CpuState& s, uint32_t addr) {
    s.pc = s.thumb() ? addr & ~1u : addr & ~3u;
}

// BXWritePC: bit 0 selects the instruction set.
inline void bx_write_pc(CpuState& s, uint32_t addr) {
    if (addr & 1) {
        s.cpsr |= kCpsrT;
        s.pc = addr & ~1u;
    } else {
        s.cpsr &= ~kCpsrT;
        s.pc = addr & ~3u;  // bit 1 set is UNPREDICTABLE: the A9 ignores it
    }
}

// Changes the mode field, moving the banked registers.
template <class Env>
inline void set_mode(CpuState& s, Env& env, uint32_t mode) {
    const uint32_t old = s.mode();
    if (old == mode) {
        return;
    }
    switch_bank(s, old, mode);
    s.cpsr = (s.cpsr & ~kCpsrMode) | mode;
    env.privilege_changed();
}

// CPSRWriteByInstr (B1.3.3): what MSR and the exception returns may write. `exception_return` lets the execution
// state bits (IT, T) through, as only an exception return may.
template <class Env>
inline void write_cpsr(CpuState& s, Env& env, uint32_t value, uint32_t mask, bool exception_return) {
    const bool privileged = s.privileged();
    uint32_t keep = 0xFFFFFFFF;
    uint32_t next = s.cpsr;
    if (mask & 8) {  // f: N Z C V Q, and IT[1:0]/J only on an exception return
        const uint32_t m = exception_return ? 0xFF000000u : 0xF8000000u;
        next = (next & ~m) | (value & m);
    }
    if (mask & 4) {  // s: GE
        next = (next & ~0x000F0000u) | (value & 0x000F0000u);
    }
    if ((mask & 2) && (privileged || exception_return)) {  // x: E, A (and IT[7:2] on a return)
        uint32_t m = 0x00000300u;
        if (exception_return) {
            m |= 0x0000FC00u;
        }
        next = (next & ~m) | (value & m);
    } else if (mask & 2) {
        next = (next & ~kCpsrE) | (value & kCpsrE);  // SETEND-equivalent: E is writable from User
    }
    if ((mask & 1) && (privileged || exception_return)) {  // c: I F (T on a return), mode
        uint32_t m = kCpsrI | kCpsrF;
        if (exception_return) {
            m |= kCpsrT;
        }
        next = (next & ~m) | (value & m);
        const uint32_t mode = value & kCpsrMode;
        if (valid_mode(mode) && mode != s.mode()) {
            keep = next;
            switch_bank(s, s.mode(), mode);
            next = (keep & ~kCpsrMode) | mode;
            s.cpsr = next;
            env.privilege_changed();
            return;
        }
    }
    s.cpsr = next;
}

// SUBS PC, LR and its like: CPSR = SPSR, then the branch in the state that restores. False where there is no SPSR (User and
// System), which is UNPREDICTABLE, and refused.
template <class Env>
inline bool exception_return(CpuState& s, Env& env, uint32_t target) {
    if (!s.has_spsr()) {
        return false;
    }
    write_cpsr(s, env, s.current_spsr(), 0xF, true);
    env.exclusive_clear();
    branch_write_pc(s, target);
    return true;
}

// ---------------------------------------------------------------------------------------------- exceptions

// TakeException: enters `v` with LR = `lr` and SPSR = `spsr`.
template <class Env>
inline Stop take_exception(CpuState& s, Env& env, Vector v, uint32_t lr, uint32_t spsr) {
    uint32_t mode = uint32_t(Mode::Svc);
    uint32_t mask = kCpsrI;
    switch (v) {
        case Vector::Reset: mode = uint32_t(Mode::Svc); mask = kCpsrI | kCpsrF | kCpsrA; break;
        case Vector::Undefined: mode = uint32_t(Mode::Und); break;
        case Vector::Svc: mode = uint32_t(Mode::Svc); break;
        case Vector::PrefetchAbort: mode = uint32_t(Mode::Abt); mask = kCpsrI | kCpsrA; break;
        case Vector::DataAbort: mode = uint32_t(Mode::Abt); mask = kCpsrI | kCpsrA; break;
        case Vector::Irq: mode = uint32_t(Mode::Irq); mask = kCpsrI | kCpsrA; break;
        case Vector::Fiq: mode = uint32_t(Mode::Fiq); mask = kCpsrI | kCpsrF | kCpsrA; break;
    }
    const uint32_t from = s.pc;
    switch_bank(s, s.mode(), mode);
    uint32_t cpsr = (spsr & ~(kCpsrMode | kCpsrIt | kCpsrT | kCpsrE)) | mode | mask;
    if (s.cp15.sctlr & kSctlrTe) {
        cpsr |= kCpsrT;
    }
    s.cpsr = cpsr;
    s.spsr[size_t(bank_of(mode))] = spsr;
    s.r[14] = lr;
    const uint32_t base = (s.cp15.sctlr & kSctlrV) ? 0xFFFF0000u : (s.cp15.vbar & 0xFFFFFFE0u);
    s.pc = base + uint32_t(v);
    env.privilege_changed();
    return env.on_exception(v, from);
}

// The SMC instruction: Monitor mode at MVBAR + 8.
template <class Env>
inline Stop take_smc(CpuState& s, Env& env, uint32_t lr, uint32_t spsr) {
    const uint32_t mode = uint32_t(Mode::Mon);
    const uint32_t from = s.pc;
    switch_bank(s, s.mode(), mode);
    uint32_t cpsr = (spsr & ~(kCpsrMode | kCpsrIt | kCpsrT | kCpsrE)) | mode | kCpsrI | kCpsrF | kCpsrA;
    if (s.cp15.sctlr & kSctlrTe) {
        cpsr |= kCpsrT;
    }
    s.cpsr = cpsr;
    s.spsr[size_t(Bank::Mon)] = spsr;
    s.r[14] = lr;
    s.pc = (s.cp15.mvbar & 0xFFFFFFE0u) + 0x08;
    env.privilege_changed();
    return env.on_exception(Vector::Svc, from);
}

// The DFSR/IFSR value of a fault: FS[3:0] in 3:0, FS[4] in bit 10, the domain in 7:4, WnR in 11.
inline uint32_t fault_status(Fault f, bool write) {
    return (uint32_t(f.status) & 0xF) | ((uint32_t(f.status) & 0x10) << 6) | (uint32_t(f.domain) << 4) |
           (write ? 0x800u : 0u);
}

template <class Env>
inline Stop data_abort(CpuState& s, Env& env, Fault f, uint32_t va, bool write, uint32_t insn_pc, uint32_t spsr) {
    s.cp15.dfsr = fault_status(f, write);
    s.cp15.dfar = va;
    return take_exception(s, env, Vector::DataAbort, insn_pc + 8, spsr);
}

template <class Env>
inline Stop prefetch_abort(CpuState& s, Env& env, Fault f, uint32_t va, uint32_t insn_pc, uint32_t spsr) {
    s.cp15.ifsr = fault_status(f, false);
    s.cp15.ifar = va;
    return take_exception(s, env, Vector::PrefetchAbort, insn_pc + 4, spsr);
}

template <class Env>
inline Stop undefined_insn(CpuState& s, Env& env, uint32_t insn_pc, bool thumb, uint32_t spsr) {
    return take_exception(s, env, Vector::Undefined, insn_pc + (thumb ? 2 : 4), spsr);
}

// ---------------------------------------------------------------------------------------------------- CP15

// The CP15 register a coprocessor instruction names: opc1 | crn << 4 | crm << 8 | opc2 << 12 (Insn::imm, low 16 bits).
constexpr uint32_t cp15(uint32_t opc1, uint32_t crn, uint32_t crm, uint32_t opc2) {
    return opc1 | (crn << 4) | (crm << 8) | (opc2 << 12);
}

inline uint32_t ccsidr(const CpuState& s) {
    return (s.cp15.csselr & 1) ? kCcsidrInsn : kCcsidrData;
}

// MRC p15. False: UNDEFINED (only what User mode may not read; an unknown register is a model gap that reads 0).
template <class Env>
inline bool cp15_read(CpuState& s, Env& env, uint32_t reg, uint32_t* v) {
    (void)env;
    const bool user = !s.privileged();
    if (user) {
        switch (reg) {
            case cp15(0, 13, 0, 2): *v = s.cp15.tpidrurw; return true;
            case cp15(0, 13, 0, 3): *v = s.cp15.tpidruro; return true;
            default: return false;
        }
    }
    switch (reg) {
        case cp15(0, 0, 0, 0): *v = kMidr; return true;
        case cp15(0, 0, 0, 1): *v = kCtr; return true;
        case cp15(0, 0, 0, 2): *v = 0; return true;        // TCMTR
        case cp15(0, 0, 0, 3): *v = 0; return true;        // TLBTR: unified
        case cp15(0, 0, 0, 5): *v = s.mpidr; return true;
        case cp15(0, 0, 1, 0): *v = 0x00001031; return true;  // ID_PFR0
        case cp15(0, 0, 1, 1): *v = 0x00000011; return true;  // ID_PFR1
        case cp15(0, 0, 1, 2): *v = 0x00010444; return true;  // ID_DFR0
        case cp15(0, 0, 1, 3): *v = 0; return true;
        case cp15(0, 0, 1, 4): *v = 0x00100103; return true;  // ID_MMFR0
        case cp15(0, 0, 1, 5): *v = 0x20000000; return true;
        case cp15(0, 0, 1, 6): *v = 0x01230000; return true;
        case cp15(0, 0, 1, 7): *v = 0x00102111; return true;
        case cp15(0, 0, 2, 0): *v = 0x00101111; return true;  // ID_ISAR0 (no divide)
        case cp15(0, 0, 2, 1): *v = 0x13112111; return true;
        case cp15(0, 0, 2, 2): *v = 0x21232041; return true;
        case cp15(0, 0, 2, 3): *v = 0x11112131; return true;
        case cp15(0, 0, 2, 4): *v = 0x00011142; return true;
        case cp15(0, 0, 2, 5): *v = 0; return true;
        case cp15(1, 0, 0, 0): *v = ccsidr(s); return true;
        case cp15(1, 0, 0, 1): *v = kClidr; return true;
        case cp15(1, 0, 0, 7): *v = 0; return true;           // AIDR
        case cp15(2, 0, 0, 0): *v = s.cp15.csselr; return true;
        case cp15(0, 1, 0, 0): *v = s.cp15.sctlr; return true;
        case cp15(0, 1, 0, 1): *v = s.cp15.actlr; return true;
        case cp15(0, 1, 0, 2): *v = s.cp15.cpacr; return true;
        case cp15(0, 1, 1, 0): *v = s.cp15.scr; return true;
        case cp15(0, 1, 1, 1): *v = 0; return true;            // SDER
        case cp15(0, 1, 1, 2): *v = s.cp15.nsacr; return true;
        case cp15(0, 2, 0, 0): *v = s.cp15.ttbr0; return true;
        case cp15(0, 2, 0, 1): *v = s.cp15.ttbr1; return true;
        case cp15(0, 2, 0, 2): *v = s.cp15.ttbcr; return true;
        case cp15(0, 3, 0, 0): *v = s.cp15.dacr; return true;
        case cp15(0, 5, 0, 0): *v = s.cp15.dfsr; return true;
        case cp15(0, 5, 0, 1): *v = s.cp15.ifsr; return true;
        case cp15(0, 5, 1, 0): *v = s.cp15.adfsr; return true;
        case cp15(0, 5, 1, 1): *v = s.cp15.aifsr; return true;
        case cp15(0, 6, 0, 0): *v = s.cp15.dfar; return true;
        case cp15(0, 6, 0, 2): *v = s.cp15.ifar; return true;
        case cp15(0, 7, 4, 0): *v = s.cp15.par; return true;
        case cp15(0, 9, 12, 0): case cp15(0, 9, 12, 1): case cp15(0, 9, 12, 2): case cp15(0, 9, 12, 3):
        case cp15(0, 9, 12, 5): case cp15(0, 9, 13, 0): case cp15(0, 9, 13, 1): case cp15(0, 9, 13, 2):
        case cp15(0, 9, 14, 0): case cp15(0, 9, 14, 1): case cp15(0, 9, 14, 2):
            *v = 0;  // the performance monitors: not counting
            return true;
        case cp15(0, 10, 0, 0): *v = s.cp15.tlb_lockdown; return true;
        case cp15(0, 10, 2, 0): *v = s.cp15.prrr; return true;
        case cp15(0, 10, 2, 1): *v = s.cp15.nmrr; return true;
        case cp15(0, 12, 0, 0): *v = s.cp15.vbar; return true;
        case cp15(0, 12, 0, 1): *v = s.cp15.mvbar; return true;
        case cp15(0, 12, 1, 0): *v = 0; return true;            // ISR (filled by the run loop's view; reads idle)
        case cp15(0, 13, 0, 0): *v = 0; return true;            // FCSEIDR
        case cp15(0, 13, 0, 1): *v = s.cp15.contextidr; return true;
        case cp15(0, 13, 0, 2): *v = s.cp15.tpidrurw; return true;
        case cp15(0, 13, 0, 3): *v = s.cp15.tpidruro; return true;
        case cp15(0, 13, 0, 4): *v = s.cp15.tpidrprw; return true;
        case cp15(0, 15, 0, 0): *v = s.cp15.power; return true;
        case cp15(0, 15, 0, 1): *v = s.cp15.diag; return true;
        case cp15(4, 15, 0, 0): *v = s.cbar; return true;
        default:
            sim::model_gap::warn(detail_gap::cp15_read, reg % 4096, "armv7: MRC p15, {}, c{}, c{}, {} is not modelled; reads 0",
                                 reg & 0xF, (reg >> 4) & 0xF, (reg >> 8) & 0xF, (reg >> 12) & 0xF);
            *v = 0;
            return true;
    }
}

// ATS1C**: the address translation operations, into PAR.
template <class Env>
inline void cp15_translate(CpuState& s, Env& env, uint32_t va, Access access, bool user) {
    Translation t;
    const Fault f = translate(s, va, access, user, [&env](uint32_t pa, uint32_t* v) { return env.read_phys(pa, v); }, &t);
    if (f) {
        s.cp15.par = 1 | ((uint32_t(f.status) & 0x1F) << 1);
    } else {
        s.cp15.par = (t.pa & 0xFFFFF000u);
    }
}

// MCR p15. False: UNDEFINED.
template <class Env>
inline bool cp15_write(CpuState& s, Env& env, uint32_t reg, uint32_t v) {
    if (!s.privileged()) {
        switch (reg) {
            case cp15(0, 13, 0, 2): s.cp15.tpidrurw = v; return true;
            case cp15(0, 7, 5, 4): case cp15(0, 7, 10, 4): case cp15(0, 7, 10, 5): return true;  // barriers
            default: return false;
        }
    }
    switch (reg) {
        case cp15(2, 0, 0, 0): s.cp15.csselr = v & 0xF; return true;
        case cp15(0, 1, 0, 0): {
            const uint32_t old = s.cp15.sctlr;
            s.cp15.sctlr = v;
            if (((old ^ v) & (kSctlrM | kSctlrAfe | kSctlrTre)) != 0) {
                env.translation_changed(false);
            }
            if (v & kSctlrEe) {
                sim::model_gap::warn(detail_gap::big_endian_exceptions, "armv7: SCTLR.EE (big-endian exceptions) is not modelled");
            }
            return true;
        }
        case cp15(0, 1, 0, 1): s.cp15.actlr = v; return true;
        case cp15(0, 1, 0, 2): s.cp15.cpacr = v & 0x00F00000u; return true;  // cp10/cp11 access only
        case cp15(0, 1, 1, 0): s.cp15.scr = v; return true;
        case cp15(0, 1, 1, 1): return true;
        case cp15(0, 1, 1, 2): s.cp15.nsacr = v; return true;
        case cp15(0, 2, 0, 0): s.cp15.ttbr0 = v; env.translation_changed(false); return true;
        case cp15(0, 2, 0, 1): s.cp15.ttbr1 = v; env.translation_changed(false); return true;
        case cp15(0, 2, 0, 2): s.cp15.ttbcr = v & 0x37; env.translation_changed(false); return true;
        case cp15(0, 3, 0, 0): s.cp15.dacr = v; env.translation_changed(false); return true;
        case cp15(0, 5, 0, 0): s.cp15.dfsr = v; return true;
        case cp15(0, 5, 0, 1): s.cp15.ifsr = v; return true;
        case cp15(0, 5, 1, 0): s.cp15.adfsr = v; return true;
        case cp15(0, 5, 1, 1): s.cp15.aifsr = v; return true;
        case cp15(0, 6, 0, 0): s.cp15.dfar = v; return true;
        case cp15(0, 6, 0, 2): s.cp15.ifar = v; return true;
        case cp15(0, 7, 4, 0): s.cp15.par = v; return true;
        // instruction cache and branch predictor maintenance: decoded code may be stale
        case cp15(0, 7, 1, 0): case cp15(0, 7, 5, 0): case cp15(0, 7, 5, 1):
            env.code_changed();
            return true;
        case cp15(0, 7, 1, 6): case cp15(0, 7, 5, 6): case cp15(0, 7, 5, 7):
        // data cache maintenance and the CP15 barriers: there is no cache, so nothing to do
        case cp15(0, 7, 6, 1): case cp15(0, 7, 6, 2): case cp15(0, 7, 10, 1): case cp15(0, 7, 10, 2):
        case cp15(0, 7, 11, 1): case cp15(0, 7, 14, 1): case cp15(0, 7, 14, 2): case cp15(0, 7, 5, 4):
        case cp15(0, 7, 10, 4): case cp15(0, 7, 10, 5):
            return true;
        case cp15(0, 7, 8, 0): cp15_translate(s, env, v, Access::Read, false); return true;
        case cp15(0, 7, 8, 1): cp15_translate(s, env, v, Access::Write, false); return true;
        case cp15(0, 7, 8, 2): cp15_translate(s, env, v, Access::Read, true); return true;
        case cp15(0, 7, 8, 3): cp15_translate(s, env, v, Access::Write, true); return true;
        // TLB maintenance: the inner-shareable forms reach every core
        case cp15(0, 8, 3, 0): case cp15(0, 8, 3, 1): case cp15(0, 8, 3, 2): case cp15(0, 8, 3, 3):
            env.translation_changed(true);
            return true;
        case cp15(0, 8, 5, 0): case cp15(0, 8, 5, 1): case cp15(0, 8, 5, 2): case cp15(0, 8, 6, 0):
        case cp15(0, 8, 6, 1): case cp15(0, 8, 6, 2): case cp15(0, 8, 7, 0): case cp15(0, 8, 7, 1):
        case cp15(0, 8, 7, 2): case cp15(0, 8, 7, 3):
            env.translation_changed(false);
            return true;
        case cp15(0, 9, 12, 0): case cp15(0, 9, 12, 1): case cp15(0, 9, 12, 2): case cp15(0, 9, 12, 3):
        case cp15(0, 9, 12, 5): case cp15(0, 9, 13, 0): case cp15(0, 9, 13, 1): case cp15(0, 9, 13, 2):
        case cp15(0, 9, 14, 0): case cp15(0, 9, 14, 1): case cp15(0, 9, 14, 2):
            return true;  // the performance monitors
        case cp15(0, 10, 0, 0): s.cp15.tlb_lockdown = v; return true;
        case cp15(0, 10, 2, 0): s.cp15.prrr = v; env.translation_changed(false); return true;
        case cp15(0, 10, 2, 1): s.cp15.nmrr = v; env.translation_changed(false); return true;
        case cp15(0, 12, 0, 0): s.cp15.vbar = v & 0xFFFFFFE0u; return true;
        case cp15(0, 12, 0, 1): s.cp15.mvbar = v & 0xFFFFFFE0u; return true;
        case cp15(0, 13, 0, 0): return true;
        case cp15(0, 13, 0, 1): s.cp15.contextidr = v; env.translation_changed(false); return true;
        case cp15(0, 13, 0, 2): s.cp15.tpidrurw = v; return true;
        case cp15(0, 13, 0, 3): s.cp15.tpidruro = v; return true;
        case cp15(0, 13, 0, 4): s.cp15.tpidrprw = v; return true;
        case cp15(0, 15, 0, 0): s.cp15.power = v; return true;
        case cp15(0, 15, 0, 1): s.cp15.diag = v; return true;
        default:
            sim::model_gap::warn(detail_gap::cp15_write, reg % 4096, "armv7: MCR p15, {}, c{}, c{}, {} is not modelled; ignored",
                                 reg & 0xF, (reg >> 4) & 0xF, (reg >> 8) & 0xF, (reg >> 12) & 0xF);
            return true;
    }
}

// --------------------------------------------------------------------------------------------- the VFP gate

// Whether a VFP/NEON instruction may execute now: CPACR grants cp10/cp11 to this privilege and FPEXC.EN is set.
// `system_register`: VMRS/VMSR of FPSID/FPEXC/MVFR*, which privileged code reaches with EN clear.
inline bool vfp_enabled(const CpuState& s, bool system_register) {
    const uint32_t access = (s.cp15.cpacr >> 20) & 3;
    const bool granted = access == 3 || (access == 1 && s.privileged());
    if (!granted) {
        return false;
    }
    if (system_register && s.privileged()) {
        return true;
    }
    return (s.fpexc & kFpexcEn) != 0;
}

}  // namespace sim::armv7
