// The engines in lockstep on the JIT's own paths, which programs made of random instructions seldom take: a flush, a
// link or the jump table that leads to code that goes, a break inside chained blocks, and costs that the native code
// tests the cost model's state for. Each program runs on every engine in slices, and after each slice the engines have
// to agree with the interpreter on the core, the time, the RAM, the cost model's state and the case's own counts.
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "machine_cases.h"
#include "mcore/jit.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;

namespace {

constexpr uint32_t kRoutine = 0x1400;
constexpr uint32_t kData = kRam + 0x1000;  // not on a page with code
constexpr uint32_t kDevice = 0x80'0000;
constexpr uint64_t kTicksPerCycle = 3;
constexpr uint32_t kCacheOn = 0xFF27;

struct Run {
    explicit Run(const MachineConfig& config) : bench(config) {
    }
    Bench bench;
    std::vector<uint64_t> counts{};
};

struct Lockstep {
    using Setup = std::function<void(Run&)>;

    explicit Lockstep(const Setup& setup, const CostConfig& cost = {}, uint32_t code_bytes = 1u << 20) {
        for (const Engine engine : kEngines) {
            runs.push_back(std::make_unique<Run>(MachineConfig{.code_size = 0x1'0000,
                                                               .engine = engine,
                                                               .jit_threshold = 2,
                                                               .jit_code_bytes = code_bytes,
                                                               .cost = cost}));
            setup(*runs.back());
        }
    }

    // False at the first difference, which it reports.
    bool run_until(uint64_t until, const std::string& where) {
        std::vector<Stop> stops;
        for (const std::unique_ptr<Run>& run : runs) {
            const sim::common::Stop stop = run->bench.machine.run_until(until);
            stops.push_back({});
            stops.back().pc = uint32_t(stop.kind);
        }
        for (size_t i = 1; i < runs.size(); ++i) {
            const char* const difference =
                stops[i].pc != stops[0].pc ? "the stop" : difference_of(*runs[0], *runs[i]);
            if (difference != nullptr) {
                mctest::check(false, where + ", to " + std::to_string(until) + ", engine " + std::to_string(i) + ": " +
                                         difference);
                return false;
            }
        }
        return true;
    }

    // In slices of up to `longest` ticks.
    void run(uint64_t ticks, uint64_t longest) {
        uint64_t random = 1;
        for (uint64_t until = 0; until < ticks;) {
            random = random * 6364136223846793005u + 1442695040888963407u;
            until = std::min(ticks, until + 1 + (random >> 33) % longest);
            if (!run_until(until, "slices of " + std::to_string(longest))) {
                return;
            }
        }
    }

    static const char* difference_of(Run& expected, Run& got) {
        Machine& a = expected.bench.machine;
        Machine& b = got.bench.machine;
        const uint8_t* const ram_a = a.mem.direct_read_byte(kRam);
        const uint8_t* const ram_b = b.mem.direct_read_byte(kRam);
        return a.cpu.r != b.cpu.r || a.cpu.alternate != b.cpu.alternate            ? "registers"
               : a.cpu.read_psr() != b.cpu.read_psr() || a.cpu.cr != b.cpu.cr ? "control registers"
               : a.cpu.pc != b.cpu.pc                                 ? "the pc"
               : a.cpu.cycles != b.cpu.cycles || a.now() != b.now()   ? "the time"
               : a.cost.state != b.cost.state                         ? "the cost model's state"
               : !std::equal(ram_a, ram_a + kRamSize, ram_b)          ? "the RAM"
               : expected.counts != got.counts                        ? "the case's counts"
                                                                      : nullptr;
    }

    Run& jit() {
        return *runs.back();
    }
    // Native code ran, and went on from block to block in itself: it was entered far less often than blocks ran.
    void check_chained(uint64_t blocks_run) {
        const sim::mcore::jit::JitEngine* const engine = jit().bench.machine.jit();
        if (engine == nullptr) {
            mctest::skip("no JIT for this host");
            return;
        }
        CHECK(engine->stats().native_instructions > 0);
        CHECK(engine->stats().entries < blocks_run / 2);
    }

