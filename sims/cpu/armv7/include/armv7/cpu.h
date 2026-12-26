// The Cortex-A9 core: the semantics of every instruction (execute_insn), exceptions, CP15, and the run loop every
// engine shares (run_core).
//
// The environment is a template parameter, so memory accesses inline and the loop has no virtual calls. It provides
// (duck-typed):
//
//   Fault fetch16(uint32_t va, uint16_t* hw)        an instruction halfword through the MMU (execute permission)
//   Fault fetch32(uint32_t va, uint32_t* word)      an aligned ARM instruction word
//   Fault load(uint32_t va, unsigned size, uint32_t* v, bool user)    1, 2 or 4 bytes, little-endian; `user`: with
//   Fault store(uint32_t va, unsigned size, uint32_t v, bool user)    PL0's permissions (LDRT and friends). An
//                                                   unaligned access is the environment's to split; it returns an
//                                                   alignment fault for one to Device or Strongly-ordered memory.
//   Fault exclusive_mark(uint32_t va, unsigned size)          LDREX: set this core's monitors on the address
//   Fault exclusive_check(uint32_t va, unsigned size, bool* pass)   STREX: whether the monitors still hold it (they
//                                                   are cleared either way)
//   void  exclusive_clear()                         CLREX, and an exception return
//   bool  read_phys(uint32_t pa, uint32_t* v)       a translation table walk's word read (false: nothing there)
//   void  translation_changed(bool broadcast)       the TLB was invalidated, or the translation regime changed;
//                                                   `broadcast`: an inner-shareable operation (every core)
//   void  privilege_changed()                       the CPSR's mode changed (the software TLB set to use may differ)
//   void  code_changed()                            an instruction-cache invalidate (decoded code may be stale)
//   void  send_event()                              SEV: every core's event register
//   uint64_t cycle_limit() const                    run until CpuState::cycles reaches it (re-read every instruction)
//   bool  irq_pending() const, fiq_pending() const  this core's interrupt inputs (from the GIC)
//   bool  watching() const, pc_watched(uint32_t) const
//   Stop  on_exception(Vector, uint32_t pc)         told before every exception is taken; a Stop other than None ends
//                                                   the run after the entry (the debugger's catch)
//
// Timing: one cycle per instruction, whatever it does (an LDM of sixteen registers included). Nothing in this core
// counts time: the A9's timers are the MPCore's, outside it.
//
// Semantics follow the ARMv7-A/R Architecture Reference Manual (DDI 0406C) pseudocode; where it leaves a choice
// (UNPREDICTABLE), this does what the A9 is documented or observed to do, and otherwise the obvious thing.
#pragma once

#include <bit>
#include <cstdint>

#include "armv7/cpu_state.h"
#include "armv7/fp.h"
#include "armv7/isa.h"
#include "armv7/mmu.h"
#include "armv7/neon.h"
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

struct ShiftResult {
    uint32_t value;
    bool carry;
};

// Shift_C (A8.4.3). `amount` is the shift amount after decoding (0-255 for a register shift).
inline ShiftResult shift_c(uint32_t v, unsigned type, uint32_t amount, bool carry_in) {
    if (amount == 0 && type != kRrx) {
        return {v, carry_in};
    }
    switch (type) {
        case kLsl:
            if (amount < 32) return {v << amount, ((v >> (32 - amount)) & 1) != 0};
            if (amount == 32) return {0, (v & 1) != 0};
            return {0, false};
        case kLsr:
            if (amount < 32) return {v >> amount, ((v >> (amount - 1)) & 1) != 0};
            if (amount == 32) return {0, (v >> 31) != 0};
            return {0, false};
        case kAsr: {
            const auto sv = std::bit_cast<int32_t>(v);
            if (amount < 32) {
                return {std::bit_cast<uint32_t>(sv >> amount), ((v >> (amount - 1)) & 1) != 0};
            }
            const bool sign = (v >> 31) != 0;
            return {sign ? 0xFFFFFFFFu : 0u, sign};
        }
        case kRor: {
            const unsigned n = amount & 31;
            const uint32_t r = n == 0 ? v : (v >> n) | (v << (32 - n));
            return {r, (r >> 31) != 0};
        }
        default:  // RRX
            return {(v >> 1) | (carry_in ? 0x80000000u : 0u), (v & 1) != 0};
    }
}

struct AddResult {
    uint32_t value;
    bool carry;
    bool overflow;
};

inline AddResult add_with_carry(uint32_t x, uint32_t y, bool carry_in) {
    const uint64_t unsigned_sum = uint64_t(x) + uint64_t(y) + (carry_in ? 1 : 0);
    const int64_t signed_sum = int64_t(std::bit_cast<int32_t>(x)) + int64_t(std::bit_cast<int32_t>(y)) + (carry_in ? 1 : 0);
    const auto result = static_cast<uint32_t>(unsigned_sum);
    return {result, (unsigned_sum >> 32) != 0, int64_t(std::bit_cast<int32_t>(result)) != signed_sum};
}

inline uint32_t neg32(uint32_t v) {
    return v ^ 0x80000000u;
}
inline uint64_t neg64(uint64_t v) {
    return v ^ 0x8000000000000000ull;
}

inline uint32_t nzcv_of(uint32_t result, bool c, bool v) {
    return (result & kCpsrN) | (result == 0 ? kCpsrZ : 0) | (c ? kCpsrC : 0) | (v ? kCpsrV : 0);
}

// SignedSatQ / UnsignedSatQ to `bits` bits.
inline uint32_t signed_sat(int64_t v, unsigned bits, bool* saturated) {
    const int64_t hi = (int64_t(1) << (bits - 1)) - 1;
    const int64_t lo = -(int64_t(1) << (bits - 1));
    if (v > hi) {
        *saturated = true;
        return static_cast<uint32_t>(hi);
    }
    if (v < lo) {
        *saturated = true;
        return static_cast<uint32_t>(lo);
    }
    return static_cast<uint32_t>(v);
}
inline uint32_t unsigned_sat(int64_t v, unsigned bits, bool* saturated) {
    const int64_t hi = bits >= 32 ? int64_t(0xFFFFFFFF) : (int64_t(1) << bits) - 1;
    if (v > hi) {
        *saturated = true;
        return static_cast<uint32_t>(hi);
    }
    if (v < 0) {
        *saturated = true;
        return 0;
    }
    return static_cast<uint32_t>(v);
}

inline int32_t sext(uint32_t v, unsigned bits) {
    const unsigned shift = 32 - bits;
    return std::bit_cast<int32_t>(v << shift) >> shift;
}

inline uint32_t popcount(uint32_t v) {
    return static_cast<uint32_t>(std::popcount(v));
}

// ITAdvance (A7.3.3 ... A2.5.2).
inline void it_advance(CpuState& s) {
    const uint32_t it = s.itstate();
    s.set_itstate((it & 7) == 0 ? 0 : (it & 0xE0) | ((it << 1) & 0x1F));
}

