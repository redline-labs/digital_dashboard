#include "jit/trace.h"

#include <algorithm>

#include "c166/decode.h"

namespace sim::c166::jit {

namespace {

// Long: a good part of an interrupt handler. Short: what is left before a limit is on average half of one, interpreted.
constexpr size_t max_steps(Tier tier) {
    return tier == Tier::Long ? 96 : 8;
}

constexpr size_t kMaxPasses = 4;  // (8 gained nothing more on the Black Box's filters)

constexpr Place constant(uint16_t v) {
    return {.kind = Place::Kind::Constant, .value = v};
}
constexpr Place never() {
    return {};
}

int32_t core_offset(const Core& core, const uint8_t* host) {
    return int32_t(host - reinterpret_cast<const uint8_t*>(&core));
}

// A CPU register in the SFR area.
Place core_register(const Context& context, uint16_t address, bool byte, Use use, uint32_t pc) {
    const bool write = use == Use::Write;
    const auto word = [](uint8_t index) { return Place{.kind = Place::Kind::Word, .index = index}; };
    const auto pinned = [&](uint16_t v) { return write ? never() : constant(v); };
    switch (address) {
        case sfr::kMdl: return word(kWordMdl);
        case sfr::kMdh: return word(kWordMdh);
        case sfr::kMdc: return word(kWordMdc);
        case sfr::kSp: return word(kWordSp);
        case sfr::kDpp0: case sfr::kDpp0 + 2: case sfr::kDpp0 + 4: case sfr::kDpp3: {
            const uint16_t v = context.dpp[(address - sfr::kDpp0) / 2u];
            if (!write) {
                return constant(v);
            }
            return byte ? never() : Place{.kind = Place::Kind::Dpp, .value = v};
        }
        case sfr::kCp: return pinned(context.cp);
        case sfr::kSpseg: return pinned(context.spseg);
        case sfr::kStkov: return pinned(context.stkov);
        case sfr::kStkun: return pinned(context.stkun);
        case sfr::kZeros: return write ? Place{.kind = Place::Kind::Discard} : constant(0);
        case sfr::kOnes: return write ? Place{.kind = Place::Kind::Discard} : constant(0xFFFF);
        case sfr::kCsp: return write ? Place{.kind = Place::Kind::Discard} : constant(uint16_t(pc >> 16));
        case sfr::kPsw: return write ? never() : Place{.kind = Place::Kind::Psw};
        default: return never();
    }
}

Place find_address(const Machine& machine, const Context& context, uint32_t address, bool byte, Use use, uint32_t pc) {
    const Core& core = machine.core();
    const bool write = use == Use::Write;
    const bool high = (address & 1) != 0;
    if (high && !byte) {
        return never();
    }
    const uint32_t even = address & ~1u;
    if (in_flash(address)) {
        Place p = write ? never() : constant(uint16_t(core.flash[even - kFlashBase] | (core.flash[even - kFlashBase + 1] << 8)));
        p.high = high;
        return p;
    }
    if (const uint8_t* const page = (write ? core.page_write : core.page_read)[address >> kPageShift]) {
        return {.kind = Place::Kind::Memory, .high = high,
                .offset = core_offset(core, page + (even & ((1u << kPageShift) - 1)))};
    }
    if (!in_io(address)) {
        return never();
    }
    const uint32_t io = io_offset(even);
    const Place memory{.kind = Place::Kind::Memory, .high = high, .offset = core_offset(core, core.io.data() + io)};
    const Place device{.kind = Place::Kind::Device, .high = high, .address = even};
    switch ((write ? core.write_access : core.read_access)[io / 2]) {
        case Access::Core: {
            Place p = core_register(context, uint16_t(even), byte, use, pc);
            p.high = high;
            p.whole = true;
            return p;
        }
        case Access::Plain: {
            Place p = memory;
            p.whole = in_sfr_area(even);
            return p;
        }
        case Access::Ic: return write ? device : memory;
        case Access::Device: return device;
        case Access::Unclaimed: break;
    }
    if (context.global_bank && address - context.cp < 32) {
        return {.kind = Place::Kind::Word, .high = high, .index = uint8_t((address - context.cp) / 2)};
    }
    for (const Range& r : machine.cfg.ram) {  // the rest of the page the register bank is in
        if (address >= r.begin && address < r.end) {
            return memory;
        }
    }
    return device;  // nobody's: the machine says so
}

using Kind = Place::Kind;

// Whether an instruction with this operand is translated, reading it. `alone`: a device's register may be read, because
// the instruction does nothing after that but put the value into a register.
bool can_read(const Place& p, bool alone) {
    return p.kind != Kind::Never && (p.kind != Kind::Device || alone);
}
bool can_write(const Place& p) {
    return p.kind != Kind::Never;
}

class Selector {
   public:
    Selector(Machine& machine, const Context& context) : machine_(machine), context_(context),
          stack_(stack_in_memory(machine, context)) {
    }

