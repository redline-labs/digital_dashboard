// The JIT below its engine: blocks translated with a helper that only records, the code memory, and the history that
// the code holds back from the cost model's state. What the engine does with them is in test_jit_lockstep.cpp.
#include <algorithm>
#include <bit>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <vector>

#include "jit/translator.h"
#include "mctest/test.h"

using namespace sim::mcore;
using namespace sim::mcore::jit;

namespace {

constexpr uint32_t kStart = 0x1000;
constexpr uint64_t kCyclesBefore = 100;
constexpr size_t kCodeBytes = 256 * 1024;

// ---------------------------------------------------------------------- a helper that records

struct Call {
    Insn insn;
    uint32_t pc;
    uint64_t cycles;
};
struct Script {
    std::vector<Call> calls{};
    size_t ending_call = 0;  // from 1 on: it returns `outcome`
    Outcome outcome = Outcome::Stopped;
    uint32_t next_pc = 0;
};
Script g_script;

uint32_t record_call(BlockContext* context, uint64_t insn_bits, uint32_t pc) {
    g_script.calls.push_back({std::bit_cast<Insn>(insn_bits), pc, context->state->cycles});
    if (g_script.calls.size() != g_script.ending_call) {
        return uint32_t(Outcome::Continue);
    }
    context->next_pc = g_script.next_pc;
    context->stop.pc = pc;
    return uint32_t(g_script.outcome);
}

// Where memory takes one clock, a helper's instruction adds its one cycle.
struct Fixture {
    explicit Fixture(size_t code_bytes = kCodeBytes) {
        helpers.fill(&record_call);
        translator = Translator::make(code_bytes, helpers);
        g_script = {};
    }

    std::expected<NativeBlock, sim::jit::AllocationError> translate(uint32_t count) {
        // (without plain memory a load is the helper's)
        std::vector<SourceInstruction> instructions(count);
        for (uint32_t i = 0; i < count; ++i) {
            instructions[i].insn.op = Op::Ld;
            instructions[i].insn.x = uint8_t(i % 16);
            instructions[i].insn.imm = i;
        }
        return translator->translate({.start_pc = kStart, .instructions = instructions, .cost_model = &model});
    }
    Outcome run(NativeBlock block) {
        state = {};
        state.cycles = kCyclesBefore;
        context = {.state = &state, .limit = ~uint64_t{0}, .jump_table = table.data(), .cost_state = &model.state};
        return Outcome(translator->run(block, &context));
    }

    InstructionHelpers helpers{};
    CostModel model{one_clock_memory()};
    std::vector<JumpTableEntry> table = std::vector<JumpTableEntry>(kJumpTableEntries);
    CpuState state;
    BlockContext context;
    std::unique_ptr<Translator> translator;
};

#define REQUIRE_HOST(fixture)                                 \
    if ((fixture).translator == nullptr) {                    \
        mctest::skip("the JIT has no assembler for this host"); \
        return;                                               \
    }

sigjmp_buf g_fault;
void on_fault(int) {
    siglongjmp(g_fault, 1);
}

// ---------------------------------------------------------------------- history

// What the interpreter does with a commit at once.
void store(CostState& state, const HistoryCommit& commit) {
    if (commit.seq == HistoryCommit::kIncrement) {
        state.seq = std::min(state.seq + 1, CostModel::kSeqCap);
    } else if (commit.seq != HistoryCommit::kNone) {
        state.seq = uint32_t(commit.seq);
    }
    if (commit.pair != HistoryCommit::kNone) {
        state.pair = uint32_t(commit.pair);
    }
    if (commit.bus_phase != HistoryCommit::kNone) {
        state.bus_phase = uint32_t(commit.bus_phase);
    }
    if (commit.prev_mem != HistoryCommit::kNone) {
        state.prev_mem = uint32_t(commit.prev_mem);
    }
    if (commit.since == HistoryCommit::kIncrement) {
        state.since_access = CostModel::since_after(state.since_access, 1);
    } else if (commit.since != HistoryCommit::kNone) {
        state.since_access = uint32_t(commit.since);
    }
}

// Every kind of commit that a translation makes, but for `since`, which has a test of its own.
std::vector<HistoryCommit> commits() {
    std::vector<HistoryCommit> all;
    constexpr int8_t kNone = HistoryCommit::kNone;
    for (const int16_t seq : std::initializer_list<int16_t>{kNone, 0, 1, 2, 3, 200, HistoryCommit::kIncrement}) {
        for (const int8_t pair : std::initializer_list<int8_t>{kNone, 0, CostModel::kPairAccess, CostModel::kPairLrw}) {
            for (const int8_t bus_phase : std::initializer_list<int8_t>{kNone, 0}) {
                for (const int8_t prev_mem : std::initializer_list<int8_t>{kNone, 0, 1, 4}) {
                    all.push_back({.seq = seq, .pair = pair, .bus_phase = bus_phase, .prev_mem = prev_mem});
                }
            }
        }
    }
    return all;
}

}  // namespace

