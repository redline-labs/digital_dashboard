#include <algorithm>
#include <cstring>

#include <spdlog/spdlog.h>

#include "avr/jit.h"
#include "common/jit/code_memory.h"
#include "jit/emit.h"
#include "jit/ir.h"
#include "jit/trace.h"

namespace sim::avr::jit {

namespace {

constexpr size_t kCodeBytes = size_t(32) << 20;
constexpr int64_t kMaxBudget = int64_t(1) << 30;  // a trace counts it down in 32 bits

}  // namespace

struct JitEngine::Impl {
    sim::jit::CodeMemory memory{kCodeBytes};
    Stubs stubs;
    std::vector<std::unique_ptr<Compiled>> traces;
};

JitEngine::JitEngine(Core& core, DecodeCache& cache)
    : core_(core), cache_(cache), impl_(kHostHasJit ? std::make_unique<Impl>() : nullptr) {
    // LAHF puts SF ZF - AF - PF - CF in bits 15..8, SETO the overflow in bit 0
    for (uint32_t x = 0; x < core_.jit.flags.size(); x++) {
        const bool n = (x & 0x8000) != 0;
        const bool v = (x & 1) != 0;
        core_.jit.flags[x] = uint8_t(((x & 0x0100) ? sreg::kC : 0) | ((x & 0x4000) ? sreg::kZ : 0) | (n ? sreg::kN : 0) |
                                     (v ? sreg::kV : 0) | (n != v ? sreg::kS : 0) | ((x & 0x1000) ? sreg::kH : 0));
    }
    if (impl_) {
        reset();
    }
}

JitEngine::~JitEngine() = default;

void JitEngine::reset() {
    if (!impl_) {
        return;
    }
    impl_->traces.clear();
    impl_->memory.reset();
    impl_->stubs = emit_stubs(impl_->memory);
    for (auto& tier : core_.jit.entry) {
        tier.fill(impl_->stubs.no_trace);
    }
    core_.jit.link = nullptr;
    heads_ = {};
    bias_.fill(0x80);
}

bool JitEngine::translate(Tier tier, uint32_t pc) {
    const Path path = select_path(core_, cache_, bias_, pc, tier);
    if (path.steps.empty()) {
        return false;
    }
    const Trace trace = build_ir(core_, path);
    std::unique_ptr<Compiled> code = emit_trace(impl_->memory, impl_->stubs, core_, trace, tier);
    if (!code) {
        reset();  // nothing translated is running: start over
        stats.resets++;
        SPDLOG_DEBUG("avr jit: the code memory is full, every trace dropped");
        code = emit_trace(impl_->memory, impl_->stubs, core_, trace, tier);
        if (!code) {
            return false;
        }
    }
    core_.jit.entry[size_t(tier)][pc] = code->entry;
    heads_[size_t(tier)][pc].cycles = trace.cycles;
    stats.traces++;
    stats.guest_insns += trace.guest_insns;
    stats.code_bytes += code->bytes;
    impl_->traces.push_back(std::move(code));
    return true;
}

// The way out native code left by goes straight to `pc`'s trace from now on, if there is one.
void JitEngine::link_to(uint32_t pc) {
    Link* const link = static_cast<Link*>(core_.jit.link);
    core_.jit.link = nullptr;
    if (link == nullptr || link->target != pc || heads_[size_t(link->tier)][pc].cycles == 0) {
        return;
    }
    // the displacement counts from the end of its own four bytes
    const auto next = reinterpret_cast<const std::byte*>(link->jump + 1);
    const auto code = static_cast<const std::byte*>(core_.jit.entry[size_t(link->tier)][pc]);
    impl_->memory.patch_word(link->jump, uint32_t(code - next));
}

bool JitEngine::run(Tier tier, uint32_t pc) {
    if (!impl_) {
        return false;
    }
    Head& head = heads_[size_t(tier)][pc];
    if (head.cycles == 0) {
        if (++head.arrivals < threshold_) {
            return false;
        }
        if (!translate(tier, pc)) {
            head.arrivals = 0;  // an instruction only the interpreter runs: ask again much later
            return false;
        }
    }
    if (core_.jit.link != nullptr) {
        link_to(pc);
    }
    const uint64_t left = core_.limit - core_.s.cycles;
    if (left < head.cycles) {
        return false;
    }

    const int64_t budget = std::min(int64_t(left), kMaxBudget);
    core_.jit.entry_limit = core_.s.cycles + uint64_t(budget);
    core_.jit.bailed = false;
    stats.entries++;
    impl_->stubs.enter(&core_, budget, core_.jit.entry[size_t(tier)][pc]);
    if (core_.jit.bailed) {
        stats.bails++;
    }
    return true;
}

}  // namespace sim::avr::jit
