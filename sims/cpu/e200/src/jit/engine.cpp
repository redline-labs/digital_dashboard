// The trace JIT's engine: which trace runs next, when one is made, and what the native code calls back for.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

#include <spdlog/spdlog.h>

#include "common/jit/code_memory.h"
#include "e200/cpu.h"
#include "e200/machine.h"
#include "e200/trace_jit.h"
#include "jit/emit.h"
#include "jit/ir.h"
#include "jit/trace.h"

namespace sim::e200::jit {

namespace {

constexpr size_t kCodeBytes = size_t(64) << 20;
constexpr uint64_t kMaxBudget = uint64_t(1) << 30;  // native code counts it down in 32 bits
constexpr size_t kMaxTranslations = 64;             // each mode of one has tables of half a megabyte
constexpr uint8_t kMaxReviews = 6;                  // a program may never settle
constexpr uint32_t kSpaceBits = kMsrPr | kMsrIs | kMsrDs;

bool inline_spe(const CpuState& s) {
    return (s.spefscr & (kSpefscrFrmc | kSpefscrFxs)) == kSpefscrFxs;
}

}  // namespace

struct TraceEngine::Translated {
    uint32_t pc = 0;
    Tier tier = Tier::Long;
    uint32_t cycles = 0;
    Traces* set = nullptr;
    std::unique_ptr<Compiled> code;
    std::vector<Link*> incoming;  // the exits patched to jump here
    bool dropped = false;
};

// The traces of one mode.
struct TraceEngine::Traces {
    Mode mode;
    struct ByTier {
        std::vector<JumpEntry> jumps = std::vector<JumpEntry>(kJumpEntries);
        std::unordered_map<uint32_t, Translated*> by_pc;  // null: its first instruction cannot be fetched
        std::unordered_map<uint32_t, uint8_t> reviews;  // how often the trace from there was made again
        std::vector<uint8_t> arrivals = std::vector<uint8_t>(kBiasEntries);  // by bias_index: a few addresses share one
    };
    std::array<ByTier, 2> tiers;
};

struct TraceEngine::Impl {
    sim::jit::CodeMemory memory{kCodeBytes};
    Layout layout;
    Stubs stubs;
    std::vector<std::unique_ptr<Translated>> traces;
    std::unordered_map<uint32_t, std::vector<Translated*>> by_page;
    std::vector<std::unique_ptr<Traces>> sets;
    Traces* current = nullptr;
    // Every translation the traces were made under: comparing one costs more than most returns to the engine.
    struct Translation {
        std::array<TlbEntry, kTlb1Entries> tlb1;
        uint32_t pid;
    };
    std::vector<Translation> translations;
};

// What native code calls. The state's cycle count and what else an access can see is put right first.
struct TraceEngine::Helpers {
    static uint64_t leave(const Machine& m) {
        return m.traces_->must_leave() ? kLeave : 0;
    }
    static void at(Machine& m, int32_t left) {
        m.state.cycles = m.native_.entry_limit - uint64_t(int64_t(left));
    }
    // Refused, with nothing done: what faults, and what is in two pages. The interpreter does those.
    static uint64_t load(Machine* m, uint32_t ea, uint32_t size, int32_t left) {
        if ((ea & 0xFFF) > 0x1000 - size) {
            return kRefused;
        }
        uint32_t value = 0;
        // (native code looks up all that is reached through one address at once: that may span pages where this does not)
        if (const SoftTlbEntry& e = m->soft_->read[(ea >> 12) & Machine::kSoftMask]; e.tag == (ea & ~0xFFFu)) {
            return Machine::load_be(e.host + (ea & 0xFFF), size);
        }
        at(*m, left);
        if (m->load_slow(ea, size, &value) != Fault::None) {
            return kRefused;
        }
        return value | leave(*m);
    }
    static uint64_t store(Machine* m, uint32_t ea, uint32_t size, int32_t left, uint32_t value) {
        if ((ea & 0xFFF) > 0x1000 - size) {
            return kRefused;
        }
        if (const SoftTlbEntry& e = m->soft_->write[(ea >> 12) & Machine::kSoftMask];
            e.tag == (ea & ~0xFFFu) && !m->state.reserved) {
            Machine::store_be(e.host + (ea & 0xFFF), size, value);
            return 0;
        }
        at(*m, left);
        if (m->store_slow(ea, size, value) != Fault::None) {
            return kRefused;
        }
        return leave(*m);
    }
    static uint64_t spe(Machine* m, uint32_t a, uint32_t b, uint32_t op) {
        m->traces_->finish_spe();
        uint32_t value = function_of(Spe(op))(a, b, &m->state.spefscr);
        if (Spe(op) >= Spe::CmpGt && Spe(op) <= Spe::TstEq) {
            value <<= 2;  // as a CR field
        }
        return value | (inline_spe(m->state) != m->traces_->impl_->current->mode.inline_spe ? kLeave : 0);
    }
    static uint64_t step(Machine* m, const Insn* insn, uint32_t cost, int32_t left) {
        TraceEngine& engine = *m->traces_;
        CpuState& s = m->state;
        engine.finish_spe();
        at(*m, left);
        const uint64_t end = s.cycles;
        const uint32_t next = s.pc + 4;
        s.cycles -= cost;
        engine.stop_ = execute_insn(s, *m, *insn);
        return engine.stop_.kind != StopKind::None || s.pc != next || s.cycles != end ? kLeave : leave(*m);
    }
};

TraceEngine::TraceEngine(Machine& machine) : m_(machine), impl_(std::make_unique<Impl>()) {
    const auto offset = [&](const void* field) {
        return int32_t(static_cast<const std::byte*>(field) - reinterpret_cast<const std::byte*>(&m_.state));
    };
    impl_->layout.native = offset(&m_.native_);
    impl_->layout.external_input = offset(&m_.external_);
    for (size_t k = 0; k < impl_->layout.soft_tlbs.size(); k++) {
        impl_->layout.soft_tlbs[k] = offset(&m_.soft_tlbs_[k]);
    }
    reset();
}

TraceEngine::~TraceEngine() = default;

void TraceEngine::reset() {
    impl_->traces.clear();
    impl_->by_page.clear();
    impl_->sets.clear();
    impl_->translations.clear();
    impl_->current = nullptr;
    impl_->memory.reset();
    impl_->stubs = emit_stubs(impl_->memory, impl_->layout,
                              {.load = &Helpers::load, .store = &Helpers::store, .spe = &Helpers::spe, .step = &Helpers::step},
                              &m_);
    m_.native_.link = nullptr;
    mode_known_ = false;
    bias_.assign(kBiasEntries, 0x80);
}

void TraceEngine::drop(Translated& trace) {
    trace.dropped = true;  // (its code stays until the memory is reset: it may be running)
    Traces::ByTier& tier = trace.set->tiers[size_t(trace.tier)];
    tier.by_pc.erase(trace.pc);
    if (JumpEntry& e = tier.jumps[jump_index(trace.pc)]; e.pc == trace.pc) {
        e = JumpEntry{};
    }
    for (Link* link : trace.incoming) {
        impl_->memory.patch_word(link->jump, 0);
        link->linked = false;
    }
    trace.incoming.clear();
    stats.dropped++;
}

// One of the trace's ways out was taken review_after_ times: is there a branch that most of them are due to?
void TraceEngine::review(Translated& trace) {
    uint32_t all = 0;
    std::unordered_map<uint32_t, uint32_t> at_branch;
    std::unordered_map<uint32_t, bool> taken;
    for (const auto& link : trace.code->links) {
        const uint32_t times = review_after_ - link->count;
        link->count = review_after_;
        all += times;
        if (link->branch != kNoBranch) {
            at_branch[link->branch] += times;
            taken[link->branch] = link->taken;
        }
    }
    if (trace.dropped) {
        return;
    }
    Traces::ByTier& tier = trace.set->tiers[size_t(trace.tier)];
    for (const auto& [branch, times] : at_branch) {
        if (times > all / 8 * 5 && tier.reviews[trace.pc] < kMaxReviews) {
            tier.reviews[trace.pc]++;
            bias_[bias_index(branch)] = taken[branch] ? 0xFF : 0;
            tier.arrivals[bias_index(trace.pc)] = 0xFF;  // it is made again when next reached
            drop(trace);
            return;
        }
    }
}

void TraceEngine::drop_page(uint32_t page) {
    dropped_ = true;
    // what could not be fetched may be there now
    for (const auto& set : impl_->sets) {
        for (Traces::ByTier& t : set->tiers) {
            std::erase_if(t.by_pc, [](const auto& entry) { return entry.second == nullptr; });
        }
    }
    const auto found = impl_->by_page.find(page);
    if (found == impl_->by_page.end()) {
        return;
    }
    for (Translated* t : found->second) {
        if (!t->dropped) {
            drop(*t);
        }
    }
    impl_->by_page.erase(found);
}

// Makes the traces of the mode the core is in the current ones.
void TraceEngine::select_mode() {
    const CpuState& s = m_.state;
    Mode mode{.translation = 0, .space = s.msr & kSpaceBits, .inline_spe = inline_spe(s)};
    if (mode_known_) {
        mode.translation = impl_->current->mode.translation;
        if (impl_->current->mode == mode) {
            return;
        }
    } else {
        auto& known = impl_->translations;
        const auto found = std::ranges::find_if(known, [&](const Impl::Translation& t) {
            return t.pid == s.pid0 && std::memcmp(t.tlb1.data(), s.tlb1.data(), sizeof(t.tlb1)) == 0;
        });
        mode.translation = uint32_t(found - known.begin());
        if (found == known.end()) {
            if (known.size() == kMaxTranslations) {
                SPDLOG_DEBUG("e200 jit: too many translations, every trace dropped");
                reset();
                stats.resets++;
                mode.translation = 0;
            }
            known.push_back({.tlb1 = s.tlb1, .pid = s.pid0});
        }
        mode_known_ = true;
    }
    m_.native_.link = nullptr;  // (it is another mode's)
    for (const auto& set : impl_->sets) {
        if (set->mode == mode) {
            impl_->current = set.get();
            return;
        }
    }
    impl_->sets.push_back(std::make_unique<Traces>());
    impl_->current = impl_->sets.back().get();
    impl_->current->mode = mode;
}

// SPEFSCR's status of the last operation native code did itself.
void TraceEngine::finish_spe() {
    Native& n = m_.native_;
    if (n.spe != 0) {
        function_of(Spe(n.spe))(n.spe_a, n.spe_b, &m_.state.spefscr);
        n.spe = 0;
    }
}

// Whether native code has to go back to the engine: something may be due before the budget runs out, or its code or
// what that was made for has changed.
bool TraceEngine::must_leave() const {
    const CpuState& s = m_.state;
    const Mode& mode = impl_->current->mode;
    return std::min(m_.limit_cycles_, s.timer_event) < m_.native_.entry_limit || dropped_ || interrupt_ready(s, m_) ||
           !mode_known_ || (s.msr & kSpaceBits) != mode.space || inline_spe(s) != mode.inline_spe;
}

TraceEngine::Translated* TraceEngine::translate(Tier tier, uint32_t pc) {
    const Fetch fetch = [this](uint32_t at) -> std::optional<Fetched> {
        Fetched out;
        uint32_t pa = 0;
        if ((at & 3) != 0 || m_.exec_physical(at, &pa) != Fault::None || m_.next_insn(at, &out.insn) != Fault::None) {
            return std::nullopt;
        }
        out.page = pa >> 12;
        return out;
    };
    const Path path = select_path(fetch, bias_, pc, tier);
    if (path.steps.empty()) {
        return nullptr;
    }
    const Mode mode = impl_->current->mode;
    const auto emit = [&] {
        return emit_trace(impl_->memory, impl_->stubs, impl_->layout, mode, build_ir(path, mode), tier,
                          impl_->current->tiers[size_t(tier)].jumps.data());
    };
    auto out = std::make_unique<Translated>();
    out->code = emit();
    if (!out->code) {
        SPDLOG_DEBUG("e200 jit: the code memory is full, every trace dropped");
        reset();  // nothing translated is running: start over
        stats.resets++;
        select_mode();
        out->code = emit();
        if (!out->code) {
            return nullptr;
        }
    }
    out->pc = pc;
    out->tier = tier;
    for (const Step& step : path.steps) {
        out->cycles += cost_of(step.insn);
    }
    out->set = impl_->current;
    for (const auto& link : out->code->links) {
        link->trace = out.get();
        link->count = review_after_;
    }
    for (const uint32_t page : path.pages) {
        impl_->by_page[page].push_back(out.get());
    }
    stats.translated++;
    impl_->traces.push_back(std::move(out));
    return impl_->traces.back().get();
}

// The trace from `pc` on, made if it is time to. A null one in by_pc: there can be none.
TraceEngine::Translated* TraceEngine::find(Tier tier, uint32_t pc) {
    Traces::ByTier* t = &impl_->current->tiers[size_t(tier)];
    if (const auto found = t->by_pc.find(pc); found != t->by_pc.end()) {
        return found->second;
    }
    uint8_t& arrivals = t->arrivals[bias_index(pc)];
    if (arrivals < 0xFF) {
        arrivals++;
    }
    if (arrivals < threshold_) {
        return nullptr;
    }
    arrivals = 0;
    Translated* const made = translate(tier, pc);
    t = &impl_->current->tiers[size_t(tier)];  // (there may have been a reset)
    t->by_pc[pc] = made;
    return made;
}

// The way out native code left by goes straight to `trace` from now on.
void TraceEngine::link_to(Translated& trace) {
    Link* const link = static_cast<Link*>(m_.native_.link);
    m_.native_.link = nullptr;
    // (it is of the same mode: select_mode() forgets another's)
    if (link->target != trace.pc || link->tier != trace.tier || link->linked) {
        return;
    }
    // the displacement counts from the end of its own four bytes
    const auto next = reinterpret_cast<const std::byte*>(link->jump) + 4;
    impl_->memory.patch_word(link->jump, uint32_t(static_cast<const std::byte*>(trace.code->entry) - next));
    link->linked = true;
    trace.incoming.push_back(link);
}

TraceEngine::Entered TraceEngine::enter(Tier tier, uint32_t pc) {
    Traces::ByTier* t = &impl_->current->tiers[size_t(tier)];
    Native& n = m_.native_;
    if (n.link != nullptr) {
        if (const Link& link = *static_cast<const Link*>(n.link); link.count == 0) {
            review(*static_cast<Translated*>(link.trace));
        }
    }
    if (t->jumps[jump_index(pc)].pc != pc || n.link != nullptr) {
        Translated* const trace = find(tier, pc);
        t = &impl_->current->tiers[size_t(tier)];  // (there may have been a reset)
        if (trace == nullptr) {
            return t->by_pc.contains(pc) ? Entered::Never : Entered::No;
        }
        t->jumps[jump_index(pc)] = {.pc = pc, .cycles = trace->cycles, .entry = trace->code->entry};
        if (n.link != nullptr) {
            link_to(*trace);
        }
    }
    const JumpEntry& to = t->jumps[jump_index(pc)];
    CpuState& s = m_.state;
    const uint64_t left = std::min(std::min(m_.limit_cycles_, s.timer_event) - s.cycles, kMaxBudget);
    if (left < to.cycles) {
        return Entered::No;
    }
    n.entry_limit = s.cycles + left;
    n.bailed = 0;
    dropped_ = false;
    stats.blocks_run++;
    impl_->stubs.enter(&s, int64_t(left), to.entry);
    finish_spe();
    return n.bailed != 0 ? Entered::Bailed : Entered::Yes;
}

Stop TraceEngine::run() {
    CpuState& s = m_.state;
    // Whether pc may be the start of a trace: a jump led there, or the interpreter only helped a trace over one
    // instruction.
    bool at_target = true;
    for (;;) {
        if (s.cycles >= s.timer_event) {
            timer_expired(s);
        }
        if (s.cycles >= m_.limit_cycles_) {
            return Stop{StopKind::Limit, s.pc, 0};
        }
        Stop stop;
        if (take_pending_interrupt(s, m_, &stop)) {
            if (stop.kind != StopKind::None) {
                return stop;
            }
            at_target = true;
            continue;
        }
        const bool watch = m_.watching();
        if (watch && int64_t(s.pc) != s.skip_watch_pc && m_.pc_watched(s.pc)) {
            return Stop{StopKind::Watch, s.pc, 0};
        }
        s.skip_watch_pc = -1;

        bool helping = false;
        if (at_target && !watch) {
            select_mode();
            Entered entered = enter(Tier::Long, s.pc);
            if (entered == Entered::No) {
                entered = enter(Tier::Short, s.pc);
            }
            if (entered == Entered::Yes) {
                if (stop_.kind != StopKind::None) {
                    return std::exchange(stop_, Stop{});
                }
                continue;
            }
            helping = entered != Entered::No;
        }

        stats.interpreted++;
        const uint32_t pc = s.pc;
        Insn in;
        if (const Fault fault = m_.next_insn(pc, &in); fault != Fault::None) {
            s.cycles += 1;
            stop = fetch_fault(s, m_, fault, pc);
        } else {
            stop = execute_insn(s, m_, in);
        }
        if (stop.kind != StopKind::None) {
            return stop;
        }
        const bool jumped = s.pc != pc + 4;
        at_target = helping || jumped || ends_block(in);
        if (conditional(in)) {
            uint8_t& bias = bias_[bias_index(pc)];
            if (jumped ? bias < 0xFF : bias > 0) {
                bias = uint8_t(jumped ? bias + 1 : bias - 1);
            }
        }
    }
}

}  // namespace sim::e200::jit