// ---------------------------------------------------------------------- blocks

TEST(a_helper_gets_each_instruction_with_its_pc_and_cycle) {
    Fixture f;
    REQUIRE_HOST(f);
    CHECK(f.run(f.translate(5).value()) != Outcome::Stopped);
    CHECK_EQ(f.context.next_pc, kStart + 10);
    CHECK_EQ(f.state.cycles, kCyclesBefore + 5);
    CHECK_EQ(g_script.calls.size(), 5u);
    for (uint32_t i = 0; i < g_script.calls.size(); ++i) {
        CHECK_EQ(g_script.calls[i].pc, kStart + 2 * i);
        CHECK_EQ(g_script.calls[i].cycles, kCyclesBefore + i + 1);
        CHECK(g_script.calls[i].insn.op == Op::Ld);
        CHECK_EQ(g_script.calls[i].insn.imm, i);
    }
}

TEST(a_helper_that_ends_the_block_ends_it_there) {
    Fixture f;
    REQUIRE_HOST(f);
    const NativeBlock block = f.translate(6).value();

    g_script = {.ending_call = 3, .outcome = Outcome::Stopped};
    CHECK(f.run(block) == Outcome::Stopped);
    CHECK_EQ(g_script.calls.size(), 3u);
    CHECK_EQ(f.state.cycles, kCyclesBefore + 3);
    CHECK_EQ(f.context.stop.pc, kStart + 4);

    g_script = {.ending_call = 1, .outcome = Outcome::Jumped, .next_pc = 0x2468};
    CHECK(f.run(block) == Outcome::Jumped);
    CHECK_EQ(g_script.calls.size(), 1u);
    CHECK_EQ(f.state.cycles, kCyclesBefore + 1);
    CHECK_EQ(f.context.next_pc, 0x2468u);
}

TEST(full_code_memory_is_an_error_and_a_reset_empties_it) {
    Fixture f(1);  // a page
    REQUIRE_HOST(f);
    bool full = false;
    for (int i = 0; i < 10'000 && !full; ++i) {
        full = !f.translate(32).has_value();
    }
    CHECK(full);
    f.translator->reset();
    f.run(f.translate(32).value());
    CHECK_EQ(f.state.cycles, kCyclesBefore + 32);
}

// By a write of this thread: on Apple silicon the protection is the thread's own, which a forked child need not have.
TEST(code_is_not_writable) {
    Fixture f;
    REQUIRE_HOST(f);
    const NativeBlock block = f.translate(2).value();
    volatile uint8_t* const code = reinterpret_cast<volatile uint8_t*>(block);

    struct sigaction handler {};
    handler.sa_handler = on_fault;
    sigemptyset(&handler.sa_mask);
    struct sigaction segv {};
    struct sigaction bus {};
    sigaction(SIGSEGV, &handler, &segv);
    sigaction(SIGBUS, &handler, &bus);
    volatile bool faulted = false;
    if (sigsetjmp(g_fault, 1) == 0) {
        *code = *code;
    } else {
        faulted = true;
    }
    sigaction(SIGSEGV, &segv, nullptr);
    sigaction(SIGBUS, &bus, nullptr);

    CHECK(faulted);
    f.run(block);
    CHECK_EQ(f.state.cycles, kCyclesBefore + 2);
}