// The PC's value as an operand: the instruction + 8 (ARM) or + 4 (Thumb).
inline uint32_t pc_read(uint32_t pc, bool thumb) {
    return pc + (thumb ? 4 : 8);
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

// ------------------------------------------------------------------------------------------- execute_insn

namespace detail {

template <class Env>
struct Exec {
    CpuState& s;
    Env& env;
    const Insn& in;
    uint32_t pc;        // this instruction's address
    bool thumb;
    bool in_it;         // it executes inside an IT block (flag-setting 16-bit forms do not set flags there)
    uint32_t spsr_now;  // the CPSR as an exception taken by this instruction saves it

    uint32_t reg(unsigned n) const {
        if (n == 15) {
            const uint32_t v = pc_read(pc, thumb);
            return in.has(flag::kAlignPc) ? v & ~3u : v;
        }
        return s.r[n];
    }

    bool set_flags() const {
        return in.has(flag::kS) || (in.has(flag::kSOutsideIt) && !in_it);
    }

    // operand 2 and its carry out
    ShiftResult operand2() const {
        const bool c = (s.cpsr & kCpsrC) != 0;
        if (in.has(flag::kImm)) {
            return {in.imm, in.has(flag::kImmCarry) ? (in.imm >> 31) != 0 : c};
        }
        if (in.has(flag::kRegShift)) {
            return shift_c(reg(in.rm), in.shift_type, s.r[in.ra] & 0xFF, c);
        }
        return shift_c(reg(in.rm), in.shift_type, in.shift_n, c);
    }

    void set_nzcv(uint32_t nzcv) {
        s.cpsr = (s.cpsr & ~kCpsrNzcv) | nzcv;
    }

    Stop undefined() {
        return undefined_insn(s, env, pc, thumb, spsr_now);
    }
    Stop abort(Fault f, uint32_t va, bool write) {
        return data_abort(s, env, f, va, write, pc, spsr_now);
    }

    // The result of a data-processing instruction, to Rd (and the PC rules when Rd is the PC).
    Stop write_result(uint32_t value, uint32_t nzcv, bool flags) {
        if (in.rd == 15) {
            if (flags || in.has(flag::kReturn)) {
                return exception_return(value);
            }
            if (thumb) {
                branch_write_pc(s, value);
            } else {
                bx_write_pc(s, value);
            }
            return {};
        }
        s.r[in.rd] = value;
        if (flags) {
            set_nzcv(nzcv);
        }
        return {};
    }

    // SUBS PC, LR and friends: CPSR = SPSR, then the branch in the restored state.
    Stop exception_return(uint32_t target) {
        if (!s.has_spsr()) {
            return undefined();  // UNPREDICTABLE in User/System: refuse
        }
        const uint32_t spsr = s.current_spsr();
        write_cpsr(s, env, spsr, 0xF, true);
        env.exclusive_clear();
        branch_write_pc(s, target);
        return {};
    }

    // ---- data processing

    struct Out {
        uint32_t value;
        uint32_t nzcv;
    };

    bool carry() const {
        return (s.cpsr & kCpsrC) != 0;
    }
    Out logical(uint32_t r, ShiftResult op2) const {
        return {r, nzcv_of(r, op2.carry, (s.cpsr & kCpsrV) != 0)};
    }
    static Out arith(AddResult x) {
        return {x.value, nzcv_of(x.value, x.carry, x.overflow)};
    }

    // f(Rn, operand 2) gives the result and the flags it would set. `test`: TST/TEQ/CMP/CMN, which only set flags.
    template <class F>
    Stop dp(bool test, F&& f) {
        const ShiftResult op2 = operand2();
        const Out o = f(reg(in.rn), op2);
        if (test) {
            set_nzcv(o.nzcv);
            return {};
        }
        return write_result(o.value, o.nzcv, set_flags());
    }

    // ---- loads and stores

    uint32_t offset() const {
        if (in.has(flag::kImm)) {
            return in.imm;
        }
        return shift_c(s.r[in.rm], in.shift_type, in.shift_n, (s.cpsr & kCpsrC) != 0).value;
    }

    struct Address {
        uint32_t address;
        uint32_t offset_address;
        bool writeback;
    };

    Address address() const {
        const uint32_t base = reg(in.rn);
        const uint32_t off = offset();
        const uint32_t offset_address = in.has(flag::kU) ? base + off : base - off;
        const bool p = in.has(flag::kP);
        return {p ? offset_address : base, offset_address, in.has(flag::kW) && in.rn != 15};
    }

    // Loads into Rt with the LDR family's PC rule.
    Stop load_to(unsigned rt, uint32_t value) {
        if (rt == 15) {
            bx_write_pc(s, value);
        } else {
            s.r[rt] = value;
        }
        return {};
    }

    Stop load_single(unsigned size, bool sign) {
        const Address a = address();
        const bool user = in.has(flag::kUser);
        if ((s.cp15.sctlr & kSctlrA) && (a.address & (size - 1)) != 0) {
            return abort({fs::kAlignment, 0}, a.address, false);
        }
        uint32_t v = 0;
        if (const Fault f = env.load(a.address, size, &v, user); f) {
            return abort(f, a.address, false);
        }
        if (sign) {
            v = std::bit_cast<uint32_t>(sext(v, 8 * size));
        }
        if (a.writeback) {
            s.r[in.rn] = a.offset_address;
        }
        return load_to(in.rd, v);
    }

    Stop store_single(unsigned size) {
        const Address a = address();
        const bool user = in.has(flag::kUser);
        if ((s.cp15.sctlr & kSctlrA) && (a.address & (size - 1)) != 0) {
            return abort({fs::kAlignment, 0}, a.address, true);
        }
        uint32_t v = reg(in.rd);
        if (in.rd == 15 && !thumb) {
            v = pc + 8;  // STR PC stores the instruction + 8 on the A9
        }
        if (const Fault f = env.store(a.address, size, v, user); f) {
            return abort(f, a.address, true);
        }
        if (a.writeback) {
            s.r[in.rn] = a.offset_address;
        }
        return {};
    }

    Stop load_dual() {
        const Address a = address();
        if ((a.address & 3) != 0) {
            return abort({fs::kAlignment, 0}, a.address, false);
        }
        uint32_t lo = 0;
        uint32_t hi = 0;
        if (const Fault f = env.load(a.address, 4, &lo, false); f) {
            return abort(f, a.address, false);
        }
        if (const Fault f = env.load(a.address + 4, 4, &hi, false); f) {
            return abort(f, a.address + 4, false);
        }
        if (a.writeback) {
            s.r[in.rn] = a.offset_address;
        }
        s.r[in.rd] = lo;
        s.r[in.ra] = hi;
        return {};
    }

    Stop store_dual() {
        const Address a = address();
        if ((a.address & 3) != 0) {
            return abort({fs::kAlignment, 0}, a.address, true);
        }
        if (const Fault f = env.store(a.address, 4, reg(in.rd), false); f) {
            return abort(f, a.address, true);
        }
        if (const Fault f = env.store(a.address + 4, 4, reg(in.ra), false); f) {
            return abort(f, a.address + 4, true);
        }
        if (a.writeback) {
            s.r[in.rn] = a.offset_address;
        }
        return {};
    }

    // LDM/STM and their user-bank and exception-return forms.
    Stop block_transfer(bool load) {
        const uint32_t count = popcount(in.reglist);
        const uint32_t base = s.r[in.rn];
        const bool p = in.has(flag::kP);
        const bool u = in.has(flag::kU);
        uint32_t addr = u ? (p ? base + 4 : base) : (p ? base - 4 * count : base - 4 * count + 4);
        const uint32_t new_base = u ? base + 4 * count : base - 4 * count;
        if ((addr & 3) != 0) {
            return abort({fs::kAlignment, 0}, addr, !load);
        }
        const bool user_bank = in.has(flag::kUser);
        const bool ret = in.has(flag::kReturn);
        if ((user_bank || ret) && !s.has_spsr() && ret) {
            return undefined();
        }
        if (!load) {
            for (unsigned i = 0; i < 16; ++i) {
                if ((in.reglist & (1u << i)) == 0) {
                    continue;
                }
                uint32_t v = 0;
                if (i == 15) {
                    v = pc + (thumb ? 4 : 8);
                } else if (user_bank) {
                    v = user_reg(s, i);
                } else {
                    v = s.r[i];
                }
                if (const Fault f = env.store(addr, 4, v, false); f) {
                    return abort(f, addr, true);
                }
                addr += 4;
            }
            if (in.has(flag::kW)) {
                s.r[in.rn] = new_base;
            }
            return {};
        }
        uint32_t values[16] = {};
        for (unsigned i = 0; i < 16; ++i) {
            if ((in.reglist & (1u << i)) == 0) {
                continue;
            }
            if (const Fault f = env.load(addr, 4, &values[i], false); f) {
                return abort(f, addr, false);
            }
            addr += 4;
        }
        if (in.has(flag::kW) && (in.reglist & (1u << in.rn)) == 0) {
            s.r[in.rn] = new_base;
        }
        for (unsigned i = 0; i < 15; ++i) {
            if ((in.reglist & (1u << i)) == 0) {
                continue;
            }
            if (user_bank) {
                set_user_reg(s, i, values[i]);
            } else {
                s.r[i] = values[i];
            }
        }
        if (in.reglist & 0x8000) {
            if (ret) {
                write_cpsr(s, env, s.current_spsr(), 0xF, true);
                env.exclusive_clear();
                branch_write_pc(s, values[15]);
            } else {
                bx_write_pc(s, values[15]);
            }
        }
        return {};
    }

    Stop load_exclusive(unsigned size) {
        const uint32_t a = s.r[in.rn] + in.imm;
        if ((a & (size - 1)) != 0) {
            return abort({fs::kAlignment, 0}, a, false);
        }
        uint32_t v = 0;
        if (const Fault f = env.load(a, size == 8 ? 4 : size, &v, false); f) {
            return abort(f, a, false);
        }
        uint32_t hi = 0;
        if (size == 8) {
            if (const Fault f = env.load(a + 4, 4, &hi, false); f) {
                return abort(f, a + 4, false);
            }
        }
        if (const Fault f = env.exclusive_mark(a, size); f) {
            return abort(f, a, false);
        }
        s.r[in.rd] = v;
        if (size == 8) {
            s.r[in.ra] = hi;
        }
        return {};
    }

    Stop store_exclusive(unsigned size) {
        const uint32_t a = s.r[in.rn] + in.imm;
        if ((a & (size - 1)) != 0) {
            return abort({fs::kAlignment, 0}, a, true);
        }
        bool pass = false;
        if (const Fault f = env.exclusive_check(a, size, &pass); f) {
            return abort(f, a, true);
        }
        if (pass) {
            if (const Fault f = env.store(a, size == 8 ? 4 : size, s.r[in.rm], false); f) {
                return abort(f, a, true);
            }
            if (size == 8) {
                if (const Fault f = env.store(a + 4, 4, s.r[in.ra], false); f) {
                    return abort(f, a + 4, true);
                }
            }
        }
        s.r[in.rd] = pass ? 0 : 1;
        if (!pass) {
            return Stop{StopKind::Yield, s.pc, 0};  // let the other core make the progress this one waits on
        }
        return {};
    }

    // ---- multiplies

    void set_nz(uint32_t r) {
        if (set_flags()) {
            s.cpsr = (s.cpsr & ~(kCpsrN | kCpsrZ)) | (r & kCpsrN) | (r == 0 ? kCpsrZ : 0);
        }
    }
    void set_nz64(uint64_t r) {
        if (set_flags()) {
            s.cpsr = (s.cpsr & ~(kCpsrN | kCpsrZ)) | (uint32_t(r >> 32) & kCpsrN) | (r == 0 ? kCpsrZ : 0);
        }
    }
    static int32_t half(uint32_t v, bool top) {
        return top ? sext(v >> 16, 16) : sext(v & 0xFFFF, 16);
    }
    // Rd = the low word of `r`; Q if it did not fit.
    void write_q(int64_t r) {
        s.r[in.rd] = static_cast<uint32_t>(r);
        if (r != int64_t(std::bit_cast<int32_t>(static_cast<uint32_t>(r)))) {
            s.cpsr |= kCpsrQ;
        }
    }
    // RdLo = ra, RdHi = rd
    void write64(uint64_t r) {
        s.r[in.ra] = uint32_t(r);
        s.r[in.rd] = uint32_t(r >> 32);
    }
    uint64_t acc64() const {
        return (uint64_t(s.r[in.rd]) << 32) | s.r[in.ra];
    }
    int32_t sn() const { return std::bit_cast<int32_t>(s.r[in.rn]); }
    int32_t sm() const { return std::bit_cast<int32_t>(s.r[in.rm]); }
    // The two 16x16 products of the dual multiplies (rm's halves swapped with X).
    int64_t dual(bool subtract) const {
        const uint32_t m = s.r[in.rm];
        const uint32_t mm = (in.sub & 1) ? (m >> 16) | (m << 16) : m;
        const int64_t p1 = int64_t(half(s.r[in.rn], false)) * half(mm, false);
        const int64_t p2 = int64_t(half(s.r[in.rn], true)) * half(mm, true);
        return subtract ? p1 - p2 : p1 + p2;
    }
    Stop most_significant(int64_t acc_hi, int sign) {
        int64_t r = int64_t(sn()) * sm();
        r = sign == 0 ? r : (acc_hi << 32) + sign * r;
        if (in.sub & 1) {
            r += 0x80000000;
        }
        s.r[in.rd] = static_cast<uint32_t>(std::bit_cast<uint64_t>(r) >> 32);
        return {};
    }

    // ---- saturating

    Stop saturated(uint32_t r, bool sat) {
        s.r[in.rd] = r;
        if (sat) {
            s.cpsr |= kCpsrQ;
        }
        return {};
    }
    uint32_t shifted_rm() const {
        return shift_c(s.r[in.rm], in.shift_type, in.shift_n, false).value;
    }
    // SSAT16/USAT16: each halfword of Rm to imm2 bits.
    template <class Sat>
    Stop saturate16(Sat&& sat) {
        bool q = false;
        const uint32_t v = s.r[in.rm];
        const uint32_t lo = sat(sext(v & 0xFFFF, 16), &q) & 0xFFFF;
        const uint32_t hi = sat(sext(v >> 16, 16), &q) & 0xFFFF;
        return saturated(lo | (hi << 16), q);
    }

    Stop parallel() {
        const uint32_t prefix = in.sub / 6;
        const uint32_t op = in.sub % 6;
        const uint32_t n = s.r[in.rn];
        const uint32_t m = s.r[in.rm];
        const bool is_unsigned = prefix >= 3;
        const uint32_t kind = prefix % 3;  // 0 modular (sets GE), 1 saturating, 2 halving
        const bool bytes = op >= 4;
        const unsigned lanes = bytes ? 4 : 2;
        const unsigned width = bytes ? 8 : 16;
        const uint32_t mask = bytes ? 0xFF : 0xFFFF;
        uint32_t result = 0;
        uint32_t ge = 0;
        for (unsigned i = 0; i < lanes; ++i) {
            // ASX: lane 0 = n.lo - m.hi, lane 1 = n.hi + m.lo; SAX: lane 0 = n.lo + m.hi, lane 1 = n.hi - m.lo
            unsigned mi = i;
            bool subtract = op == 3 || op == 5;
            if (op == 1 || op == 2) {
                mi = 1 - i;
                subtract = (op == 1) ? i == 0 : i == 1;
            }
            const uint32_t a = (n >> (width * i)) & mask;
            const uint32_t b = (m >> (width * mi)) & mask;
            const int64_t x = is_unsigned ? int64_t(a) : int64_t(sext(a, width));
            const int64_t y = is_unsigned ? int64_t(b) : int64_t(sext(b, width));
            const int64_t r = subtract ? x - y : x + y;
            uint32_t lane = 0;
            bool unused = false;
            switch (kind) {
                case 0:
                    lane = static_cast<uint32_t>(r) & mask;
                    if (is_unsigned ? (subtract ? r >= 0 : r >= int64_t(mask) + 1) : r >= 0) {
                        ge |= bytes ? (1u << i) : (3u << (2 * i));
                    }
                    break;
                case 1:
                    lane = (is_unsigned ? unsigned_sat(r, width, &unused) : signed_sat(r, width, &unused)) & mask;
                    break;
                default:
                    lane = static_cast<uint32_t>(r >> 1) & mask;
                    break;
            }
            result |= lane << (width * i);
        }
        s.r[in.rd] = result;
        if (kind == 0) {
            s.cpsr = (s.cpsr & ~kCpsrGe) | (ge << 16);
        }
        return {};
    }

    // ---- the other media instructions

    // SXTB and friends: f(Rm rotated, the addend (0 without one)).
    template <class F>
    Stop extend(F&& f) {
        const uint32_t m = s.r[in.rm];
        const uint32_t rot = in.shift_n == 0 ? m : (m >> in.shift_n) | (m << (32 - in.shift_n));
        s.r[in.rd] = f(rot, in.rn == 15 ? 0u : s.r[in.rn]);
        return {};
    }
    static uint32_t add_halves(uint32_t add, uint32_t lo, uint32_t hi) {
        return ((add + lo) & 0xFFFF) | (((add >> 16) + hi) << 16);
    }

    Stop bitfield_insert(bool clear) {
        const uint32_t lsb = in.imm2 & 0xFF;
        const uint32_t width = in.imm2 >> 8;
        const uint32_t field = width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1);
        const uint32_t mask = field << lsb;
        const uint32_t src = clear ? 0 : (s.r[in.rn] << lsb);
        s.r[in.rd] = (s.r[in.rd] & ~mask) | (src & mask);
        return {};
    }

    Stop bitfield_extract(bool sign) {
        const uint32_t lsb = in.imm2 & 0xFF;
        uint32_t width = in.imm2 >> 8;
        if (lsb + width > 32) {
            width = 32 - lsb;  // UNPREDICTABLE: take what is there
        }
        const uint32_t v = s.r[in.rn] >> lsb;
        const uint32_t field = width >= 32 ? v : v & ((1u << width) - 1);
        s.r[in.rd] = sign ? std::bit_cast<uint32_t>(sext(field, width)) : field;
        return {};
    }

    Stop sum_abs_diff(bool accumulate) {
        const uint32_t n = s.r[in.rn];
        const uint32_t m = s.r[in.rm];
        uint32_t sum = accumulate ? s.r[in.ra] : 0;
        for (unsigned i = 0; i < 4; ++i) {
            const int32_t a = int32_t((n >> (8 * i)) & 0xFF);
            const int32_t b = int32_t((m >> (8 * i)) & 0xFF);
            sum += static_cast<uint32_t>(a > b ? a - b : b - a);
        }
        s.r[in.rd] = sum;
        return {};
    }

    // ---- branches

    Stop table_branch(unsigned size) {
        const uint32_t base = reg(in.rn);
        const uint32_t addr = base + size * s.r[in.rm];
        uint32_t v = 0;
        if (const Fault f = env.load(addr, size, &v, false); f) {
            return abort(f, addr, false);
        }
        s.pc = pc_read(pc, true) + 2 * v;
        return {};
    }

    // ---- status registers and the system instructions

    Stop msr() {
        const uint32_t value = in.has(flag::kImm) ? in.imm : s.r[in.rn];
        const uint32_t fields = in.imm2;
        if (in.has(flag::kSpsr)) {
            if (!s.has_spsr()) {
                return undefined();
            }
            uint32_t& spsr = s.current_spsr();
            for (unsigned b = 0; b < 4; ++b) {
                if (fields & (1u << b)) {
                    spsr = (spsr & ~(0xFFu << (8 * b))) | (value & (0xFFu << (8 * b)));
                }
            }
            return {};
        }
        write_cpsr(s, env, value, fields, false);
        return {};
    }

    Stop cps() {
        if (!s.privileged()) {
            return {};  // a NOP in User mode
        }
        uint32_t aif = 0;
        if (in.imm & 4) aif |= kCpsrA;
        if (in.imm & 2) aif |= kCpsrI;
        if (in.imm & 1) aif |= kCpsrF;
        // imod: 10 enable, 11 disable; the decoder put the A I F bits in imm only when imod<1> is set
        if (in.has(flag::kCpsIe)) {
            s.cpsr &= ~aif;
        } else {
            s.cpsr |= aif;
        }
        if (in.has(flag::kCpsMode) && valid_mode(in.imm2)) {
            set_mode(s, env, in.imm2);
        }
        return {};
    }

    Stop srs() {
        const uint32_t mode = in.imm2;
        if (!s.privileged() || !valid_mode(mode) || mode == uint32_t(Mode::Usr) || mode == uint32_t(Mode::Sys)) {
            return undefined();
        }
        // The other mode's SP: switch banks briefly.
        const uint32_t cur = s.mode();
        switch_bank(s, cur, mode);
        const uint32_t sp = s.r[13];
        switch_bank(s, mode, cur);
        const bool p = in.has(flag::kP);
        const bool u = in.has(flag::kU);
        const uint32_t addr = u ? (p ? sp + 4 : sp) : (p ? sp - 8 : sp - 4);
        if (const Fault f = env.store(addr, 4, s.r[14], false); f) {
            return abort(f, addr, true);
        }
        if (const Fault f = env.store(addr + 4, 4, s.current_spsr(), false); f) {
            return abort(f, addr + 4, true);
        }
        if (in.has(flag::kW)) {
            switch_bank(s, cur, mode);
            s.r[13] = u ? sp + 8 : sp - 8;
            switch_bank(s, mode, cur);
        }
        return {};
    }

    Stop rfe() {
        if (!s.privileged()) {
            return undefined();
        }
        const uint32_t base = s.r[in.rn];
        const bool p = in.has(flag::kP);
        const bool u = in.has(flag::kU);
        const uint32_t addr = u ? (p ? base + 4 : base) : (p ? base - 8 : base - 4);
        uint32_t new_pc = 0;
        uint32_t new_cpsr = 0;
        if (const Fault f = env.load(addr, 4, &new_pc, false); f) {
            return abort(f, addr, false);
        }
        if (const Fault f = env.load(addr + 4, 4, &new_cpsr, false); f) {
            return abort(f, addr + 4, false);
        }
        if (in.has(flag::kW)) {
            s.r[in.rn] = u ? base + 8 : base - 8;
        }
        write_cpsr(s, env, new_cpsr, 0xF, true);
        env.exclusive_clear();
        branch_write_pc(s, new_pc);
        return {};
    }

    // MCR (to_coproc) and MRC. MCRR/MRRC are UNDEFINED on this core: CP15's 64-bit registers are LPAE's.
    Stop coprocessor(bool to_coproc) {
        const uint32_t coproc = (in.imm >> 16) & 0xF;
        const uint32_t reg15 = in.imm & 0xFFFF;
        if (coproc == 14) {
            // the debug registers: nothing attached, they read as zero
            if (!to_coproc) {
                if (in.rd == 15) {
                    s.cpsr &= ~kCpsrNzcv;
                } else {
                    s.r[in.rd] = 0;
                }
            }
            return {};
        }
        if (coproc != 15) {
            return undefined();
        }
        if (to_coproc) {
            const uint32_t v = in.rd == 15 ? pc_read(pc, thumb) : s.r[in.rd];
            if (reg15 == cp15(0, 7, 0, 4)) {  // CP15 WFI
                return Stop{StopKind::Sleep, s.pc, 0};
            }
            return cp15_write(s, env, reg15, v) ? Stop{} : undefined();
        }
        uint32_t v = 0;
        if (!cp15_read(s, env, reg15, &v)) {
            return undefined();
        }
        if (in.rd == 15) {
            s.cpsr = (s.cpsr & ~kCpsrNzcv) | (v & kCpsrNzcv);
        } else {
            s.r[in.rd] = v;
        }
        return {};
    }

    // ---- VFP

    fp::Env fpenv() {
        return fp::vfp_env(&s.fpscr);
    }

    uint64_t vd64(unsigned n) const { return s.d[n]; }
    uint32_t vs32(unsigned n) const { return s.s(n); }

    Stop vfp_load_store() {
        if (!vfp_enabled(s, false)) {
            return undefined();
        }
        const bool dbl = in.has(flag::kDouble);
        if (in.op == Op::VLdr || in.op == Op::VStr) {
            const uint32_t base = in.rn == 15 ? pc_read(pc, thumb) & ~3u : s.r[in.rn];
            const uint32_t addr = in.has(flag::kU) ? base + in.imm : base - in.imm;
            return vfp_transfer(addr, in.rd, dbl ? 2 : 1, in.op == Op::VLdr, dbl);
        }
        const uint32_t base = s.r[in.rn];
        const uint32_t addr = in.has(flag::kP) ? base - in.imm : base;
        const uint32_t words = dbl ? 2u * in.reglist : in.reglist;
        Stop st = vfp_transfer(addr, in.rd, words, in.op == Op::VLdm, dbl);
        if (st.kind != StopKind::None) {
            return st;
        }
        if (in.has(flag::kW)) {
            s.r[in.rn] = in.has(flag::kU) ? base + in.imm : base - in.imm;
        }
        return {};
    }

    // `words` consecutive words at `addr` to/from consecutive S (or D, as pairs) registers from `first`.
    Stop vfp_transfer(uint32_t addr, unsigned first, unsigned words, bool load, bool dbl) {
        if ((addr & 3) != 0) {
            return abort({fs::kAlignment, 0}, addr, !load);
        }
        // Loads go into a buffer first, so a fault leaves the registers as they were.
        uint32_t buf[64] = {};
        for (unsigned i = 0; i < words; ++i) {
            const uint32_t a = addr + 4 * i;
            if (load) {
                if (const Fault f = env.load(a, 4, &buf[i], false); f) {
                    return abort(f, a, false);
                }
            } else {
                const uint32_t v = dbl ? uint32_t(s.d[first + i / 2] >> (32 * (i & 1))) : s.s(first + i);
                if (const Fault f = env.store(a, 4, v, false); f) {
                    return abort(f, a, true);
                }
            }
        }
        if (load) {
            for (unsigned i = 0; i < words; ++i) {
                if (dbl) {
                    const unsigned d = first + i / 2;
                    const unsigned shift = 32 * (i & 1);
                    s.d[d] = (s.d[d] & ~(uint64_t(0xFFFFFFFF) << shift)) | (uint64_t(buf[i]) << shift);
                } else {
                    s.set_s(first + i, buf[i]);
                }
            }
        }
        return {};
    }

    // VMRS/VMSR of FPSID, FPEXC and the MVFRs work in privileged modes with FPEXC.EN clear; FPSCR does not.
    bool vfp_move_enabled() const {
        const bool system_register = (in.op == Op::VMrs || in.op == Op::VMsr) && in.imm != 1;
        return vfp_enabled(s, system_register);
    }

    Stop vmrs() {
        uint32_t v = 0;
        switch (in.imm) {
            case 0: v = kFpsid; break;
            case 1: v = s.fpscr; break;
            case 6: v = kMvfr1; break;
            case 7: v = kMvfr0; break;
            case 8: v = s.fpexc; break;
            default: return undefined();
        }
        if (in.rd == 15) {
            s.cpsr = (s.cpsr & ~kCpsrNzcv) | (v & kCpsrNzcv);
        } else {
            s.r[in.rd] = v;
        }
        return {};
    }

    Stop vmsr() {
        switch (in.imm) {
            case 0: return {};  // FPSID: writes ignored
            case 1: s.fpscr = s.r[in.rd] & kFpscrWritable; return {};
            case 8: s.fpexc = s.r[in.rd] & 0xC0000000u; return {};  // EX, EN
            default: return undefined();
        }
    }

    // A VFP operation on rd, rn, rm (S or D by flag::kDouble): f32/f64(env, d, n, m) is the new rd.
    template <class F32, class F64>
    Stop vfp(F32&& f32, F64&& f64) {
        if (!vfp_enabled(s, false)) {
            return undefined();
        }
        const fp::Env e = fp::vfp_env(&s.fpscr);
        if (in.has(flag::kDouble)) {
            s.d[in.rd] = f64(e, s.d[in.rd], s.d[in.rn], s.d[in.rm]);
        } else {
            s.set_s(in.rd, f32(e, s.s(in.rd), s.s(in.rn), s.s(in.rm)));
        }
        return {};
    }

    Stop vcmp(bool signal_qnan) {
        if (!vfp_enabled(s, false)) {
            return undefined();
        }
        const fp::Env e = fp::vfp_env(&s.fpscr);
        const bool zero = in.has(flag::kCompareZero);
        const uint32_t nzcv = in.has(flag::kDouble)
                                  ? fp::compare64(e, s.d[in.rd], zero ? 0 : s.d[in.rm], signal_qnan)
                                  : fp::compare32(e, s.s(in.rd), zero ? 0 : s.s(in.rm), signal_qnan);
        s.fpscr = (s.fpscr & ~kFpscrNzcv) | (nzcv << 28);
        return {};
    }

    // The conversions name registers of two sizes, so they write their own.
    template <class F>
    Stop vcvt(F&& f) {
        if (!vfp_enabled(s, false)) {
            return undefined();
        }
        f(fp::vfp_env(&s.fpscr));
        return {};
    }

    Stop vcvt_fixed() {
        return vcvt([this](fp::Env e) {
            const unsigned width = 8u * in.size;
            const bool un = in.has(flag::kUnsigned);
            const uint32_t fbits = in.imm2;
            if (in.has(flag::kDouble)) {
                if (in.has(flag::kToFixed)) {
                    const uint32_t r = fp::f64_to_fixed(e, s.d[in.rd], fbits, width, un, true);
                    // the fixed-point result fills the D register, extended (f*_to_fixed already extended it to 32)
                    s.d[in.rd] = un ? uint64_t(r) : std::bit_cast<uint64_t>(int64_t(std::bit_cast<int32_t>(r)));
                } else {
                    s.d[in.rd] = fp::fixed_to_f64(e, uint32_t(s.d[in.rd]), fbits, width, un);
                }
            } else if (in.has(flag::kToFixed)) {
                s.set_s(in.rd, fp::f32_to_fixed(e, s.s(in.rd), fbits, width, un, true));
            } else {
                s.set_s(in.rd, fp::fixed_to_f32(e, s.s(in.rd), fbits, width, un));
            }
        });
    }

    // ---- Advanced SIMD loads and stores (A7.7): the element/structure address pattern; the data ops are neon.h's.
    enum class Shape : uint8_t { Multi, Lane, All };

    Stop neon_load_store(Shape shape) {
        if (!vfp_enabled(s, false)) {
            return undefined();
        }
        const bool load = static_cast<NeonOp>(in.sub) == NeonOp::Vld;
        const uint32_t n = in.imm & 0xF;
        const uint32_t regs = (in.imm >> 4) & 0xF;
        const uint32_t inc = (in.imm >> 8) & 0xF;
        const uint32_t index = (in.imm >> 12) & 0xF;
        const uint32_t align = in.imm >> 16;
        const unsigned esize = in.size;
        const uint32_t base = s.r[in.rn];
        if (align != 0 && (base % align) != 0) {
            return abort({fs::kAlignment, 0}, base, !load);
        }
        uint32_t addr = base;
        auto elem_get = [&](unsigned dreg, unsigned lane) -> uint64_t {
            const unsigned bits = 8 * esize;
            const uint64_t mask = bits == 64 ? ~uint64_t(0) : ((uint64_t(1) << bits) - 1);
            return (s.d[dreg & 31] >> (bits * lane)) & mask;
        };
        auto elem_set = [&](unsigned dreg, unsigned lane, uint64_t v) {
            const unsigned bits = 8 * esize;
            const uint64_t mask = (bits == 64 ? ~uint64_t(0) : ((uint64_t(1) << bits) - 1)) << (bits * lane);
            s.d[dreg & 31] = (s.d[dreg & 31] & ~mask) | ((v << (bits * lane)) & mask);
        };
        auto mem = [&](uint32_t a, uint64_t* v, bool write) -> Fault {
            if (esize == 8) {
                uint32_t lo = uint32_t(*v), hi = uint32_t(*v >> 32);
                if (write) {
                    if (Fault f = env.store(a, 4, lo, false); f) return f;
                    return env.store(a + 4, 4, hi, false);
                }
                if (Fault f = env.load(a, 4, &lo, false); f) return f;
                if (Fault f = env.load(a + 4, 4, &hi, false); f) return f;
                *v = (uint64_t(hi) << 32) | lo;
                return {};
            }
            uint32_t w = uint32_t(*v);
            if (write) {
                return env.store(a, esize, w, false);
            }
            const Fault f = env.load(a, esize, &w, false);
            *v = w;
            return f;
        };
        // Stage loads in a copy of the register file, so a fault in the middle changes nothing.
        const std::array<uint64_t, 32> saved = s.d;
        auto fail = [&](Fault f, uint32_t a) {
            s.d = saved;
            return abort(f, a, !load);
        };
        switch (shape) {
            case Shape::Multi: {
                // structure k of element e of register set r goes to D[d + r + k * inc]
                const unsigned lanes = 8 / esize;
                for (unsigned r = 0; r < regs; ++r) {
                    for (unsigned e = 0; e < lanes; ++e) {
                        for (unsigned k = 0; k < n; ++k) {
                            const unsigned dreg = in.rd + r + k * inc;
                            uint64_t v = load ? 0 : elem_get(dreg, e);
                            if (Fault f = mem(addr, &v, !load); f) return fail(f, addr);
                            if (load) elem_set(dreg, e, v);
                            addr += esize;
                        }
                    }
                }
                break;
            }
            case Shape::Lane:
                for (unsigned k = 0; k < n; ++k) {
                    const unsigned dreg = in.rd + k * inc;
                    uint64_t v = load ? 0 : elem_get(dreg, index);
                    if (Fault f = mem(addr, &v, !load); f) return fail(f, addr);
                    if (load) elem_set(dreg, index, v);
                    addr += esize;
                }
                break;
            case Shape::All: {  // one structure, replicated to every lane
                const unsigned lanes = 8 / esize;
                for (unsigned k = 0; k < n; ++k) {
                    uint64_t v = 0;
                    if (Fault f = mem(addr, &v, false); f) return fail(f, addr);
                    for (unsigned r = 0; r < regs; ++r) {
                        const unsigned dreg = in.rd + k * inc + r;
                        for (unsigned e = 0; e < lanes; ++e) {
                            elem_set(dreg, e, v);
                        }
                    }
                    addr += esize;
                }
                break;
            }
        }
        const uint32_t transferred = addr - base;
        if (in.rm != 15) {
            s.r[in.rn] = in.rm == 13 ? base + transferred : base + s.r[in.rm];
        }
        return {};
    }

    Stop neon() {
        if (!vfp_enabled(s, false)) {
            return undefined();
        }
        return neon::execute(s, in) ? Stop{} : undefined();
    }

    // ---- the dispatch: every Op, once

    Stop run() {
        switch (in.op) {
            case Op::Undefined: return undefined();

            // data processing
            case Op::And: return dp(false, [this](uint32_t a, ShiftResult o) { return logical(a & o.value, o); });
            case Op::Eor: return dp(false, [this](uint32_t a, ShiftResult o) { return logical(a ^ o.value, o); });
            case Op::Orr: return dp(false, [this](uint32_t a, ShiftResult o) { return logical(a | o.value, o); });
            case Op::Orn: return dp(false, [this](uint32_t a, ShiftResult o) { return logical(a | ~o.value, o); });
            case Op::Bic: return dp(false, [this](uint32_t a, ShiftResult o) { return logical(a & ~o.value, o); });
            case Op::Mov: return dp(false, [this](uint32_t, ShiftResult o) { return logical(o.value, o); });
            case Op::Mvn: return dp(false, [this](uint32_t, ShiftResult o) { return logical(~o.value, o); });
            case Op::Tst: return dp(true, [this](uint32_t a, ShiftResult o) { return logical(a & o.value, o); });
            case Op::Teq: return dp(true, [this](uint32_t a, ShiftResult o) { return logical(a ^ o.value, o); });
            case Op::Add: return dp(false, [](uint32_t a, ShiftResult o) { return arith(add_with_carry(a, o.value, false)); });
            case Op::Cmn: return dp(true, [](uint32_t a, ShiftResult o) { return arith(add_with_carry(a, o.value, false)); });
            case Op::Adc:
                return dp(false, [this](uint32_t a, ShiftResult o) { return arith(add_with_carry(a, o.value, carry())); });
            case Op::Sub: return dp(false, [](uint32_t a, ShiftResult o) { return arith(add_with_carry(a, ~o.value, true)); });
            case Op::Cmp: return dp(true, [](uint32_t a, ShiftResult o) { return arith(add_with_carry(a, ~o.value, true)); });
            case Op::Sbc:
                return dp(false, [this](uint32_t a, ShiftResult o) { return arith(add_with_carry(a, ~o.value, carry())); });
            case Op::Rsb: return dp(false, [](uint32_t a, ShiftResult o) { return arith(add_with_carry(~a, o.value, true)); });
            case Op::Rsc:
                return dp(false, [this](uint32_t a, ShiftResult o) { return arith(add_with_carry(~a, o.value, carry())); });
            case Op::Movw: s.r[in.rd] = in.imm; return {};
            case Op::Movt: s.r[in.rd] = (s.r[in.rd] & 0xFFFF) | (in.imm << 16); return {};

            // multiplies
            case Op::Mul: {
                const uint32_t r = s.r[in.rn] * s.r[in.rm];
                s.r[in.rd] = r;
                set_nz(r);
                return {};
            }
            case Op::Mla: {
                const uint32_t r = s.r[in.rn] * s.r[in.rm] + s.r[in.ra];
                s.r[in.rd] = r;
                set_nz(r);
                return {};
            }
            case Op::Mls: s.r[in.rd] = s.r[in.ra] - s.r[in.rn] * s.r[in.rm]; return {};
            case Op::Umull: {
                const uint64_t r = uint64_t(s.r[in.rn]) * s.r[in.rm];
                write64(r);
                set_nz64(r);
                return {};
            }
            case Op::Umlal: {
                const uint64_t r = uint64_t(s.r[in.rn]) * s.r[in.rm] + acc64();
                write64(r);
                set_nz64(r);
                return {};
            }
            case Op::Smull: {
                const auto r = std::bit_cast<uint64_t>(int64_t(sn()) * sm());
                write64(r);
                set_nz64(r);
                return {};
            }
            case Op::Smlal: {
                const uint64_t r = std::bit_cast<uint64_t>(int64_t(sn()) * sm()) + acc64();
                write64(r);
                set_nz64(r);
                return {};
            }
            case Op::Umaal: write64(uint64_t(s.r[in.rn]) * s.r[in.rm] + s.r[in.ra] + s.r[in.rd]); return {};
            case Op::Smulxy:
                s.r[in.rd] = std::bit_cast<uint32_t>(half(s.r[in.rn], in.sub & 1) * half(s.r[in.rm], (in.sub & 2) != 0));
                return {};
            case Op::Smlaxy:
                write_q(int64_t(half(s.r[in.rn], in.sub & 1)) * half(s.r[in.rm], (in.sub & 2) != 0) +
                        std::bit_cast<int32_t>(s.r[in.ra]));
                return {};
            case Op::Smulwy:
                s.r[in.rd] = static_cast<uint32_t>((int64_t(sn()) * half(s.r[in.rm], (in.sub & 2) != 0)) >> 16);
                return {};
            case Op::Smlawy:
                write_q(((int64_t(sn()) * half(s.r[in.rm], (in.sub & 2) != 0)) >> 16) + std::bit_cast<int32_t>(s.r[in.ra]));
                return {};
            case Op::Smlalxy:
                write64(acc64() +
                        std::bit_cast<uint64_t>(int64_t(half(s.r[in.rn], in.sub & 1)) * half(s.r[in.rm], (in.sub & 2) != 0)));
                return {};
            case Op::Smuad: write_q(dual(false)); return {};
            case Op::Smusd: write_q(dual(true)); return {};
            case Op::Smlad: write_q(dual(false) + std::bit_cast<int32_t>(s.r[in.ra])); return {};
            case Op::Smlsd: write_q(dual(true) + std::bit_cast<int32_t>(s.r[in.ra])); return {};
            case Op::Smlald: write64(acc64() + std::bit_cast<uint64_t>(dual(false))); return {};
            case Op::Smlsld: write64(acc64() + std::bit_cast<uint64_t>(dual(true))); return {};
            case Op::Smmul: return most_significant(0, 0);
            case Op::Smmla: return most_significant(std::bit_cast<int32_t>(s.r[in.ra]), 1);
            case Op::Smmls: return most_significant(std::bit_cast<int32_t>(s.r[in.ra]), -1);

            // saturating
            case Op::Qadd: {
                bool q = false;
                return saturated(signed_sat(int64_t(sm()) + sn(), 32, &q), q);
            }
            case Op::Qsub: {
                bool q = false;
                return saturated(signed_sat(int64_t(sm()) - sn(), 32, &q), q);
            }
            case Op::Qdadd: {
                bool q = false;
                const int64_t d = std::bit_cast<int32_t>(signed_sat(2 * int64_t(sn()), 32, &q));
                return saturated(signed_sat(sm() + d, 32, &q), q);
            }
            case Op::Qdsub: {
                bool q = false;
                const int64_t d = std::bit_cast<int32_t>(signed_sat(2 * int64_t(sn()), 32, &q));
                return saturated(signed_sat(sm() - d, 32, &q), q);
            }
            case Op::Ssat: {
                bool q = false;
                return saturated(signed_sat(std::bit_cast<int32_t>(shifted_rm()), in.imm2, &q), q);
            }
            case Op::Usat: {
                bool q = false;
                return saturated(unsigned_sat(std::bit_cast<int32_t>(shifted_rm()), in.imm2, &q), q);
            }
            case Op::Ssat16: return saturate16([this](int64_t x, bool* q) { return signed_sat(x, in.imm2, q); });
            case Op::Usat16: return saturate16([this](int64_t x, bool* q) { return unsigned_sat(x, in.imm2, q); });
            case Op::Parallel: return parallel();

            // other data processing
            case Op::Clz: s.r[in.rd] = static_cast<uint32_t>(std::countl_zero(s.r[in.rm])); return {};
            case Op::Rev: s.r[in.rd] = std::byteswap(s.r[in.rm]); return {};
            case Op::Rev16: {
                const uint32_t m = s.r[in.rm];
                s.r[in.rd] = ((m & 0x00FF00FF) << 8) | ((m >> 8) & 0x00FF00FF);
                return {};
            }
            case Op::Revsh: {
                const uint32_t m = s.r[in.rm];
                s.r[in.rd] = std::bit_cast<uint32_t>(sext(((m & 0xFF) << 8) | ((m >> 8) & 0xFF), 16));
                return {};
            }
            case Op::Rbit: {
                const uint32_t m = s.r[in.rm];
                uint32_t r = 0;
                for (unsigned i = 0; i < 32; ++i) {
                    r |= ((m >> i) & 1) << (31 - i);
                }
                s.r[in.rd] = r;
                return {};
            }
            case Op::Sel: {
                const uint32_t ge = (s.cpsr >> 16) & 0xF;
                uint32_t r = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    const uint32_t byte_mask = 0xFFu << (8 * i);
                    r |= ((ge >> i) & 1) ? (s.r[in.rn] & byte_mask) : (s.r[in.rm] & byte_mask);
                }
                s.r[in.rd] = r;
                return {};
            }
            case Op::Usad8: return sum_abs_diff(false);
            case Op::Usada8: return sum_abs_diff(true);
            case Op::Pkhbt: s.r[in.rd] = (shifted_rm() & 0xFFFF0000u) | (s.r[in.rn] & 0xFFFF); return {};
            case Op::Pkhtb: s.r[in.rd] = (s.r[in.rn] & 0xFFFF0000u) | (shifted_rm() & 0xFFFF); return {};
            case Op::Sxtb:
                return extend([](uint32_t r, uint32_t a) { return a + std::bit_cast<uint32_t>(sext(r & 0xFF, 8)); });
            case Op::Sxth:
                return extend([](uint32_t r, uint32_t a) { return a + std::bit_cast<uint32_t>(sext(r & 0xFFFF, 16)); });
            case Op::Uxtb: return extend([](uint32_t r, uint32_t a) { return a + (r & 0xFF); });
            case Op::Uxth: return extend([](uint32_t r, uint32_t a) { return a + (r & 0xFFFF); });
            case Op::Sxtb16:
                return extend([](uint32_t r, uint32_t a) {
                    return add_halves(a, std::bit_cast<uint32_t>(sext(r & 0xFF, 8)),
                                      std::bit_cast<uint32_t>(sext((r >> 16) & 0xFF, 8)));
                });
            case Op::Uxtb16:
                return extend([](uint32_t r, uint32_t a) { return add_halves(a, r & 0xFF, (r >> 16) & 0xFF); });
            case Op::Bfc: return bitfield_insert(true);
            case Op::Bfi: return bitfield_insert(false);
            case Op::Sbfx: return bitfield_extract(true);
            case Op::Ubfx: return bitfield_extract(false);

            // branches
            case Op::B: branch_write_pc(s, pc_read(pc, thumb) + in.imm); return {};
            case Op::Bl:
                s.r[14] = thumb ? (pc + in.length) | 1 : pc + 4;
                branch_write_pc(s, pc_read(pc, thumb) + in.imm);
                return {};
            case Op::BlxImm:
                if (thumb) {
                    s.r[14] = (pc + 4) | 1;
                    s.cpsr &= ~kCpsrT;
                    s.pc = ((pc_read(pc, true) & ~3u) + in.imm) & ~3u;
                } else {
                    s.r[14] = pc + 4;
                    s.cpsr |= kCpsrT;
                    s.pc = (pc_read(pc, false) + in.imm) & ~1u;
                }
                return {};
            case Op::Bx: bx_write_pc(s, reg(in.rm)); return {};
            case Op::BlxReg: {
                const uint32_t target = reg(in.rm);
                s.r[14] = thumb ? (pc + 2) | 1 : pc + 4;
                bx_write_pc(s, target);
                return {};
            }
            case Op::Cbz:
            case Op::Cbnz:
                if ((s.r[in.rn] == 0) == (in.op == Op::Cbz)) {
                    s.pc = pc_read(pc, true) + in.imm;
                }
                return {};
            case Op::Tbb: return table_branch(1);
            case Op::Tbh: return table_branch(2);
            case Op::It: s.set_itstate(in.reglist); return {};

            // loads and stores
            case Op::Ldr: return load_single(4, false);
            case Op::Ldrb: return load_single(1, false);
            case Op::Ldrh: return load_single(2, false);
            case Op::Ldrsb: return load_single(1, true);
            case Op::Ldrsh: return load_single(2, true);
            case Op::Str: return store_single(4);
            case Op::Strb: return store_single(1);
            case Op::Strh: return store_single(2);
            case Op::Ldrd: return load_dual();
            case Op::Strd: return store_dual();
            case Op::Ldm: return block_transfer(true);
            case Op::Stm: return block_transfer(false);
            case Op::Ldrex: return load_exclusive(4);
            case Op::Ldrexb: return load_exclusive(1);
            case Op::Ldrexh: return load_exclusive(2);
            case Op::Ldrexd: return load_exclusive(8);
            case Op::Strex: return store_exclusive(4);
            case Op::Strexb: return store_exclusive(1);
            case Op::Strexh: return store_exclusive(2);
            case Op::Strexd: return store_exclusive(8);
            case Op::Clrex: env.exclusive_clear(); return {};
            case Op::Swp:
            case Op::Swpb: {
                const unsigned size = in.op == Op::Swp ? 4 : 1;
                const uint32_t a = s.r[in.rn];
                uint32_t old = 0;
                if (const Fault f = env.load(a, size, &old, false); f) {
                    return abort(f, a, false);
                }
                if (const Fault f = env.store(a, size, s.r[in.rm], false); f) {
                    return abort(f, a, true);
                }
                s.r[in.rd] = old;
                return {};
            }
            case Op::Pld: case Op::Pli: return {};

            // status, exceptions, hints, barriers
            case Op::Mrs:
                if (in.has(flag::kSpsr)) {
                    if (!s.has_spsr()) {
                        return undefined();
                    }
                    s.r[in.rd] = s.current_spsr();
                } else {
                    s.r[in.rd] = s.cpsr & 0xF8FF03DFu;  // the execution state bits read as zero
                }
                return {};
            case Op::Msr: return msr();
            case Op::Cps: return cps();
            case Op::Srs: return srs();
            case Op::Rfe: return rfe();
            case Op::Setend:
                if (in.imm) {
                    sim::model_gap::warn(detail_gap::big_endian, "armv7: SETEND BE (big-endian data) is not modelled");
                    s.cpsr |= kCpsrE;
                } else {
                    s.cpsr &= ~kCpsrE;
                }
                return {};
            case Op::Svc: return take_exception(s, env, Vector::Svc, s.pc, s.cpsr);
            case Op::Bkpt:
                // No debugger is attached to the core: a BKPT is a Prefetch Abort with the debug-event status.
                s.cp15.ifsr = 0x2;
                s.cp15.ifar = pc;
                return take_exception(s, env, Vector::PrefetchAbort, pc + 4, spsr_now);
            case Op::Smc:
                if (!s.privileged()) {
                    return undefined();
                }
                return take_smc(s, env, s.pc, s.cpsr);
            case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Isb: return {};
            case Op::Yield: return Stop{StopKind::Yield, s.pc, 0};
            case Op::Wfi: return Stop{StopKind::Sleep, s.pc, 0};
            case Op::Wfe:
                if (s.event) {
                    s.event = false;
                    return {};
                }
                return Stop{StopKind::Sleep, s.pc, 1};
            case Op::Sev: env.send_event(); return {};

            // coprocessors
            case Op::Mcr: return coprocessor(true);
            case Op::Mrc: return coprocessor(false);
            case Op::Mcrr: case Op::Mrrc: return undefined();

            // VFP
            case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm: return vfp_load_store();
            case Op::VMovCoreS:
                if (!vfp_move_enabled()) return undefined();
                if (in.has(flag::kToCore)) {
                    s.r[in.rd] = s.s(in.rn);
                } else {
                    s.set_s(in.rn, s.r[in.rd]);
                }
                return {};
            case Op::VMovCoreD:
                if (!vfp_move_enabled()) return undefined();
                if (in.has(flag::kToCore)) {
                    s.r[in.rd] = uint32_t(s.d[in.rm]);
                    s.r[in.ra] = uint32_t(s.d[in.rm] >> 32);
                } else {
                    s.d[in.rm] = (uint64_t(s.r[in.ra]) << 32) | s.r[in.rd];
                }
                return {};
            case Op::VMovCore2S:
                if (!vfp_move_enabled()) return undefined();
                if (in.has(flag::kToCore)) {
                    s.r[in.rd] = s.s(in.rm);
                    s.r[in.ra] = s.s(in.rm + 1u);
                } else {
                    s.set_s(in.rm, s.r[in.rd]);
                    s.set_s(in.rm + 1u, s.r[in.ra]);
                }
                return {};
            case Op::VMovCoreScalar: {
                if (!vfp_move_enabled()) return undefined();
                const unsigned bits = 8u * in.size;
                const unsigned shift = bits * in.imm;
                const uint64_t mask = (bits == 32 ? 0xFFFFFFFFull : ((uint64_t(1) << bits) - 1)) << shift;
                s.d[in.rn] = (s.d[in.rn] & ~mask) | ((uint64_t(s.r[in.rd]) << shift) & mask);
                return {};
            }
            case Op::VMovScalarCore: {
                if (!vfp_move_enabled()) return undefined();
                const unsigned bits = 8u * in.size;
                const uint32_t raw =
                    uint32_t(s.d[in.rn] >> (bits * in.imm)) & (bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1));
                s.r[in.rd] = (in.has(flag::kUnsigned) || bits == 32) ? raw : std::bit_cast<uint32_t>(sext(raw, bits));
                return {};
            }
            case Op::VMrs: return vfp_move_enabled() ? vmrs() : undefined();
            case Op::VMsr: return vfp_move_enabled() ? vmsr() : undefined();
            case Op::VMla:
                return vfp([](fp::Env e, uint32_t d, uint32_t n, uint32_t m) { return fp::add32(e, d, fp::mul32(e, n, m)); },
                           [](fp::Env e, uint64_t d, uint64_t n, uint64_t m) { return fp::add64(e, d, fp::mul64(e, n, m)); });
            case Op::VMls:
                return vfp([](fp::Env e, uint32_t d, uint32_t n, uint32_t m) { return fp::add32(e, d, neg32(fp::mul32(e, n, m))); },
                           [](fp::Env e, uint64_t d, uint64_t n, uint64_t m) { return fp::add64(e, d, neg64(fp::mul64(e, n, m))); });
            case Op::VNmla:
                return vfp([](fp::Env e, uint32_t d, uint32_t n, uint32_t m) { return fp::add32(e, neg32(d), neg32(fp::mul32(e, n, m))); },
                           [](fp::Env e, uint64_t d, uint64_t n, uint64_t m) { return fp::add64(e, neg64(d), neg64(fp::mul64(e, n, m))); });
            case Op::VNmls:
                return vfp([](fp::Env e, uint32_t d, uint32_t n, uint32_t m) { return fp::add32(e, neg32(d), fp::mul32(e, n, m)); },
                           [](fp::Env e, uint64_t d, uint64_t n, uint64_t m) { return fp::add64(e, neg64(d), fp::mul64(e, n, m)); });
            case Op::VNmul:
                return vfp([](fp::Env e, uint32_t, uint32_t n, uint32_t m) { return neg32(fp::mul32(e, n, m)); },
                           [](fp::Env e, uint64_t, uint64_t n, uint64_t m) { return neg64(fp::mul64(e, n, m)); });
            case Op::VMul:
                return vfp([](fp::Env e, uint32_t, uint32_t n, uint32_t m) { return fp::mul32(e, n, m); },
                           [](fp::Env e, uint64_t, uint64_t n, uint64_t m) { return fp::mul64(e, n, m); });
            case Op::VAdd:
                return vfp([](fp::Env e, uint32_t, uint32_t n, uint32_t m) { return fp::add32(e, n, m); },
                           [](fp::Env e, uint64_t, uint64_t n, uint64_t m) { return fp::add64(e, n, m); });
            case Op::VSub:
                return vfp([](fp::Env e, uint32_t, uint32_t n, uint32_t m) { return fp::sub32(e, n, m); },
                           [](fp::Env e, uint64_t, uint64_t n, uint64_t m) { return fp::sub64(e, n, m); });
            case Op::VDiv:
                return vfp([](fp::Env e, uint32_t, uint32_t n, uint32_t m) { return fp::div32(e, n, m); },
                           [](fp::Env e, uint64_t, uint64_t n, uint64_t m) { return fp::div64(e, n, m); });
            case Op::VMovImm: {
                const uint32_t lo = in.imm2;
                const uint64_t dbl = uint64_t(in.imm) << 32 | in.imm2;
                return vfp([lo](fp::Env, uint32_t, uint32_t, uint32_t) { return lo; },
                           [dbl](fp::Env, uint64_t, uint64_t, uint64_t) { return dbl; });
            }
            case Op::VMovReg:
                return vfp([](fp::Env, uint32_t, uint32_t, uint32_t m) { return m; },
                           [](fp::Env, uint64_t, uint64_t, uint64_t m) { return m; });
            case Op::VAbs:
                return vfp([](fp::Env, uint32_t, uint32_t, uint32_t m) { return m & 0x7FFFFFFFu; },
                           [](fp::Env, uint64_t, uint64_t, uint64_t m) { return m & 0x7FFFFFFFFFFFFFFFull; });
            case Op::VNeg:
                return vfp([](fp::Env, uint32_t, uint32_t, uint32_t m) { return neg32(m); },
                           [](fp::Env, uint64_t, uint64_t, uint64_t m) { return neg64(m); });
            case Op::VSqrt:
                return vfp([](fp::Env e, uint32_t, uint32_t, uint32_t m) { return fp::sqrt32(e, m); },
                           [](fp::Env e, uint64_t, uint64_t, uint64_t m) { return fp::sqrt64(e, m); });
            case Op::VCmp: return vcmp(false);
            case Op::VCmpe: return vcmp(true);
            case Op::VCvtFF:
                return vcvt([this](fp::Env e) {
                    if (in.has(flag::kDouble)) {
                        s.set_s(in.rd, fp::f64_to_f32(e, s.d[in.rm]));
                    } else {
                        s.d[in.rd] = fp::f32_to_f64(e, s.s(in.rm));
                    }
                });
            case Op::VCvtToFloat:
                return vcvt([this](fp::Env e) {
                    const bool un = in.has(flag::kUnsigned);
                    if (in.has(flag::kDouble)) {
                        s.d[in.rd] = fp::fixed_to_f64(e, s.s(in.rm), 0, 32, un);
                    } else {
                        s.set_s(in.rd, fp::fixed_to_f32(e, s.s(in.rm), 0, 32, un));
                    }
                });
            case Op::VCvtToInt:
                return vcvt([this](fp::Env e) {
                    const bool un = in.has(flag::kUnsigned);
                    const bool rz = in.has(flag::kRoundZero);
                    s.set_s(in.rd, in.has(flag::kDouble) ? fp::f64_to_fixed(e, s.d[in.rm], 0, 32, un, rz)
                                                         : fp::f32_to_fixed(e, s.s(in.rm), 0, 32, un, rz));
                });
            case Op::VCvtFixed: return vcvt_fixed();
            case Op::VCvtHalf:
                return vcvt([this](fp::Env e) {
                    const unsigned shift = in.has(flag::kTop) ? 16 : 0;
                    if (in.has(flag::kToHalf)) {
                        const uint32_t h = fp::f32_to_f16(e, s.s(in.rm));
                        s.set_s(in.rd, (s.s(in.rd) & ~(0xFFFFu << shift)) | (h << shift));
                    } else {
                        s.set_s(in.rd, fp::f16_to_f32(e, static_cast<uint16_t>(s.s(in.rm) >> shift)));
                    }
                });

            // Advanced SIMD
            case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift:
            case Op::NeonMisc: case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl:
                return neon();
            case Op::NeonDup:
                if (static_cast<NeonOp>(in.sub) == NeonOp::VdupCore) {
                    if (!vfp_enabled(s, false)) {
                        return undefined();
                    }
                    neon::dup_core(s, in, s.r[in.rd]);
                    return {};
                }
                return neon();
            case Op::NeonLdStMulti: return neon_load_store(Shape::Multi);
            case Op::NeonLdStLane: return neon_load_store(Shape::Lane);
            case Op::NeonLdStAll: return neon_load_store(Shape::All);
            case Op::Count_: return undefined();
        }
        return undefined();
    }
};

}  // namespace detail

