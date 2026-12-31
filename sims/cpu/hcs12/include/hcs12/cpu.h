// The CPU12 core: running one instruction (execute_insn: semantics.h over numbers, and what is the machine's) and the run
// loop every engine shares (run_core).
//
// The environment is a template parameter, so memory accesses inline and the loop has no virtual calls. It must
// provide (duck-typed):
//
//   uint8_t  fetch(uint16_t addr)          a code byte (no side effects)
//   uint8_t  read(uint16_t addr)           a data read (device registers may have side effects)
//   void     write(uint16_t addr, uint8_t)
//   uint64_t cycle_limit() const           run until CpuState::cycles reaches it (re-read every instruction: the
//                                          machine lowers it when a device access moves an event earlier)
//   bool     irq_pending() const           an enabled interrupt source is asserted
//   uint16_t irq_vector() const            the vector address of the highest-priority one
//   uint16_t vector_base() const           the page the vectors are in (IVBR)
//   uint8_t  page() const, void set_page(uint8_t)    PPAGE, for CALL and RTC
//   uint8_t* ram(uint16_t at, unsigned size)         those bytes, if they are all RAM and nobody watches them; or null
//   void     background(uint16_t pc)       a BGND at pc, which nobody is there to enter
//   bool     watching() const              any pc watch is set (cheap test before pc_watched)
//   bool     pc_watched(uint16_t pc) const
//
// An interrupt stacks the return address, Y, X, B:A and the CCR; an RTI with another pending goes through a full exit and
// entry here (17 cycles), where the part saves itself the stacking (11).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "hcs12/cpu_state.h"
#include "hcs12/interp.h"
#include "hcs12/isa.h"
#include "hcs12/semantics.h"