// ---------------------------------------------------------------------- the pending history

TEST(commits_merged_leave_what_each_stored_would) {
    const std::vector<HistoryCommit> all = commits();
    uint64_t wrong = 0;
    // (sequences of four: every commit in every place, with others around it)
    for (size_t first = 0; first < all.size(); ++first) {
        for (size_t step = 1; step < all.size(); step += 7) {
            for (uint32_t start = 0; start < 16; ++start) {
                CostState eager;
                eager.seq = start & 3;
                eager.pair = (start >> 2 & 1) * CostModel::kPairLrw;
                eager.bus_phase = start >> 3 & 1;
                eager.prev_mem = start >> 2 & 1;
                const CostState lazy = eager;
                PendingHistory pending;
                for (size_t i = 0; i < 4; ++i) {
                    store(eager, all[(first + i * step) % all.size()]);
                    pending.merge(all[(first + i * step) % all.size()]);
                }
                const uint32_t packed = encode_pending_history(pending);
                wrong += pending_seq(lazy, packed) != eager.seq;
                wrong += pending_prev_mem(lazy, packed) != eager.prev_mem;
                wrong += (pending.pair != PendingHistory::kNone ? uint32_t(pending.pair) : lazy.pair) != eager.pair;
                wrong += (pending.bus_phase != PendingHistory::kNone ? 0 : lazy.bus_phase) != eager.bus_phase;
            }
        }
    }
    CHECK_EQ(wrong, 0u);
}

// Every sequence of up to five, from every start, and what a taken change of flow keeps of it.
TEST(merged_since_access_is_what_each_stored_would_leave) {
    const int8_t values[] = {HistoryCommit::kNone, 0, 1, 2, int8_t(PendingHistory::kSinceCap),
                             int8_t(CostConfig::kSinceFlow), HistoryCommit::kIncrement};
    uint64_t wrong = 0;
    size_t sequences = 1;
    for (uint32_t length = 0; length <= 5; ++length, sequences *= std::size(values)) {
        for (size_t sequence = 0; sequence < sequences; ++sequence) {
            for (uint32_t start = 0; start <= CostConfig::kSinceFlow; ++start) {
                CostState before;
                before.since_access = start;
                CostState eager = before;
                PendingHistory pending;
                size_t rest = sequence;
                for (uint32_t i = 0; i < length; ++i, rest /= std::size(values)) {
                    const HistoryCommit commit{.since = values[rest % std::size(values)]};
                    store(eager, commit);
                    pending.merge(commit);
                }
                const uint32_t packed = encode_pending_history(pending);
                wrong += pending_since(before, packed) != eager.since_access;
                wrong += pending.has_since() != (packed != 0);
                for (const bool accessed : {false, true}) {
                    const uint32_t kept = encode_pending_history(pending.kept_by_reset(accessed));
                    wrong += pending_since(before, kept) != (accessed ? 0 : CostConfig::kSinceFlow);
                }
            }
        }
    }
    CHECK_EQ(wrong, 0u);
}

TEST(nothing_pending_packs_to_zero) {
    CHECK_EQ(encode_pending_history({}), 0u);
    PendingHistory pending;
    pending.merge({.seq = HistoryCommit::kIncrement});
    CHECK(encode_pending_history(pending) != 0);
    // (as many as the cap make it the cap, whatever it was)
    for (uint32_t i = 1; i < CostModel::kSeqCap; ++i) {
        pending.merge({.seq = HistoryCommit::kIncrement});
    }
    CHECK_EQ(uint32_t(pending.seq), CostModel::kSeqCap);
    // (no call of the model reads a fetch line that is held back)
    PendingHistory line;
    line.fetch_line = 0x4280;
    CHECK(!line.empty());
    CHECK_EQ(encode_pending_history(line), 0u);
}

