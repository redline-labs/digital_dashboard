// What of the e200 is not a computation on values: the MMU, the decrementer, interrupts and their save/restore
// registers, the SPRs and the TLB instructions. The environment is that of e200/cpu.h.
#pragma once

#include <cstdint>

#include "e200/cpu_state.h"

namespace sim::e200 {

enum class Fault : uint8_t {
    None,
    TlbMiss,     // no TLB entry translates the address
    Protection,  // the entry forbids the access
    Bus,         // nothing answers at the physical address
};

enum class Access : uint8_t { Read, Write, Execute };

// --------------------------------------------------------------------------------------------------- the MMU

// The TLB1 entry that translates `ea` in address space `as` for process `pid`, or -1.
inline int mmu_lookup(const CpuState& s, uint32_t ea, uint32_t as, uint32_t pid) {
    for (int i = 0; i < kTlb1Entries; ++i) {
        const TlbEntry& e = s.tlb1[size_t(i)];
        if (e.valid() && e.ts() == as && (e.tid() == 0 || e.tid() == pid) && (ea & e.mask()) == e.epn()) {
            return i;
        }
    }
    return -1;
}

// EA -> PA for an access by the current MSR: the entry index (or -1 on a miss, Fault::TlbMiss), and Protection when
// the entry forbids it.
inline Fault mmu_translate(const CpuState& s, uint32_t ea, Access access, uint32_t* pa, int* entry = nullptr) {
    const uint32_t as = access == Access::Execute ? ((s.msr & kMsrIs) ? 1u : 0u) : ((s.msr & kMsrDs) ? 1u : 0u);
    const int i = mmu_lookup(s, ea, as, s.pid0 & 0xFF);
    if (entry) {
        *entry = i;
    }
    if (i < 0) {
        return Fault::TlbMiss;
    }
    const TlbEntry& e = s.tlb1[size_t(i)];
    const bool user = (s.msr & kMsrPr) != 0;
    uint32_t need = 0;
    switch (access) {
        case Access::Read:
            need = user ? perm::kUr : perm::kSr;
            break;
        case Access::Write:
            need = user ? perm::kUw : perm::kSw;
            break;
        case Access::Execute:
            need = user ? perm::kUx : perm::kSx;
            break;
    }
    *pa = e.rpn() | (ea & ~e.mask());
    return (e.mas3 & need) ? Fault::None : Fault::Protection;
}

// The reset state of TLB1: entry 0 maps the 4 KB boot page at 0xFFFFF000 to itself, for every access, protected.
inline void mmu_reset(CpuState& s) {
    s.tlb1 = {};
    s.mas = {};
    s.tlb1[0] = TlbEntry{0xC0000100, 0xFFFFF000, 0xFFFFF03F};
}

// -------------------------------------------------------------------------------------------- the timer

// Recomputes when the decrementer next reaches 0.
inline void update_timer_event(CpuState& s) {
    if (!s.timebase_counts() || s.dec_base == 0) {
        s.timer_event = ~uint64_t(0);
        return;
    }
    const uint64_t due = s.dec_base_cycles + s.dec_base;
    s.timer_event = due;
}

// The decrementer reached 0 at `s.timer_event`: TSR[DIS], and the auto-reload from DECAR.
inline void timer_expired(CpuState& s) {
    const uint64_t at = s.timer_event;
    s.tsr |= kTsrDis;
    if ((s.tcr & kTcrAre) && s.decar != 0) {
        s.dec_base = s.decar;
        s.dec_base_cycles = at;
    } else {
        s.dec_base = 0;
        s.dec_base_cycles = at;
    }
    update_timer_event(s);
}

// The SPRs a user-mode program may touch: those whose number has bit 0x10 clear.
constexpr bool spr_privileged(uint16_t spr) {
    return (spr & 0x10) != 0;
}

// ---------------------------------------------------------------------------------------------- interrupts

// Takes an interrupt: the save/restore registers, the MSR (Book E 5.6), and the vector. `srr0` is where execution
// resumes after the handler's return (the faulting instruction, or the next one).
template <class Env>
inline Stop enter_interrupt(CpuState& s, Env& env, Vector v, uint32_t srr0) {
    const Stop stop = env.on_interrupt(v, srr0);
    const uint32_t old_msr = s.msr;
    if (v == Vector::CriticalInput || v == Vector::Watchdog) {
        s.csrr0 = srr0;
        s.csrr1 = old_msr;
        s.msr &= ~(kMsrClearedByInterrupt | kMsrCe | kMsrDe);
    } else if (v == Vector::Debug) {
        s.dsrr0 = srr0;
        s.dsrr1 = old_msr;
        s.msr &= ~(kMsrClearedByInterrupt | kMsrCe | kMsrDe);
    } else if (v == Vector::MachineCheck) {
        s.mcsrr0 = srr0;
        s.mcsrr1 = old_msr;
        s.msr &= ~(kMsrClearedByInterrupt | kMsrCe | kMsrDe | kMsrMe);
    } else {
        s.srr0 = srr0;
        s.srr1 = old_msr;
        s.msr &= ~kMsrClearedByInterrupt;
    }
    s.pc = s.vector_address(v);
    if ((old_msr ^ s.msr) & (kMsrPr | kMsrIs | kMsrDs)) {
        env.translation_changed();
    }
    return stop;
}

// A program interrupt for the instruction at `pc` with ESR = `esr` (illegal, privileged, trap).
template <class Env>
inline Stop program_interrupt(CpuState& s, Env& env, uint32_t pc, uint32_t esr) {
    s.esr = esr;
    return enter_interrupt(s, env, Vector::Program, pc);
}

// The interrupt a data access's fault calls for, at the instruction at `pc`.
template <class Env>
inline Stop data_fault(CpuState& s, Env& env, Fault fault, uint32_t pc, uint32_t ea, bool store) {
    s.dear = ea;
    s.esr = store ? kEsrSt : 0;
    switch (fault) {
        case Fault::TlbMiss: {
            // MAS registers loaded from MAS4's defaults, for the handler's tlbwe
            const uint32_t mas4 = s.mas[4];
            const uint32_t as = (s.msr & kMsrDs) ? 1u : 0u;
            s.mas[0] = (mas4 & 0x30000000) | ((s.mas[0] & 0x1F) << 16) | (s.mas[0] & 0x1F);
            s.mas[1] = 0x80000000 | ((s.pid0 & 0xFF) << 16) | (as << 12) | (mas4 & 0x00000F00);
            s.mas[2] = (ea & 0xFFFFF000) | (mas4 & 0x3F);
            s.mas[3] = 0;
            s.mas[6] = ((s.pid0 & 0xFF) << 16) | as;
            return enter_interrupt(s, env, Vector::DataTlbError, pc);
        }
        case Fault::Protection:
            return enter_interrupt(s, env, Vector::DataStorage, pc);
        case Fault::Bus:
        case Fault::None:
            break;
    }
    if (!(s.msr & kMsrMe)) {
        return Stop{StopKind::Checkstop, pc, ea};
    }
    s.mcsr = store ? 0x00000020 : 0x00000040;  // the bus error on a store / on a load
    return enter_interrupt(s, env, Vector::MachineCheck, pc);
}

template <class Env>
inline Stop fetch_fault(CpuState& s, Env& env, Fault fault, uint32_t pc) {
    switch (fault) {
        case Fault::TlbMiss: {
            const uint32_t mas4 = s.mas[4];
            const uint32_t as = (s.msr & kMsrIs) ? 1u : 0u;
            s.mas[0] = (mas4 & 0x30000000) | ((s.mas[0] & 0x1F) << 16) | (s.mas[0] & 0x1F);
            s.mas[1] = 0x80000000 | ((s.pid0 & 0xFF) << 16) | (as << 12) | (mas4 & 0x00000F00);
            s.mas[2] = (pc & 0xFFFFF000) | (mas4 & 0x3F);
            s.mas[3] = 0;
            s.mas[6] = ((s.pid0 & 0xFF) << 16) | as;
            return enter_interrupt(s, env, Vector::InstructionTlbError, pc);
        }
        case Fault::Protection:
            s.esr = 0;
            return enter_interrupt(s, env, Vector::InstructionStorage, pc);
        case Fault::Bus:
        case Fault::None:
            break;
    }
    if (!(s.msr & kMsrMe)) {
        return Stop{StopKind::Checkstop, pc, pc};
    }
    s.mcsr = 0x00000080;  // the bus error on a fetch
    return enter_interrupt(s, env, Vector::MachineCheck, pc);
}

// ------------------------------------------------------------------------------------------- SPRs, MSR

template <class Env>
inline void write_msr(CpuState& s, Env& env, uint32_t value) {
    const uint32_t old = s.msr;
    s.msr = value;
    if ((old ^ value) & (kMsrPr | kMsrIs | kMsrDs)) {
        env.translation_changed();
    }
}

// mfspr: false for an SPR the core does not implement
inline bool read_spr(const CpuState& s, uint16_t n, uint32_t* v) {
    switch (n) {
        case spr::kXer: *v = s.xer; return true;
        case spr::kLr: *v = s.lr; return true;
        case spr::kCtr: *v = s.ctr; return true;
        case spr::kDec: *v = s.decrementer(); return true;
        case spr::kSrr0: *v = s.srr0; return true;
        case spr::kSrr1: *v = s.srr1; return true;
        case spr::kPid0: *v = s.pid0; return true;
        case spr::kDecar: *v = s.decar; return true;
        case spr::kCsrr0: *v = s.csrr0; return true;
        case spr::kCsrr1: *v = s.csrr1; return true;
        case spr::kDsrr0: *v = s.dsrr0; return true;
        case spr::kDsrr1: *v = s.dsrr1; return true;
        case spr::kMcsrr0: *v = s.mcsrr0; return true;
        case spr::kMcsrr1: *v = s.mcsrr1; return true;
        case spr::kMcsr: *v = s.mcsr; return true;
        case spr::kDear: *v = s.dear; return true;
        case spr::kEsr: *v = s.esr; return true;
        case spr::kIvpr: *v = s.ivpr; return true;
        case spr::kUsprg0: *v = s.usprg0; return true;
        case spr::kTbl: *v = uint32_t(s.timebase()); return true;
        case spr::kTbu: *v = uint32_t(s.timebase() >> 32); return true;
        case spr::kPir: *v = s.pir; return true;
        case spr::kPvr: *v = 0x81150000; return true;  // e200z6
        case spr::kSvr: *v = 0; return true;
        case spr::kTsr: *v = s.tsr; return true;
        case spr::kTcr: *v = s.tcr; return true;
        case spr::kSpefscr: *v = s.spefscr; return true;
        case spr::kHid0: *v = s.hid0; return true;
        case spr::kHid1: *v = s.hid1; return true;
        case spr::kL1Csr0: *v = s.l1csr0; return true;
        case spr::kL1Csr1: *v = s.l1csr1; return true;
        case spr::kBucsr: *v = s.bucsr; return true;
        case spr::kL1Cfg0: *v = 0x00980B20; return true;  // 32 KB unified, 8-way, 32-byte lines
        case spr::kL1Cfg1: *v = 0; return true;
        case spr::kMmuCsr0: *v = 0; return true;
        case spr::kMmuCfg: *v = 0x00000184; return true;   // one TLB (TLB1), 8-bit PID
        case spr::kTlb0Cfg: *v = 0; return true;
        case spr::kTlb1Cfg: *v = 0x0B010000u | uint32_t(kTlb1Entries); return true;  // 4 KB .. 4 GB pages
        case spr::kMas0: *v = s.mas[0]; return true;
        case spr::kMas1: *v = s.mas[1]; return true;
        case spr::kMas2: *v = s.mas[2]; return true;
        case spr::kMas3: *v = s.mas[3]; return true;
        case spr::kMas4: *v = s.mas[4]; return true;
        case spr::kMas6: *v = s.mas[6]; return true;
        default: break;
    }
    if (n >= spr::kIvor0 && n <= spr::kIvor15) {
        *v = s.ivor[size_t(n - spr::kIvor0)];
        return true;
    }
    if (n >= spr::kIvor32 && n <= spr::kIvor34) {
        *v = s.ivor_spe[size_t(n - spr::kIvor32)];
        return true;
    }
    if (n >= spr::kSprg4R && n <= spr::kSprg7R) {
        *v = s.sprg[size_t(n - spr::kSprg4R + 4)];
        return true;
    }
    if (n >= spr::kSprg0 && n <= spr::kSprg7) {
        *v = s.sprg[size_t(n - spr::kSprg0)];
        return true;
    }
    return false;
}

// mtspr: false for an SPR the core does not implement (or one that is read-only)
template <class Env>
inline bool write_spr(CpuState& s, Env& env, uint16_t n, uint32_t v) {
    switch (n) {
        case spr::kXer: s.xer = v & 0xE000007F; return true;
        case spr::kLr: s.lr = v; return true;
        case spr::kCtr: s.ctr = v; return true;
        case spr::kDec:
            s.set_decrementer(v);
            update_timer_event(s);
            return true;
        case spr::kSrr0: s.srr0 = v; return true;
        case spr::kSrr1: s.srr1 = v; return true;
        case spr::kPid0:
            s.pid0 = v & 0xFF;
            env.translation_changed();
            return true;
        case spr::kDecar: s.decar = v; return true;
        case spr::kCsrr0: s.csrr0 = v; return true;
        case spr::kCsrr1: s.csrr1 = v; return true;
        case spr::kDsrr0: s.dsrr0 = v; return true;
        case spr::kDsrr1: s.dsrr1 = v; return true;
        case spr::kMcsrr0: s.mcsrr0 = v; return true;
        case spr::kMcsrr1: s.mcsrr1 = v; return true;
        case spr::kMcsr: s.mcsr &= ~v; return true;  // write 1 to clear
        case spr::kDear: s.dear = v; return true;
        case spr::kEsr: s.esr = v; return true;
        case spr::kIvpr: s.ivpr = v & 0xFFFF0000; return true;
        case spr::kUsprg0: s.usprg0 = v; return true;
        case spr::kTblW:
            s.set_timebase((s.timebase() & 0xFFFFFFFF00000000ull) | v);
            return true;
        case spr::kTbuW:
            s.set_timebase((s.timebase() & 0xFFFFFFFFull) | (uint64_t(v) << 32));
            return true;
        case spr::kPir: s.pir = v; return true;
        case spr::kTsr: s.tsr &= ~v; return true;  // write 1 to clear
        case spr::kTcr: s.tcr = v; return true;
        case spr::kSpefscr: s.spefscr = v; return true;
        case spr::kHid0: {
            // the timebase and decrementer freeze or resume at their present values
            const uint64_t tb = s.timebase();
            const uint32_t dec = s.decrementer();
            s.hid0 = v;
            s.set_timebase(tb);
            s.set_decrementer(dec);
            update_timer_event(s);
            return true;
        }
        case spr::kHid1: s.hid1 = v; return true;
        case spr::kL1Csr0: s.l1csr0 = v & ~0x00000006u; return true;  // CINV, CABT complete at once
        case spr::kL1Csr1: s.l1csr1 = v & ~0x00000006u; return true;
        case spr::kBucsr: s.bucsr = v & ~0x00000200u; return true;   // BBFI completes at once
        case spr::kMmuCsr0: return true;
        case spr::kMas0: s.mas[0] = v; return true;
        case spr::kMas1: s.mas[1] = v; return true;
        case spr::kMas2: s.mas[2] = v; return true;
        case spr::kMas3: s.mas[3] = v; return true;
        case spr::kMas4: s.mas[4] = v; return true;
        case spr::kMas6: s.mas[6] = v; return true;
        default: break;
    }
    if (n >= spr::kIvor0 && n <= spr::kIvor15) {
        s.ivor[size_t(n - spr::kIvor0)] = v & 0xFFF0;
        return true;
    }
    if (n >= spr::kIvor32 && n <= spr::kIvor34) {
        s.ivor_spe[size_t(n - spr::kIvor32)] = v & 0xFFF0;
        return true;
    }
    if (n >= spr::kSprg0 && n <= spr::kSprg7) {
        s.sprg[size_t(n - spr::kSprg0)] = v;
        return true;
    }
    return false;
}

// ------------------------------------------------------------------------------------------ the TLB instructions

template <class Env>
inline void tlb_write(CpuState& s, Env& env) {
    if (((s.mas[0] >> 28) & 3) != 1) {
        return;  // TLB0 is not implemented: the write is ignored
    }
    TlbEntry& e = s.tlb1[(s.mas[0] >> 16) & (kTlb1Entries - 1)];
    e.mas1 = s.mas[1] & 0xC0FF1F00;
    e.mas2 = s.mas[2] & 0xFFFFF03F;
    e.mas3 = s.mas[3] & 0xFFFFF3FF;
    env.translation_changed();
}

inline void tlb_read(CpuState& s) {
    if (((s.mas[0] >> 28) & 3) != 1) {
        s.mas[1] = s.mas[2] = s.mas[3] = 0;
        return;
    }
    const TlbEntry& e = s.tlb1[(s.mas[0] >> 16) & (kTlb1Entries - 1)];
    s.mas[1] = e.mas1;
    s.mas[2] = e.mas2;
    s.mas[3] = e.mas3;
}

inline void tlb_search(CpuState& s, uint32_t ea) {
    const uint32_t pid = (s.mas[6] >> 16) & 0xFF;
    const uint32_t as = s.mas[6] & 1;
    const int i = mmu_lookup(s, ea, as, pid);
    if (i >= 0) {
        const TlbEntry& e = s.tlb1[size_t(i)];
        s.mas[0] = 0x10000000 | (uint32_t(i) << 16) | (s.mas[0] & 0x1F);
        s.mas[1] = e.mas1;
        s.mas[2] = e.mas2;
        s.mas[3] = e.mas3;
        return;
    }
    const uint32_t mas4 = s.mas[4];
    s.mas[0] = (mas4 & 0x30000000) | ((s.mas[0] & 0x1F) << 16) | (s.mas[0] & 0x1F);
    s.mas[1] = (pid << 16) | (as << 12) | (mas4 & 0x00000F00);
    s.mas[2] = (ea & 0xFFFFF000) | (mas4 & 0x3F);
    s.mas[3] = 0;
}

template <class Env>
inline void tlb_invalidate(CpuState& s, Env& env, uint32_t ea) {
    if (((ea >> 3) & 3) != 1) {
        return;  // only TLB1 exists
    }
    const bool all = (ea & 0x4) != 0;
    for (TlbEntry& e : s.tlb1) {
        if (e.valid() && !e.iprot() && (all || (ea & e.mask() & 0xFFFFF000) == (e.epn() & 0xFFFFF000))) {
            e.mas1 &= ~0x80000000u;
        }
    }
    env.translation_changed();
}

}  // namespace sim::e200
