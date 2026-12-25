#include "c166/cpu.h"

#include <algorithm>
#include <utility>

#include "c166/decode.h"
#include "c166/interp.h"
#include "c166/machine.h"
#include "c166/recorder.h"
#include "common/model_gap.h"

namespace sim::c166 {

namespace {

sim::model_gap::Once<1> mac_gap;
sim::model_gap::Once<1> power_down_gap;

// The machine's memory, with somebody looking on.
struct Recorded {
    Machine& machine;
    Recorder& recorder;
    const Insn& in;
    const uint32_t pc;

    uint8_t read8(uint32_t address) {
        recorder.accessed(pc, in, address, 1, false);
        return machine.read8(address);
    }
    uint16_t read16(uint32_t address) {
        recorder.accessed(pc, in, address, 2, false);
        return machine.read16(address);
    }
    void write8(uint32_t address, uint8_t value) {
        recorder.accessed(pc, in, address, 1, true);
        machine.write8(address, value);
    }
    void write16(uint32_t address, uint16_t value) {
        recorder.accessed(pc, in, address, 2, true);
        machine.write16(address, value);
    }
    void push(uint16_t value) { machine.push(value); }
    uint16_t pop() { return machine.pop(); }
};

// `Memory` is the machine, or that.
template <class Memory>
struct Exec : Interp<Memory> {
    using Base = Interp<Memory>;
    using Base::go;
    using Base::s;
    Core& core;
    Machine& m;  // for all but its memory
    const Insn& in;

    Exec(Core& owner, Machine& machine, Memory& memory, const Insn& insn)
        : Base(memory, owner.s), core(owner), m(machine), in(insn) {}

    // perform()'s jumps come here, not to Interp's.
    void branch(const Insn& insn, bool taken) const {
        if (!taken) {
            return;
        }
        const auto at = uint16_t(s.pc - 2u * insn.words);
        go(insn.target);
        if (insn.target == at && insn.op == Op::Jmpr && s.ext_left == 0 && !m.watching()) {
            // `jmpr cc, $`: nothing but an interrupt ends it, and none comes before the limit
            s.cycles = std::max(s.cycles, core.limit);
        }
    }
    // One instruction of an EXT's is done.
    void end_ext() const {
        if (s.ext_left != 0 && --s.ext_left == 0) {
            s.ext = ExtKind::None;
            s.ext_regs = false;
            s.ext_value = 0;
        }
    }

    Stop run() const;
};

template <class Memory>
Stop Exec<Memory>::run() const {
    const uint32_t at = s.pc;
    s.cycles += in.cycles;
    s.pc = (at & 0xFF'0000) | uint16_t(at + 2u * in.words);
    // Tried first, not from a case below: most instructions are its, and would be switched on twice.
    if (perform(*this, in)) {
        end_ext();
        return Stop{};
    }

    const auto ip = [this] { return uint16_t(s.pc); };
    switch (in.op) {
        case Op::Illegal:
        case Op::Mac:
            if (in.op == Op::Mac) {
                sim::model_gap::warn(mac_gap, "c166: a MAC instruction at {:06X}: that unit is not modelled", at);
            }
            s.pc = at;
            s.cycles -= in.cycles;
            return Stop{StopKind::Illegal, at};

        case Op::Pcall: {
            const uint16_t v = this->template read<2>(in.a);
            semantics::set_moved<2>(*this, v);
            m.push(v);
            m.push(ip());
            go(in.target);
            break;
        }
        case Op::Trap:
            m.enter_trap(in.aux, false);
            break;
        case Op::Retp: {
            const uint16_t offset = m.pop();
            const uint16_t v = m.pop();
            semantics::set_moved<2>(*this, v);
            this->template write<2>(in.a, v);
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

        case Op::Ext:
            s.ext_left = in.aux;
            s.ext_regs = in.ext_regs;
            s.ext = in.ext;
            s.ext_value = in.ext == ExtKind::None ? uint16_t{0} : this->template read<2>(in.b);
            return Stop{};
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

        case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp: case Op::Xor: case Op::And:
        case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg: case Op::Cpl: case Op::CmpAdd:
        case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu:
        case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior: case Op::Bclr: case Op::Bset:
        case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp: case Op::Bfld:
        case Op::Jmpr: case Op::Jmpa: case Op::Jmpi: case Op::Jmps: case Op::Jb: case Op::Jbc: case Op::Jnb:
        case Op::Jnbs: case Op::Calla: case Op::Calli: case Op::Callr: case Op::Calls: case Op::Ret: case Op::Rets:
        case Op::Push: case Op::Pop: case Op::Scxt: case Op::Nop:
            break;  // perform() did it
    }

    end_ext();
    return Stop{};
}

template <class NextInsn, class Run>
Stop run_core(Core& c, Machine& m, NextInsn&& next_insn, Run&& run) {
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
        const Stop stop = run(*in);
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

Op call_before(const Core& c, uint32_t ret) {
    Insn in;
    if (fetch(c, ret - 4, in) && in.words == 2) {
        if (in.op == Op::Calls) {
            return Op::Calls;
        }
        if (in.op == Op::Calla || in.op == Op::Pcall) {
            return Op::Calla;
        }
    }
    return fetch(c, ret - 2, in) && (in.op == Op::Callr || in.op == Op::Calli) ? Op::Calla : Op::Illegal;
}

void DecodeCache::fill(const Core& c, uint32_t pc, Insn& in) {
    in = decode(pc, code_word(c, pc), code_word(c, (pc & 0xFF'0000) | uint16_t(pc + 2)));
}

Stop execute(Core& c, Machine& m, const Insn& in) {
    return Exec<Machine>(c, m, m, in).run();
}

Stop interpret(Core& c, Machine& m) {
    Insn in;
    return run_core(
        c, m, [&](uint32_t pc) { return fetch(c, pc, in) ? &in : nullptr; },
        [&](const Insn& insn) { return execute(c, m, insn); });
}

namespace {
template <class Run>
Stop run_decoded(Core& c, Machine& m, Run&& run) {
    DecodeCache& cache = m.decode_cache();
    Insn in;
    return run_core(
        c, m,
        [&](uint32_t pc) -> const Insn* {
            if (in_flash(pc)) {
                return &cache.get(c, pc);
            }
            return fetch(c, pc, in) ? &in : nullptr;
        },
        std::forward<Run>(run));
}
}  // namespace

Stop run_blocks(Core& c, Machine& m) {
    return run_decoded(c, m, [&](const Insn& in) { return execute(c, m, in); });
}

Stop run_recorded(Core& c, Machine& m, Recorder& recorder) {
    return run_decoded(c, m, [&](const Insn& in) {
        const uint32_t at = c.s.pc;
        Recorded memory{m, recorder, in, at};
        const Stop stop = Exec<Recorded>(c, m, memory, in).run();
        if (stop.kind != StopKind::Illegal) {
            recorder.executed(c, at, in, c.s.pc);
        }
        return stop;
    });
}

}  // namespace sim::c166