// ---------------------------------------------------------------------- the model's calls

TEST(a_fetch_given_its_history_costs_what_the_states_would) {
    for (uint32_t seq = 0; seq <= CostModel::kSeqCap; ++seq) {
        for (uint32_t prev_mem = 0; prev_mem <= 1; ++prev_mem) {
            CostModel stored;
            stored.write_control(0x0F03);
            CostModel given = stored;
            stored.state.seq = seq;
            stored.state.prev_mem = prev_mem;
            CHECK_EQ(CostModel::jit_fetch_line_with(&given, 0x1230, seq, prev_mem),
                     CostModel::jit_fetch_line(&stored, 0x1230, 0));
            CHECK_EQ(given.state.seq, 0u);
            CHECK_EQ(given.state.prev_mem, 0u);
            CHECK_EQ(given.state.cache_fetch_misses, stored.state.cache_fetch_misses);
            CHECK(given.state.tags == stored.state.tags);
        }
    }
}

// A miss that the code has found goes to a call without the lookup.
TEST(a_known_miss_is_what_the_lookup_makes_of_it) {
    uint64_t compared = 0;
    uint64_t wrong = 0;
    for (const uint32_t control : {0x0F07u, 0x3127u, 0x0F23u, 0xF101u, 0x1203u}) {
        CostModel full;
        full.write_control(control);
        CostModel quick = full;
        uint32_t random = 12345;
        for (int i = 0; i < 4000; ++i) {
            random = random * 1103515245u + 12345u;
            const uint32_t offset = random >> 9 & 0x7FFC;
            const uint32_t address = (random >> 8 & 1) != 0 ? full.cfg.ram_lo + offset : 0x40000 + offset;
            const uint32_t seq = (random >> 25) % (CostModel::kSeqCap + 1);
            const uint32_t prev_mem = random >> 27 & 1;
            if ((random >> 24 & 1) != 0) {
                const uint32_t ways = full.instruction_ways();
                if (ways == 0 || (full.ways_holding(address) & ways) != 0) {
                    continue;
                }
                wrong += CostModel::jit_fetch_miss(&quick, address, seq, prev_mem) !=
                         CostModel::jit_fetch_line_with(&full, address, seq, prev_mem);
            } else {
                if ((full.ways_holding(address) & full.state.data_ways) != 0) {
                    continue;
                }
                wrong += CostModel::jit_cacheable_load(&quick, address, 0) != CostModel::jit_data(&full, address, 0);
            }
            wrong += full.state != quick.state;
            ++compared;
        }
    }
    CHECK(compared > 1000);
    CHECK_EQ(wrong, 0u);
}

// The fill sees since_access as the history leaves it, and memory's stays, or is 0 after an lrw's miss.
TEST(a_data_access_gets_the_pending_since_access) {
    CostConfig config;
    config.miss_after_hit_ws = {1, 3, 5, 7};
    for (uint32_t memory = 0; memory < CostConfig::kSinceCap; ++memory) {
        for (uint32_t since = 0; since < CostConfig::kSinceCap; ++since) {
            CostModel stored(config);
            stored.write_control(0xF001);
            CostModel given = stored;
            CostModel literal = stored;
            stored.state.since_access = since;
            given.state.since_access = memory;
            literal.state.since_access = memory;

            PendingHistory pending;
            pending.since = int8_t(since);
            const uint32_t packed = encode_pending_history(pending);
            const uint32_t address = config.ram_lo + 0x40;
            const int32_t cycles = CostModel::jit_cacheable_load(&stored, address, 0);
            CHECK_EQ((call_with_since<&CostModel::jit_cacheable_load>(&given, address, 0, packed)), cycles);
            CHECK_EQ((call_with_since<&CostModel::jit_cacheable_load, true>(&literal, address, 0, packed)), cycles);
            CHECK_EQ(given.state.since_access, memory);
            CHECK_EQ(literal.state.since_access, 0u);
        }
    }
}
