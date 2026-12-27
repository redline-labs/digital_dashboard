// The Cortex-A9 core: one instruction (execute_insn: what it does is in semantics.h, or here where it is about the
// machine itself, or floating point) and the run loop every engine shares (run_core).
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

#include <array>
#include <bit>
#include <cstdint>

#include "armv7/cpu_state.h"
#include "armv7/fp.h"
#include "armv7/interp.h"
#include "armv7/isa.h"
#include "armv7/neon.h"
#include "armv7/semantics.h"
#include "armv7/system.h"
#include "common/model_gap.h"

namespace sim::armv7 {

// ------------------------------------------------------------------------------------------- execute_insn

// What semantics.h does not have: the instructions about the machine itself, and the VFP and Advanced SIMD.
namespace detail {

template <class Env>
struct Exec {
    CpuState& s;
    Env& env;
    const Insn& in;
    uint32_t pc;        // this instruction's address
    bool thumb;
    uint32_t spsr_now;  // the CPSR as an exception taken by this instruction saves it

    Stop undefined() {
        return undefined_insn(s, env, pc, thumb, spsr_now);
    }
    Stop abort(Fault f, uint32_t va, bool write) {
        return data_abort(s, env, f, va, write, pc, spsr_now);
    }

    // LDM and STM of the User mode's registers, and the LDM that returns from an exception (^).
    Stop block_transfer(bool load) {
        const auto count = uint32_t(std::popcount(in.reglist));
        const uint32_t base = s.r[in.rn];
        const bool p = in.has(flag::kP);
        const bool u = in.has(flag::kU);
        uint32_t addr = u ? (p ? base + 4 : base) : (p ? base - 4 * count : base - 4 * count + 4);
        const uint32_t new_base = u ? base + 4 * count : base - 4 * count;
        if ((addr & 3) != 0) {
            return abort({fs::kAlignment, 0}, addr, !load);
        }
        const bool user_bank = in.has(flag::kUser);
        if (in.has(flag::kReturn) && !s.has_spsr()) {
            return undefined();
        }
        uint32_t values[16] = {};
        for (unsigned i = 0; i < 16; ++i) {
            if ((in.reglist & (1u << i)) == 0) {
                continue;
            }
            if (load) {
                if (const Fault f = env.load(addr, 4, &values[i], false); f) {
                    return abort(f, addr, false);
                }
            } else {
                const uint32_t v = i == 15 ? pc_read(pc, thumb) : user_bank ? user_reg(s, i) : s.r[i];
                if (const Fault f = env.store(addr, 4, v, false); f) {
                    return abort(f, addr, true);
                }
            }
            addr += 4;
        }
        if (in.has(flag::kW) && !(load && (in.reglist & (1u << in.rn)) != 0)) {
            s.r[in.rn] = new_base;
        }
        if (!load) {
            return {};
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
        if ((in.reglist & 0x8000) != 0) {
            if (in.has(flag::kReturn)) {
                return exception_return(s, env, values[15]) ? Stop{} : undefined();
            }
            bx_write_pc(s, values[15]);
        }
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

    // ---- the dispatch

    Stop run() {
        switch (in.op) {
            case Op::Undefined: return undefined();

            case Op::It: s.set_itstate(in.reglist); return {};
            case Op::Ldm: return block_transfer(true);
            case Op::Stm: return block_transfer(false);
            case Op::Clrex: env.exclusive_clear(); return {};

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

            // semantics.h has the rest
            case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc: case Op::Rsc:
            case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Orr: case Op::Mov: case Op::Bic: case Op::Mvn:
            case Op::Orn: case Op::Movw: case Op::Movt: case Op::Mul: case Op::Mla: case Op::Mls: case Op::Umull:
            case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal: case Op::Smulxy: case Op::Smlaxy:
            case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy: case Op::Smuad: case Op::Smusd: case Op::Smlad:
            case Op::Smlsd: case Op::Smlald: case Op::Smlsld: case Op::Smmul: case Op::Smmla: case Op::Smmls: case Op::Qadd:
            case Op::Qsub: case Op::Qdadd: case Op::Qdsub: case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16:
            case Op::Parallel: case Op::Clz: case Op::Rev: case Op::Rev16: case Op::Revsh: case Op::Rbit: case Op::Sel:
            case Op::Usad8: case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb: case Op::Sxth: case Op::Sxtb16:
            case Op::Uxtb: case Op::Uxth: case Op::Uxtb16: case Op::Bfc: case Op::Bfi: case Op::Sbfx: case Op::Ubfx:
            case Op::B: case Op::Bl: case Op::BlxImm: case Op::Bx: case Op::BlxReg: case Op::Cbz: case Op::Cbnz:
            case Op::Tbb: case Op::Tbh: case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Ldrd:
            case Op::Str: case Op::Strb: case Op::Strh: case Op::Strd: case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh:
            case Op::Ldrexd: case Op::Strex: case Op::Strexb: case Op::Strexh: case Op::Strexd: case Op::Swp: case Op::Swpb:
            case Op::Pld: case Op::Pli: case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Isb:
            case Op::Count_:
                break;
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
    Interp<Env> numbers{s, env, pc, thumb, in_it, spsr_now};
    if (perform(numbers, in)) {
        return numbers.stop;
    }
    return detail::Exec<Env>{s, env, in, pc, thumb, spsr_now}.run();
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