namespace sim::hcs12 {

inline constexpr uint16_t kVectorSwi = 0xF6;
inline constexpr uint16_t kVectorTrap = 0xF8;

template <class Env>
inline void stack_registers(CpuState& s, Env& env) {
    constexpr unsigned kFrame = 9;
    if (uint8_t* const to = env.ram(uint16_t(s.sp - kFrame), kFrame)) {
        const std::array<uint8_t, kFrame> frame{s.ccr, s.b(), s.a(), uint8_t(s.x >> 8), uint8_t(s.x), uint8_t(s.y >> 8), uint8_t(s.y),
                                                uint8_t(s.pc >> 8), uint8_t(s.pc)};
        std::ranges::copy(frame, to);
        s.sp = uint16_t(s.sp - kFrame);
        return;
    }
    Interp d{env, s};
    semantics::push<2>(d, uint32_t{s.pc});
    semantics::push<2>(d, uint32_t{s.y});
    semantics::push<2>(d, uint32_t{s.x});
    semantics::push<2>(d, (uint32_t{s.b()} << 8) | s.a());
    semantics::push<1>(d, uint32_t{s.ccr});
}

// s.pc is the address to return to. 9 cycles (its caller's to count when it is an instruction's).
template <class Env>
inline void enter_exception(CpuState& s, Env& env, uint16_t vector) {
    stack_registers(s, env);
    s.set_flag(ccr::kI, true);
    s.pc = uint16_t(Interp{env, s}.template load<2>(vector));
}

template <class Env>
inline void enter_interrupt(CpuState& s, Env& env) {
    if (s.stacked) {  // woken from WAI: 5 cycles to the handler
        s.stacked = false;
        s.set_flag(ccr::kI, true);
        s.pc = uint16_t(Interp{env, s}.template load<2>(env.irq_vector()));
        s.cycles += 5;
        return;
    }
    enter_exception(s, env, env.irq_vector());
    s.cycles += 9;
}

namespace fuzzy {

// The part stops these for an interrupt and goes on after it; here one runs to its end, and an interrupt waits. What the
// manual says "may be altered" is not.

template <class D>
void membership(D& d, CpuState& s) {
    const uint32_t from = d.template load<1>(s.x);
    const uint32_t to = d.template load<1>(uint16_t(s.x + 1));
    const uint32_t rise = d.template load<1>(uint16_t(s.x + 2));
    const uint32_t fall = d.template load<1>(uint16_t(s.x + 3));
    const uint32_t a = s.a();
    uint32_t grade = 0;
    if (a >= from && a <= to) {  // (a slope of 0 is vertical)
        grade = std::min({rise == 0 ? 0xFFu : (a - from) * rise, fall == 0 ? 0xFFu : (to - a) * fall, 0xFFu});
    }
    d.template store<1>(s.y, grade);
    s.x = uint16_t(s.x + 4);
    s.y = uint16_t(s.y + 1);
}

// REV, whose lists are of offsets from Y, and REVW, whose are of addresses, with a weight for each rule at Y when C is set.
// 3 cycles an element, and 2 for each weight.
template <unsigned S, class D>
void evaluate_rules(D& d, CpuState& s) {
    constexpr uint32_t kEnd = S == 1 ? 0xFF : 0xFFFF;
    constexpr uint32_t kSeparator = kEnd - 1;
    const bool weighted = S == 2 && s.flag(ccr::kC);
    bool first_weight = true;
    for (;;) {
        const uint32_t e = d.template load<S>(s.x);
        s.x = uint16_t(s.x + S);
        s.cycles += 3;
        if (e == kEnd) {
            return;
        }
        if (e == kSeparator) {
            const bool to_consequents = !s.flag(ccr::kV);
            s.set_flag(ccr::kV, to_consequents);
            if (!to_consequents) {
                s.set_a(0xFF);
            } else if (weighted) {  // (Y stays at the weight last used)
                s.y = uint16_t(s.y + (first_weight ? 0 : 1));
                first_weight = false;
                s.set_a(uint8_t((s.a() * (d.template load<1>(s.y) + 1)) >> 8));
                s.cycles += 2;
            }
            continue;
        }
        const auto at = uint16_t(S == 1 ? s.y + e : e);
        const uint32_t v = d.template load<1>(at);
        if (!s.flag(ccr::kV)) {
            s.set_a(uint8_t(std::min<uint32_t>(s.a(), v)));
        } else if (s.a() > v) {
            d.template store<1>(at, s.a());
        }
    }
}

// 7 cycles an element. B = 0 is 256 of them.
template <class D>
void weighted_average(D& d, CpuState& s, uint32_t products, uint16_t weights) {
    uint8_t left = s.b();
    do {
        const uint32_t f = d.template load<1>(s.y);
        products += d.template load<1>(s.x) * f;
        weights = uint16_t(weights + f);
        s.x = uint16_t(s.x + 1);
        s.y = uint16_t(s.y + 1);
        s.cycles += 7;
    } while (--left != 0);
    s.y = uint16_t(products >> 16);
    s.d = uint16_t(products);
    s.x = weights;
    s.set_flag(ccr::kZ, true);
}

}  // namespace fuzzy

// Executes one decoded instruction at s.pc: semantics.h over numbers, and what is the machine's. Returns StopKind::None, or
// Sleep/StopMode.
template <class Env>
[[gnu::always_inline]] inline Stop execute_insn(CpuState& s, Env& env, const Insn& in) {
    const uint16_t pc = s.pc;
    s.pc = in.next;
    s.cycles += in.cycles;

    Interp d{env, s};
    if (perform(d, in)) {
        return Stop{};
    }
    switch (in.op) {
        case Op::Call: {
            Operand o = in.src;
            const bool indirect = is_indirect(o.mode);
            if (indirect) {  // the address and the page are behind the pointer
                o.mode = o.mode == Mode::Indirect ? Mode::Offset : Mode::AddD;
            }
            const uint32_t at = semantics::address(d, in, o);
            const uint32_t to = indirect ? d.template load<2>(at) : at;
            const uint32_t page = indirect ? d.template load<1>(uint16_t(at + 2)) : in.mask;
            semantics::push<2>(d, uint32_t{s.pc});
            semantics::push<1>(d, uint32_t{env.page()});
            env.set_page(uint8_t(page));
            s.pc = uint16_t(to);
            break;
        }
        case Op::Rtc: {
            const uint32_t page = semantics::pull<1>(d);
            s.pc = uint16_t(semantics::pull<2>(d));
            env.set_page(uint8_t(page));
            break;
        }
        case Op::Rti: {
            // (no delay for the I bit: an interrupt that waits is taken at once)
            s.ccr = uint8_t(semantics::pull<1>(d) & (s.ccr | uint8_t(~ccr::kX)));
            const uint32_t ba = semantics::pull<2>(d);
            s.d = uint16_t((ba << 8) | (ba >> 8));
            s.x = uint16_t(semantics::pull<2>(d));
            s.y = uint16_t(semantics::pull<2>(d));
            s.pc = uint16_t(semantics::pull<2>(d));
            break;
        }
        case Op::Swi: enter_exception(s, env, uint16_t(env.vector_base() | kVectorSwi)); break;
        case Op::Trap: enter_exception(s, env, uint16_t(env.vector_base() | kVectorTrap)); break;
        case Op::Bgnd: env.background(pc); break;
        case Op::Wai:
            stack_registers(s, env);
            s.stacked = true;
            return Stop{StopKind::Sleep, s.pc, 0};
        case Op::Stop:
            if (s.flag(ccr::kS)) {
                break;  // disabled: a NOP
            }
            s.cycles += 7;
            stack_registers(s, env);
            s.stacked = true;
            return Stop{StopKind::StopMode, s.pc, 0};
        case Op::Mem: fuzzy::membership(d, s); break;
        case Op::Rev: fuzzy::evaluate_rules<1>(d, s); break;
        case Op::Revw: fuzzy::evaluate_rules<2>(d, s); break;
        case Op::Wav: fuzzy::weighted_average(d, s, 0, 0); break;
        case Op::Wavr: {  // the rest of a WAV that something else than this core interrupted
            const uint32_t products_high = semantics::pull<2>(d);
            const uint32_t products = (products_high << 16) | semantics::pull<2>(d);
            fuzzy::weighted_average(d, s, products, uint16_t(semantics::pull<2>(d)));
            break;
        }
        case Op::Nop: case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne:
        case Op::Beq: case Op::Bvc: case Op::Bvs: case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt:
        case Op::Ble: case Op::Dbeq: case Op::Dbne: case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne:
        case Op::Brset: case Op::Brclr: case Op::Jmp: case Op::Jsr: case Op::Bsr: case Op::Rts: case Op::Ld:
        case Op::St: case Op::Add: case Op::Adc: case Op::Sub: case Op::Sbc: case Op::Cmp: case Op::And: case Op::Bit:
        case Op::Eor: case Op::Or: case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm: case Op::Lea:
        case Op::Psh: case Op::Pul: case Op::Tfr: case Op::Exg: case Op::Inr: case Op::Der: case Op::Neg: case Op::Com:
        case Op::Inc: case Op::Dec: case Op::Lsr: case Op::Rol: case Op::Ror: case Op::Asr: case Op::Asl: case Op::Clr:
        case Op::Tst: case Op::Bset: case Op::Bclr: case Op::Lsrd: case Op::Asld: case Op::Mov: case Op::Mul:
        case Op::Emul: case Op::Emuls: case Op::Idiv: case Op::Idivs: case Op::Fdiv: case Op::Ediv: case Op::Edivs:
        case Op::Emacs: case Op::Daa: case Op::Tbl: case Op::Etbl: case Op::Andcc: case Op::Orcc:
            break;  // perform() did it
    }
    return Stop{};
}

// What comes before each instruction, in every engine and in this order. `stop` is set when the run ends here; true when
// something else than the instruction at s.pc was done or is to be.
template <class Env>
[[gnu::always_inline]] inline bool before_insn(CpuState& s, Env& env, Stop& stop) {
    if (s.cycles >= env.cycle_limit()) {
        stop = {StopKind::Limit, s.pc, 0};
        return true;
    }
    const bool inhibit = s.irq_inhibit;
    s.irq_inhibit = false;
    if (!inhibit && !s.flag(ccr::kI) && env.irq_pending()) {
        enter_interrupt(s, env);
        return true;
    }
    if (env.watching() && int32_t(s.pc) != s.skip_watch_pc && env.pc_watched(s.pc)) {
        stop = {StopKind::Watch, s.pc, 0};
        s.irq_inhibit = inhibit;  // (it has not run yet)
        return true;
    }
    s.skip_watch_pc = -1;
    return false;
}

// The run loop of the engines that take one instruction at a time (`next_insn(pc)` decodes it, or has done).
template <class Env, class NextInsn>
inline Stop run_core(CpuState& s, Env& env, NextInsn&& next_insn) {
    for (;;) {
        Stop stop;
        if (before_insn(s, env, stop)) {
            if (stop.kind != StopKind::None) {
                return stop;
            }
            continue;
        }
        stop = execute_insn(s, env, next_insn(s.pc));
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

// The interpreter: decodes every instruction as it runs it.
template <class Env>
inline Stop interpret(CpuState& s, Env& env) {
    return run_core(s, env, [&env](uint16_t pc) { return decode(pc, [&env](uint16_t addr) { return env.fetch(addr); }); });
}

}  // namespace sim::hcs12