    const Insn& insn(uint32_t pc) {
        return machine_.decode_cache().get(machine_.core(), pc);
    }

    // Whether the translator does the instruction. An Ext is refused with any instruction it covers, so that a sequence
    // is translated as a whole or not at all.
    bool translated(uint32_t pc, const ExtState& ext) {
        const Insn& in = insn(pc);
        if (in.op != Op::Ext) {
            return translated(in, pc, ext);
        }
        if (ext.left != 0) {
            return false;
        }
        ExtState inner = enter(in);
        uint32_t at = next_pc(pc, in);
        for (; inner.left != 0; inner.left--) {
            if (!in_flash(at)) {
                return false;
            }
            const Insn& covered = insn(at);
            if (covered.op == Op::Ext || transfers_control(covered.op) || !translated(covered, at, inner)) {
                return false;
            }
            at = next_pc(at, covered);
        }
        return true;
    }

    static ExtState enter(const Insn& in) {
        return {.left = in.aux, .regs = in.ext_regs, .kind = in.ext, .known = in.b.mode != Mode::Reg, .value = in.b.v};
    }

   private:
    bool translated(const Insn& in, uint32_t pc, const ExtState& ext) const {
        const auto place = [&](const Operand& o, Use use) { return find_place(machine_, context_, o, ext, in.byte, use, pc); };
        const auto reads = [&](const Operand& o) { return can_read(place(o, Use::Read), false); };
        const auto reads_byte = [&](const Operand& o) {
            return can_read(find_place(machine_, context_, o, ext, true, Use::Read, pc), false);
        };
        const auto writes = [&](const Operand& o) { return can_write(place(o, Use::Write)); };
        switch (in.op) {
            case Op::Illegal: case Op::Mac: case Op::Pcall: case Op::Trap: case Op::Reti: case Op::Idle: case Op::Pwrdn:
            case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt: case Op::Einit: case Op::Sbrk:
                return false;
            case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Xor: case Op::And: case Op::Or:
                return reads(in.a) && reads(in.b) && writes(in.a);
            case Op::Cmp:
                return reads(in.a) && reads(in.b);
            case Op::Mov:
                return can_read(place(in.b, Use::Read), in.a.mode == Mode::Reg && !in.byte) && writes(in.a);
            case Op::MovBz: case Op::MovBs:
                return reads_byte(in.b) && writes(in.a);
            case Op::Neg: case Op::Cpl: case Op::Mul: case Op::Mulu: case Op::Div: case Op::Divu: case Op::Divl:
            case Op::Divlu: case Op::Prior: case Op::Nop:
                return true;
            case Op::CmpAdd:
                return reads(in.b);
            case Op::Shl: case Op::Shr: case Op::Ashr:
                return true;
            case Op::Rol: case Op::Ror:
                return in.b.mode == Mode::Imm;  // by a register: rare
            case Op::Bclr: case Op::Bset: case Op::Bfld:
                return reads(in.a) && writes(in.a);
            case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor:
                return reads(in.a) && reads(in.b) && writes(in.a);
            case Op::Bcmp:
                return reads(in.a) && reads(in.b);
            case Op::Jmpr:
                return in.target != uint16_t(pc);  // `jmp $` waits for an interrupt, all at once
            case Op::Jmpa: case Op::Jmps:
                return true;
            case Op::Jmpi:
                return in.cc == cc::kUc;
            case Op::Jb: case Op::Jnb:
                return reads(in.a);
            case Op::Jbc: case Op::Jnbs: {
                // the bit is changed on one side of the branch only: not something to do through a device
                const Place to = place(in.a, Use::Write);
                return reads(in.a) && can_write(to) && to.kind != Kind::Device;
            }
            case Op::Calla: case Op::Callr: case Op::Calls: case Op::Ret: case Op::Rets:
                return stack_;
            case Op::Calli:
                return stack_ && in.cc == cc::kUc;
            case Op::Retp:
                return false;
            case Op::Push:
                return stack_ && reads(in.a);
            case Op::Pop:
                return stack_ && writes(in.a);
            case Op::Scxt:
                return stack_ && reads(in.a) && reads(in.b) && writes(in.a);
            case Op::Ext:
                return false;  // (inside another)
        }
        return false;
    }