// Executes one decoded instruction at s.pc: the condition (or the IT block's), the operation, the PC.
template <class Env>
inline Stop execute_insn(CpuState& s, Env& env, const Insn& in) {
    s.cycles += 1;
    s.instructions += 1;
    const uint32_t pc = s.pc;
    const bool thumb = in.has(flag::kThumb);
    const uint32_t spsr_now = s.cpsr;
    const bool in_it = thumb && s.in_it_block() && in.op != Op::It;
    uint32_t cond = in.cond;
    if (in_it) {
        cond = s.itstate() >> 4;
        it_advance(s);
    }
    s.pc = pc + in.length;
    if (!condition_passed(s.cpsr, cond)) {
        return {};
    }
    detail::Exec<Env> x{s, env, in, pc, thumb, in_it, spsr_now};
    return x.run();
}

// ---------------------------------------------------------------------------------------------- run_core

// An interrupt is taken between instructions when its input is high and the CPSR does not mask it. FIQ first.
template <class Env>
[[gnu::always_inline]] inline bool take_pending_interrupt(CpuState& s, Env& env, Stop* stop) {
    if (env.fiq_pending() && (s.cpsr & kCpsrF) == 0) {
        s.cycles += 1;
        *stop = take_exception(s, env, Vector::Fiq, s.pc + 4, s.cpsr);
        return true;
    }
    if (env.irq_pending() && (s.cpsr & kCpsrI) == 0) {
        s.cycles += 1;
        *stop = take_exception(s, env, Vector::Irq, s.pc + 4, s.cpsr);
        return true;
    }
    return false;
}