    std::vector<std::unique_ptr<Run>> runs;
};

void put_ram(Bench& b, uint32_t address, const std::vector<uint16_t>& words) {
    for (const uint16_t word : words) {
        b.machine.mem.write(address, 2, word);
        address += 2;
    }
}

// Code written from `at` on, which knows where it is.
struct Program {
    void put(uint16_t word) {
        words.push_back(word);
        at += 2;
    }
    void align_to_line() {
        while ((at & 15) != 0) {
            put(addi(12, 1));
        }
    }
    uint32_t at = kCode;
    std::vector<uint16_t> words{};
};

// Every rule of a miss costs its own number of cycles, so that a miss taken for another shows.
CostConfig distinct_misses() {
    CostConfig cost;
    cost.miss_after_fill_ws = {9, 5, 3, 1, 13};
    cost.miss_after_hit_ws = {8, 6, 4, 2, 14};
    cost.miss_after_store_ws = {7, 0, 10, 11, 15};
    cost.miss_after_filled_ws = {12, 16, 17, 18, 19};
    return cost;
}

}  // namespace

// ---------------------------------------------------------------------- code that goes while something leads to it

// 150 blocks that each loop, go on in the next and call a routine, in code memory for a few: each flush comes as an
// exit waits for its link to be filled.
TEST(flushes_with_a_link_to_fill) {
    constexpr uint32_t kBlocks = 150;
    Program p;
    p.put(movi(7, 3));
    p.put(movi(9, 3));
    const uint32_t first = p.at;
    for (uint32_t i = 0; i < kBlocks; ++i) {
        const uint32_t at = p.at;
        p.put(addi(2, 1));
        p.put(decne(9));
        p.put(bt(at + 4, at));
        p.put(movi(9, 3));
        p.put(br(at + 8, at + 10));
    }
    p.put(jsr(4));
    p.put(decne(7));
    p.put(bt(p.at, first));
    p.put(br(p.at, p.at));

    Lockstep l(
        [&](Run& run) {
            run.bench.put(0x1C00, {addi(10, 1), jmp(15)});
            run.bench.start(p.words, psr::kS);
            run.bench.r(4) = 0x1C00;
            run.bench.r(2) = 0;
        },
        {}, 1);
    l.run(300'000, 500);
    CHECK_EQ(l.jit().bench.r(2), 3 * kBlocks * 3);
    CHECK_EQ(l.jit().bench.r(10), 3u);
    if (const jit::JitEngine* const engine = l.jit().bench.machine.jit()) {
        CHECK(engine->stats().flushes >= 2);
        CHECK_EQ(engine->stats().declined, 0u);
    }
}

// A block ends where nothing has been decoded yet. Once its branch falls through, more is, and it is built again,
// longer, while a link (bsr) and the jump table (jsr) lead to the short one.
TEST(a_block_built_longer_while_linked) {
    const uint32_t loop = kCode + 2;
    const uint32_t spin = kCode + 14;
    Lockstep l([&](Run& run) {
        run.bench.put(kRoutine, {cmpnei(2, 0), bt(kRoutine + 2, kRoutine + 8), addi(3, 1), addi(3, 2), addi(6, 1),
                                 jmp(15)});
        run.bench.start({movi(7, 120), mov(2, 7), andi(2, 3), jsr(4), bsr(kCode + 8, kRoutine), decne(7),
                         bt(kCode + 12, loop), br(spin, spin)},
                        psr::kS);
        run.bench.r(4) = kRoutine;
    });
    l.run(60'000, 97);
    CHECK_EQ(l.jit().bench.r(6), 240u);
    CHECK_EQ(l.jit().bench.r(3), 2 * 30 * 3u);
}

// A loop in RAM that writes two of its own instructions, in the fifth pass from the end.
TEST(a_store_into_the_running_block) {
    const uint32_t code = kRam + 0x100;
    const uint32_t spin = code + 20;
    Lockstep l([&](Run& run) {
        run.bench.start({}, psr::kS);
        put_ram(run.bench, code,
                {movi(7, 12), addi(2, 1), cmpnei(7, 5), mov(5, 8), movt(5, 9), st(6, 5, 0), addi(3, 1), addi(3, 1),
                 decne(7), bt(code + 18, code + 2), br(spin, spin)});
        run.bench.r(6) = uint32_t(addi(3, 3)) << 16 | addi(3, 5);
        run.bench.r(8) = code + 12;
        run.bench.r(9) = kData;
        run.bench.machine.cpu.pc = code;
    });
    l.run(30'000, 307);
    CHECK_EQ(l.jit().bench.machine.cpu.pc, spin);
    CHECK_EQ(l.jit().bench.r(3), 7 * 2 + 5 * 8u);
}

namespace {

// Its first write sets a hook on a pc.
class HookAdder final : public Silent {
   public:
    HookAdder(Run& run, uint32_t pc) : Silent("hook adder"), run_(run), pc_(pc) {
    }
    void write(uint32_t, unsigned, uint32_t) override {
        if (!added_) {
            added_ = true;
            machine_->on_pc(pc_, [this](Machine&, uint32_t) { ++run_.counts[0]; });
        }
    }

   private:
    Run& run_;
    uint32_t pc_;
    bool added_ = false;
};

}  // namespace

// From inside the run, on a pc in a translated loop that is called through the jump table.
TEST(a_hook_added_inside_a_translated_block) {
    const uint32_t loop = kCode + 2;
    const uint32_t spin = kCode + 16;
    Lockstep l([&](Run& run) {
        run.counts.assign(1, 0);
        run.bench.machine.add(std::make_shared<HookAdder>(run, kRoutine + 4), {kDevice, 0x10});
        run.bench.put(kRoutine, {movi(10, 3), addi(2, 1), addi(3, 2), decne(10), bt(kRoutine + 8, kRoutine + 2),
                                 jmp(15)});
        run.bench.start({movi(7, 40), jsr(4), cmpnei(7, 20), mov(5, 8), movt(5, 9), st(6, 5, 0), decne(7),
                         bt(kCode + 14, loop), br(spin, spin)},
                        psr::kS);
        run.bench.r(4) = kRoutine;
        run.bench.r(8) = kDevice;
        run.bench.r(9) = kData;
    });
    l.run(60'000, 89);
    CHECK_EQ(l.jit().bench.machine.cpu.pc, spin);
    CHECK_EQ(l.jit().counts[0], 19 * 3u);
}

// ---------------------------------------------------------------------- where a run ends

// A hook on data asks for a break at every seventh read: the run ends before the next instruction, and goes on there.
TEST(a_break_from_a_data_hook_in_chained_blocks) {
    const uint32_t loop = kCode + 2;
    const uint32_t spin = kCode + 16;
    Lockstep l([&](Run& run) {
        run.counts.assign(2, 0);
        run.bench.start({movi(7, 60), ld(3, 9, 0), addi(3, 1), st(3, 9, 0), br(kCode + 8, kCode + 10), addi(4, 1),
                         decne(7), bt(kCode + 14, loop), br(spin, spin)},
                        psr::kS);
        run.bench.r(9) = kData;
        run.bench.machine.on_data(kData, kData + 4, access::kRead, [&run](Machine& m, const Machine::DataAccess&) {
            if (++run.counts[0] % 7 == 0) {
                ++run.counts[1];
                m.request_break();
            }
        });
    });
    l.run(40'000, 211);
    CHECK_EQ(l.jit().bench.machine.cpu.pc, spin);
    CHECK_EQ(l.jit().counts[0], 60u);
    CHECK_EQ(l.jit().counts[1], 60u / 7);
    CHECK_EQ(l.jit().bench.machine.mem.read(kData, 4), 60u);
}

// A limit at each of 120 cycles in a row, after the loop's blocks have been translated and linked, so that each meets
// one just short of what it needs, at it and past it. The multiplier, the divider (a helper) and the branch take
// cycles that differ from pass to pass.
TEST(a_limit_at_every_cycle_of_a_loop) {
    const uint32_t loop = kCode + 4;
    const uint32_t spin = kCode + 30;
    for (uint64_t cycles = 1; cycles <= 120; ++cycles) {
        Lockstep l([&](Run& run) {
            run.bench.start({movi(7, 100), bgeni(12, 20), stm(13), mult(13, 7), ldm(13), mov(1, 7), divu(12),
                             addi(13, 3), btsti(7, 0), bt(kCode + 18, kCode + 22), addi(14, 1), addi(14, 2), decne(7),
                             bt(kCode + 26, loop), movi(2, 9), br(spin, spin)},
                            psr::kS);
            run.bench.r(0) = kData;
            run.bench.r(13) = 5;
            run.bench.r(14) = 0x12345;
            run.bench.r(15) = 0x77;
        });
        const std::string where = "limit " + std::to_string(cycles);
        if (!l.run_until(400 * kTicksPerCycle, where) || !l.run_until((400 + cycles) * kTicksPerCycle, where)) {
            return;
        }
        CHECK(l.jit().bench.machine.cpu.pc != spin);
    }
}

// An interrupt every 997 ticks, whose handler counts, acknowledges and returns.
TEST(interrupts_in_chained_code) {
    constexpr uint32_t kVector = 32;
    const uint32_t handler = kHandlers + kHandlerSize * kVector;
    Lockstep l([&](Run& run) {
        Bench& b = run.bench;
        const auto controller = std::make_shared<OneSource>(kVector);
        b.machine.add(controller, {kDevice + 0x1000, 0x10});
        b.machine.add(std::make_shared<PeriodicFlag>(997, *controller), {kDevice, 0x10});
        b.machine.set_interrupt_controller(controller.get());
        b.put(handler, {addi(11, 1), st(12, 13, 0), rte()});
        b.start({addi(2, 1), mult(3, 2), btsti(2, 0), bt(kCode + 6, kCode + 12), addi(4, 1), br(kCode + 10, kCode),
                 addi(5, 1), br(kCode + 14, kCode)},
                psr::kS | psr::kEe | psr::kIe);
        b.r(3) = 1;
        b.r(13) = kDevice;
    });
    l.run(400'000, 733);
    CHECK(l.jit().bench.r(11) >= 400'000 / 997 - 1);
    l.check_chained(l.jit().bench.r(2) * 2);
}

// ---------------------------------------------------------------------- costs, the code uncached

namespace {

// Ends the first slice at each cycle up to `swept`, and then goes on by a few lengths that end inside the loop too.
void sweep_first_limit(uint64_t swept, uint32_t spin, const Lockstep::Setup& setup) {
    for (uint64_t cycles = 1; cycles <= swept; ++cycles) {
        Lockstep l(setup);
        const std::string where = "first limit " + std::to_string(cycles);
        uint64_t until = cycles;
        for (const uint64_t more : {uint64_t{0}, uint64_t{7}, uint64_t{17}, uint64_t{41}, uint64_t{900}}) {
            until += more;
            if (!l.run_until(until * kTicksPerCycle, where)) {
                return;
            }
        }
        CHECK_EQ(l.jit().bench.machine.cpu.pc, spin);
    }
}

}  // namespace

// A change of flow after a flash read that took the line buffer (CostModel::flow_after_read), and a load that waits
// for the base register written before it. The loads read the flash and the RAM in turn: from the flash one leaves its
// native block, and the change of flow is the next block's first.
TEST(changes_of_flow_after_flash_reads) {
    const uint32_t line = kCode + 0x3C;  // its last word
    const uint32_t closing = kCode + 0x60;
    sweep_first_limit(120, closing + 4, [&](Run& run) {
        Bench& b = run.bench;
        b.put(line, {xor_(6, 8), ldh(5, 6, 2), bt(line + 4, closing)});
        b.put(closing, {decne(7), bt(closing + 2, kCode + 4), br(closing + 4, closing + 4)});
        b.start({movi(7, 8), cmpnei(7, 0), xor_(2, 4), ld(3, 2, 0), br(kCode + 8, line)}, psr::kS);
        b.r(2) = kData;
        b.r(4) = kData ^ 0x3800;
        b.r(6) = kData + 0x100;
        b.r(8) = (kData + 0x100) ^ 0x3C00;
    });
}

// Literals in the flash: of another line in a row and one apart, right before a change of flow, and in the code's line.
TEST(literals_of_the_flash) {
    constexpr uint32_t kLiterals = kCode + 0x100;
    const uint32_t spin = kCode + 0x40;
    sweep_first_limit(120, spin, [&](Run& run) {
        Bench& b = run.bench;
        b.put(spin, {br(spin, spin)});
        b.put32(kLiterals, 0x11111111);
        b.put32(kLiterals + 4, 0x22222222);
        b.put32(kLiterals + 8, 0x33333333);
        b.put32(kCode + 0x2A0, 0x9ABCDEF0);
        b.put32(kCode + 0x1C, 0x0BADF00D);
        b.start({movi(7, 6), lrw(2, kCode + 2, kLiterals), lrw(3, kCode + 4, kLiterals + 4), xor_(2, 3),
                 lrw(5, kCode + 8, kLiterals + 8), decne(7), lrw(4, kCode + 12, kCode + 0x2A0),
                 bt(kCode + 14, kCode + 2), lrw(6, kCode + 16, kCode + 0x1C), br(kCode + 18, spin)},
                psr::kS);
    });
}

// ---------------------------------------------------------------------- costs, the cache on

namespace {

void run_cached(const Program& p, uint64_t misses, const std::function<void(Bench&)>& setup) {
    for (const uint64_t longest : {uint64_t{5}, uint64_t{23}, uint64_t{97}, uint64_t{401}}) {
        Lockstep l(
            [&](Run& run) {
                run.bench.start(p.words, psr::kS);
                run.bench.machine.cost.write_control(kCacheOn);
                setup(run.bench);
            },
            distinct_misses());
        l.run(60'000, longest);
        CHECK_EQ(l.jit().bench.machine.cpu.pc, p.at - 2);
        CHECK(l.jit().bench.machine.cost.state.cache_data_misses >= misses);
    }
}

}  // namespace

// What a miss costs depends on the access before it, here in another block: a hit, or the store that every other pass
// skips. Another miss comes two instructions after it.
TEST(a_miss_after_an_access_in_another_block) {
    Program p;
    p.put(movi(1, 12));
    const uint32_t loop = p.at;
    p.put(ld(6, 7, 0));
    p.put(btsti(1, 0));
    p.put(bt(p.at, p.at + 4));
    p.put(st(5, 9, 0));
    p.put(br(p.at, p.at + 2));
    p.put(ld(3, 2, 0));
    p.put(addu(2, 10));
    p.put(mov(11, 3));
    p.put(ld(3, 2, 0));
    p.put(addu(2, 10));
    p.put(decne(1));
    p.put(bt(p.at, loop));
    p.put(br(p.at, p.at));
    run_cached(p, 24, [](Bench& b) {
        b.r(2) = kRam + 0x2000;
        b.r(7) = kData;
        b.r(9) = kData + 0x40;
        b.r(10) = 0x110;
    });
}

// A literal's hit leaves the history as it was, and its miss is an access of its own. The literal shares its set with
// every other miss, so that it is evicted now and then.
TEST(a_miss_after_a_literal) {
    constexpr uint32_t kLiteral = kCode + 0x200;
    Program p;
    p.put(movi(1, 30));
    const uint32_t loop = p.at;
    p.put(st(5, 9, 0));
    p.put(lrw(4, p.at, kLiteral));
    p.put(ld(3, 2, 0));
    p.put(addu(2, 10));
    p.put(bclri(2, 16));
    p.put(lrw(6, p.at, kLiteral));
    p.put(addi(12, 1));
    p.put(ld(3, 2, 0));
    p.put(addu(2, 10));
    p.put(bclri(2, 16));
    p.put(decne(1));
    p.put(bt(p.at, loop));
    p.put(br(p.at, p.at));
    run_cached(p, 61, [](Bench& b) {
        b.r(2) = kRam + (kLiteral & 0xFF0);
        b.r(9) = kData + 0x40;
        b.r(10) = 0x1000;
    });
}

// Hits, stores and misses in and after the line that a miss has just filled, in code whose own lines are fresh in the
// first pass and not in later ones; then a loop of one line whose miss has the access before it in the last pass.
TEST(misses_around_a_line_just_filled) {
    constexpr uint32_t kLiteral = kCode + 0x400;
    Program p;
    p.put(movi(1, 4));
    p.put(movi(11, 24));
    const uint32_t loop = p.at;
    p.put(mov(2, 10));
    for (int i = 0; i < 16; ++i) {
        p.align_to_line();
        p.put(ld(3, 2, 0));
        p.put(addi(13, 1));
        p.put(st(3, 2, 4));
        p.put(addi(2, 16));
        p.put(ld(5, 2, 0));
        p.put(ld(6, 2, 8));
        p.put(addi(2, 16));
        p.put(ld(8, 2, 0));
    }
    p.put(decne(1));
    p.put(bt(p.at, loop));
    p.align_to_line();
    const uint32_t tail = p.at;
    p.put(addi(12, 1));
    p.put(lrw(4, p.at, kLiteral));
    p.put(ld(3, 2, 0));
    p.put(addi(2, 16));
    p.put(decne(11));
    p.put(bt(p.at, tail));
    p.put(br(p.at, p.at));
    run_cached(p, 56, [](Bench& b) { b.r(10) = kRam + 0x2000; });
}