    Machine& machine_;
    const Context& context_;
    const bool stack_;
};

}  // namespace

bool stack_in_memory(const Machine& machine, const Context& context) {
    if (context.spseg != 0 || context.stkov >= context.stkun) {
        return false;
    }
    const Core& core = machine.core();
    for (uint32_t page = context.stkov >> kPageShift; page <= uint32_t(context.stkun - 1) >> kPageShift; page++) {
        if (core.page_write[page] != core.io.data() + (page << kPageShift)) {
            return false;
        }
    }
    return true;
}

Place find_place(const Machine& machine, const Context& context, const Operand& o, const ExtState& ext, bool byte,
                 Use use, uint32_t pc) {
    switch (o.mode) {
        case Mode::None: return never();
        case Mode::Reg:
            return byte ? Place{.kind = Kind::Word, .high = (o.r & 1) != 0, .index = uint8_t(o.r >> 1)}
                        : Place{.kind = Kind::Word, .index = o.r};
        case Mode::Imm: return constant(o.v);
        case Mode::Mem:
            switch (ext.kind) {
                case ExtKind::None:
                    return find_address(machine, context, (uint32_t(context.dpp[o.v >> 14]) << 14) | (o.v & 0x3FFFu), byte,
                                        use, pc);
                case ExtKind::Page:
                    return ext.known ? find_address(machine, context,
                                                    (uint32_t(ext.value & 0x3FF) << 14) | (o.v & 0x3FFFu), byte, use, pc)
                                     : Place{.kind = Kind::Dynamic};
                case ExtKind::Segment:
                    return ext.known ? find_address(machine, context, (uint32_t(ext.value & 0xFF) << 16) | o.v, byte, use, pc)
                                     : Place{.kind = Kind::Dynamic};
            }
            return never();
        case Mode::Sfr: return find_address(machine, context, sfr_address(o.v, ext.regs), byte, use, pc);
        case Mode::BitWord: return find_address(machine, context, bit_word_address(o.v, ext.regs), byte, use, pc);
        case Mode::Ind: case Mode::IndInc: case Mode::IndDec: case Mode::IndOff: return {.kind = Kind::Dynamic};
    }
    return never();
}

Path select_path(Machine& machine, const Context& context, std::span<const uint8_t> bias, uint32_t head, Tier tier) {
    const size_t max = max_steps(tier);
    Selector selector(machine, context);
    Path path;
    struct Frame {
        uint32_t return_to;
        size_t caller_start;
    };
    std::vector<Frame> calls;  // the path is inside these
    size_t frame_start = 0;    // the step the current function's part of the path began at
    ExtState ext;
    uint32_t pc = head;
    size_t passes = 0;  // around a loop back to `head`

    for (;;) {
        if (ext.left == 0 && (path.steps.size() >= max || !in_flash(pc) || !selector.translated(pc, ext))) {
            break;
        }
        const Insn& in = selector.insn(pc);
        Step step{.pc = pc, .insn = in};
        const uint32_t next = next_pc(pc, in);
        const uint32_t near_target = (pc & 0xFF'0000) | in.target;
        uint32_t to = next;
        bool jumped = false;
        const auto call = [&](uint32_t target) {
            to = target;
            calls.push_back({next, frame_start});
            frame_start = path.steps.size() + 1;
        };

        if (ext.left != 0 && --ext.left == 0) {
            ext = {};
        }
        switch (in.op) {
            case Op::Ext: ext = Selector::enter(in); break;
            case Op::Jmps:
                to = (uint32_t(in.segment) << 16) | in.target;
                jumped = true;
                break;
            case Op::Calls: call((uint32_t(in.segment) << 16) | in.target); break;
            case Op::Callr: call(near_target); break;
            case Op::Calla: case Op::Jmpr: case Op::Jmpa: case Op::Jb: case Op::Jnb: case Op::Jbc: case Op::Jnbs: {
                const bool conditional = in.op == Op::Jb || in.op == Op::Jnb || in.op == Op::Jbc || in.op == Op::Jnbs ||
                                         in.cc != cc::kUc;
                if (conditional) {
                    step.flow = bias[(pc - kFlashBase) / 2] >= 0x80 ? Flow::Taken : Flow::NotTaken;
                }
                if (step.flow == Flow::NotTaken) {
                    break;
                }
                if (in.op == Op::Calla) {
                    call(near_target);
                } else {
                    to = near_target;
                    jumped = true;
                }
                break;
            }
            case Op::Ret: case Op::Rets:
                // (a RET stays in its segment, whatever called it)
                if (calls.empty() || (in.op == Op::Ret && (calls.back().return_to >> 16) != (pc >> 16))) {
                    step.flow = Flow::Dynamic;
                } else {
                    step.flow = Flow::Return;
                    step.return_to = calls.back().return_to;
                    to = step.return_to;
                    frame_start = calls.back().caller_start;
                    calls.pop_back();
                }
                break;
            case Op::Jmpi: case Op::Calli:
                step.flow = Flow::Dynamic;
                break;
            case Op::Illegal: case Op::Mac: case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp:
            case Op::Xor: case Op::And: case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg:
            case Op::Cpl: case Op::CmpAdd: case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr:
            case Op::Mul: case Op::Mulu: case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior:
            case Op::Bclr: case Op::Bset: case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor:
            case Op::Bcmp: case Op::Bfld: case Op::Pcall: case Op::Trap: case Op::Retp: case Op::Reti: case Op::Push:
            case Op::Pop: case Op::Scxt: case Op::Nop: case Op::Idle: case Op::Pwrdn: case Op::Srst: case Op::Srvwdt:
            case Op::Diswdt: case Op::Enwdt: case Op::Einit: case Op::Sbrk:
                break;
        }

        path.steps.push_back(step);
        if (step.flow == Flow::Dynamic) {
            path.ends_dynamic = true;
            return path;
        }
        pc = to;
        if (ext.left != 0) {
            continue;
        }
        // Back at the start, or around a loop inside the path: that loop gets a trace of its own. A function called
        // twice is on the path twice, so only the steps since its call count.
        const auto in_loop = [&] {
            const auto from = path.steps.begin() + std::ptrdiff_t(std::min(frame_start, path.steps.size()));
            return std::any_of(from, path.steps.end(), [pc](const Step& s) { return s.pc == pc; });
        };
        if (pc == head) {
            // A short loop goes on the path several times over: between passes nothing is written back or loaded again.
            const size_t body = path.steps.size() / ++passes;
            if (tier == Tier::Short || !calls.empty() || passes == kMaxPasses || path.steps.size() + body > max) {
                break;
            }
            frame_start = path.steps.size();
        } else if (jumped && in_loop()) {
            break;
        }
    }
    path.next = pc;
    return path;
}

}  // namespace sim::c166::jit
