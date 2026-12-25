#include <algorithm>
#include <cstring>

#include <spdlog/spdlog.h>

#include "c166/cpu.h"
#include "c166/decode.h"
#include "c166/jit.h"
#include "c166/machine.h"
#include "common/jit/code_memory.h"
#include "jit/emit.h"
#include "jit/ir.h"
#include "jit/trace.h"

namespace sim::c166::jit {

namespace {

constexpr size_t kCodeBytes = size_t(64) << 20;
constexpr int64_t kMaxBudget = int64_t(1) << 30;  // a trace counts it down in 32 bits
constexpr size_t kMaxContexts = 8;                // each has tables of a few megabytes

constexpr size_t code_word_index(uint32_t pc) {
    return (pc - kFlashBase) / 2;
}

constexpr bool conditional(Op op) {
    return op == Op::Jmpr || op == Op::Jmpa || op == Op::Jb || op == Op::Jnb || op == Op::Jbc || op == Op::Jnbs ||
           op == Op::Calla;
}

uint32_t leave_flag(const Core& core) {
    return core.irq_due || core.limit < core.jit.entry_limit ? kLeave : 0;
}

uint32_t full_address(const Core& core, uint32_t address) {
    if ((address & kNearAddress) == 0) {
        return address;
    }
    const uint32_t near_address = address & 0xFFFF;
    return (uint32_t(core.s.dpp[near_address >> 14]) << 14) | (near_address & 0x3FFF);
}

// Whether an access through a pointer at `address` can be made with the guest's registers still in the host's: it
// neither reaches a CPU register nor makes anything happen.
bool plain(const Core& core, const Machine& machine, uint32_t address, uint32_t size, bool write) {
    if ((address & (size - 1)) != 0 || !in_io(address) || (core.s.bank() < 2 && address - core.s.cp < 32)) {
        return false;
    }
    for (const Range& r : machine.cfg.ram) {
        if (address >= r.begin && address < r.end) {
            return true;
        }
    }
    const Access access = (write ? core.write_access : core.read_access)[io_offset(address) / 2];
    return access == Access::Plain || (!write && access == Access::Ic);
}

}  // namespace

// The traces of one context.
struct JitEngine::Traces {
    Context context;
    static constexpr uint32_t kNever = ~0u;
    struct Head {
        uint32_t cycles = 0;    // what its trace costs, or 0 while there is none
        uint32_t arrivals = 0;  // kNever: starts with an instruction only the interpreter runs
    };
    std::array<std::vector<void*>, 2> entry;  // by tier, then code word
    std::array<std::vector<Head>, 2> heads;
};

struct JitEngine::Impl {
    sim::jit::CodeMemory memory{kCodeBytes};
    Stubs stubs;
    std::vector<std::unique_ptr<Compiled>> compiled;
    std::vector<std::unique_ptr<Traces>> sets;
    Traces* current = nullptr;
};

JitEngine::JitEngine(Core& core, Machine& machine)
    : core_(core), machine_(machine), impl_(kHostHasJit ? std::make_unique<Impl>() : nullptr) {
    // LAHF gives SF ZF - AF - PF - CF
    for (uint32_t x = 0; x < core_.jit.flags.size(); x++) {
        core_.jit.flags[x] = uint8_t(((x & 0x01) ? psw::kC : 0) | ((x & 0x40) ? psw::kZ : 0) | ((x & 0x80) ? psw::kN : 0) |
                                     ((x & 0x100) ? psw::kV : 0));
    }
    core_.jit.env = &machine_;
    core_.jit.read = [](Core* c, uint32_t address) -> uint32_t {
        const uint16_t value = static_cast<Machine*>(c->jit.env)->read16_slow(address);
        return value | leave_flag(*c);
    };
    core_.jit.write = [](Core* c, uint32_t address, uint32_t value, uint32_t size) -> uint32_t {
        Machine& m = *static_cast<Machine*>(c->jit.env);
        if (size == 1) {
            m.write8_slow(address, uint8_t(value));
        } else {
            m.write16_slow(address, uint16_t(value));
        }
        return leave_flag(*c);
    };
    core_.jit.load = [](Core* c, uint32_t address, uint32_t size) -> uint32_t {
        Machine& m = *static_cast<Machine*>(c->jit.env);
        address = full_address(*c, address);
        if (!plain(*c, m, address, size, false)) {
            return kRefused;
        }
        return size == 1 ? m.read8_slow(address) : m.read16_slow(address);
    };
    core_.jit.store = [](Core* c, uint32_t address, uint32_t value, uint32_t size) -> uint32_t {
        Machine& m = *static_cast<Machine*>(c->jit.env);
        address = full_address(*c, address);
        if (!plain(*c, m, address, size, true)) {
            return kRefused;
        }
        if (size == 1) {
            m.write8_slow(address, uint8_t(value));
        } else {
            m.write16_slow(address, uint16_t(value));
        }
        return 0;
    };
    reset();
}

JitEngine::~JitEngine() = default;

void JitEngine::reset() {
    if (!impl_) {
        return;
    }
    impl_->compiled.clear();
    impl_->sets.clear();
    impl_->current = nullptr;
    impl_->memory.reset();
    impl_->stubs = emit_stubs(impl_->memory);
    core_.jit.link = nullptr;
    bias_.assign(kCodeWords, 0x80);
}

// Makes the traces of the context the CPU is in the current ones.
void JitEngine::select_context() {
    const Context context = Context::of(core_.s);
    if (impl_->current != nullptr && impl_->current->context == context) {
        return;
    }
    for (const auto& set : impl_->sets) {
        if (set->context == context) {
            impl_->current = set.get();
            return;
        }
    }
    if (impl_->sets.size() == kMaxContexts) {
        reset();
        stats.resets++;
    }
    auto set = std::make_unique<Traces>();
    set->context = context;
    for (auto& entry : set->entry) {
        entry.assign(kCodeWords, impl_->stubs.no_trace);
    }
    for (auto& heads : set->heads) {
        heads.assign(kCodeWords, {});
    }
    impl_->current = set.get();
    impl_->sets.push_back(std::move(set));
    stats.contexts++;
}

bool JitEngine::translate(Tier tier, uint32_t pc) {
    const auto t = size_t(tier);
    const Context context = impl_->current->context;
    const Path path = select_path(machine_, context, bias_, pc, tier);
    if (path.steps.empty()) {
        return false;
    }
    const Trace trace = build_ir(machine_, context, path);
    std::unique_ptr<Compiled> code =
        emit_trace(impl_->memory, impl_->stubs, context, trace, tier, impl_->current->entry[t].data());
    if (!code) {
        SPDLOG_DEBUG("c166 jit: the code memory is full, every trace dropped");
        reset();  // nothing translated is running: start over
        stats.resets++;
        select_context();
        code = emit_trace(impl_->memory, impl_->stubs, context, trace, tier, impl_->current->entry[t].data());
        if (!code) {
            return false;
        }
    }
    impl_->current->entry[t][code_word_index(pc)] = code->entry;
    impl_->current->heads[t][code_word_index(pc)].cycles = trace.cycles;
    for (const auto& link : code->links) {
        link->set = impl_->current;
    }
    stats.traces++;
    stats.guest_insns += trace.guest_insns;
    stats.code_bytes += code->bytes;
    impl_->compiled.push_back(std::move(code));
    return true;
}

// The way out native code left by goes straight to `pc`'s trace from now on, if there is one.
void JitEngine::link_to(uint32_t pc) {
    Link* const link = static_cast<Link*>(core_.jit.link);
    core_.jit.link = nullptr;
    const Traces& set = *impl_->current;
    if (link->target != pc || link->set != &set || set.heads[size_t(link->tier)][code_word_index(pc)].cycles == 0) {
        return;
    }
    // the displacement counts from the end of its own four bytes
    const auto next = reinterpret_cast<const std::byte*>(link->jump + 1);
    const auto code = static_cast<const std::byte*>(set.entry[size_t(link->tier)][code_word_index(pc)]);
    impl_->memory.patch_word(link->jump, uint32_t(code - next));
}

// Runs native code from `pc` if there is any, or if it is time to make some.
JitEngine::Entered JitEngine::enter(Tier tier, uint32_t pc) {
    const size_t word = code_word_index(pc);
    if (impl_->current->heads[size_t(tier)][word].cycles == 0) {
        uint32_t& arrivals = impl_->current->heads[size_t(tier)][word].arrivals;
        if (arrivals == Traces::kNever) {
            return Entered::Never;
        }
        if (++arrivals < threshold_) {
            return Entered::No;
        }
        if (!translate(tier, pc)) {
            impl_->current->heads[size_t(tier)][word].arrivals = Traces::kNever;
            return Entered::Never;
        }
    }
    if (core_.jit.link != nullptr) {
        link_to(pc);
    }
    const uint64_t left = core_.limit - core_.s.cycles;
    if (left < impl_->current->heads[size_t(tier)][word].cycles) {
        return Entered::No;
    }

    const int64_t budget = std::min(int64_t(left), kMaxBudget);
    core_.jit.entry_limit = core_.s.cycles + uint64_t(budget);
    core_.jit.bailed = false;
    stats.entries++;
    impl_->stubs.enter(&core_, budget, impl_->current->entry[size_t(tier)][word]);
    if (core_.jit.bailed) {
        stats.bails++;
        return Entered::Bailed;
    }
    return Entered::Yes;
}

Stop JitEngine::run() {
    if (!impl_) {
        return run_blocks(core_, machine_);
    }
    CpuState& s = core_.s;
    s.skip_watch_pc = -1;
    // Whether pc may be the start of a trace: a jump led there, or the interpreter only helped a trace over one
    // instruction (or one EXTend sequence).
    bool at_target = true;
    for (;;) {
        if (s.cycles >= core_.limit) {
            return Stop{StopKind::Limit, s.pc};
        }
        if (take_pending(core_, machine_)) {
            at_target = true;
            continue;
        }
        if (!in_flash(s.pc) || (s.pc & 1) != 0) {
            Insn in;
            if (!fetch(core_, s.pc, in)) {
                return Stop{StopKind::Illegal, s.pc};
            }
            if (const Stop stop = execute(core_, machine_, in); stop.kind != StopKind::None) {
                return stop;
            }
            at_target = true;
            continue;
        }
        bool helping = at_target && s.ext_left != 0;
        if (at_target && s.ext_left == 0) {
            select_context();
            Entered entered = enter(Tier::Long, s.pc);
            if (entered == Entered::No) {
                entered = enter(Tier::Short, s.pc);
            }
            if (entered == Entered::Yes) {
                continue;
            }
            helping = entered != Entered::No;
        }
        const uint32_t pc = s.pc;  // (after a bail: of the instruction it is for, perhaps inside a sequence)
        const Insn& in = machine_.decode_cache().get(core_, pc);
        const Stop stop = execute(core_, machine_, in);
        stats.interpreted++;
        if (stop.kind != StopKind::None) {
            return stop;
        }
        if (in.op == Op::Reti && machine_.idles()) {  // an interrupt handler ends where the program waits for the next
            return Stop{StopKind::Limit, s.pc};
        }
        at_target = helping || transfers_control(in.op);
        if (conditional(in.op)) {
            uint8_t& bias = bias_[code_word_index(pc)];
            const bool taken = s.pc != next_pc(pc, in);
            if (taken ? bias < 0xFF : bias > 0) {
                bias = uint8_t(taken ? bias + 1 : bias - 1);
            }
        }
    }
}

}  // namespace sim::c166::jit