// Fetches and decodes the instruction at `pc` in the current instruction set.
template <class Env>
inline Fault fetch_decode(const CpuState& s, Env& env, uint32_t pc, Insn* in, uint32_t* fault_va) {
    if (!s.thumb()) {
        uint32_t w = 0;
        *fault_va = pc;
        if (const Fault f = env.fetch32(pc, &w); f) {
            return f;
        }
        *in = decode_arm(w);
        return {};
    }
    uint16_t first = 0;
    *fault_va = pc;
    if (const Fault f = env.fetch16(pc, &first); f) {
        return f;
    }
    uint16_t second = 0;
    if (thumb_is_32bit(first)) {
        *fault_va = pc + 2;
        if (const Fault f = env.fetch16(pc + 2, &second); f) {
            return f;
        }
    }
    *in = decode_thumb(first, second);
    return {};
}

struct NoAfterInsn {
    void operator()(uint32_t, uint32_t, const Insn&) const {
    }
};

// The loop every engine shares: the cycle limit, interrupts, pc watches, then one instruction from
// `next_insn(pc, &insn, &fault_va)` (which returns a Fault for an instruction it could not fetch), and after it
// `after(pc, cpsr_before, insn)` (a profile's hook; nothing by default).
template <class Env, class NextInsn, class AfterInsn = NoAfterInsn>
inline Stop run_core(CpuState& s, Env& env, NextInsn&& next_insn, AfterInsn&& after = AfterInsn{}) {
    for (;;) {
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
        uint32_t fault_va = 0;
        const Fault fault = next_insn(s.pc, &in, &fault_va);
        if (fault) [[unlikely]] {
            s.cycles += 1;
            stop = prefetch_abort(s, env, fault, fault_va, s.pc, s.cpsr);
        } else {
            const uint32_t pc = s.pc;
            const uint32_t cpsr = s.cpsr;
            stop = execute_insn(s, env, in);
            after(pc, cpsr, in);
        }
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

// The interpreter: decodes every instruction as it runs it.
template <class Env>
inline Stop interpret(CpuState& s, Env& env) {
    return run_core(s, env, [&s, &env](uint32_t pc, Insn* in, uint32_t* fault_va) {
        return fetch_decode(s, env, pc, in, fault_va);
    });
}

// The state after a reset: Secure SVC, A I F masked, ARM, MMU off, at the reset vector (0, or 0xFFFF0000 when the
// part's VINITHI strap selects high vectors -- the Zynq's BootROM is entered by the SoC's reset model, not here).
inline void reset_core(CpuState& s, uint32_t cpu_index) {
    s = CpuState{};
    s.mpidr = 0x80000000u | (cpu_index & 3);
    s.pc = 0;
}

}  // namespace sim::armv7
