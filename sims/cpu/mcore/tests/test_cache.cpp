// The cache: its control word, fills, round robin and arrays, and what code that it holds costs, against figures that
// were measured on a unit. Uncached: test_cost.cpp.
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "cost_cases.h"
#include "machine_cases.h"
#include "mcore/cache.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;

namespace {

// A miss waits the same whatever the access before it was.
void make_misses_flat(CostModel& model) {
    model.cfg.miss_after_fill_ws.fill(model.cfg.fill_ws);
    model.cfg.miss_after_hit_ws.fill(model.cfg.fill_first_ws);
    model.cfg.miss_after_store_ws.fill(model.cfg.fill_first_ws);
    model.cfg.miss_after_filled_ws.fill(model.cfg.fill_first_ws);
}

// As a jump comes to pc.
void jump_to(CostModel& model) {
    model.state.seq = 0;
    model.state.fetch_line = CostState::kNoLine;
}

}  // namespace

// ---------------------------------------------------------------------- the cache itself

TEST(control_word) {
    CostModel model;
    CHECK_EQ(model.read_control(), 0x4000'0000u);
    CHECK(!model.code_cached());
    CHECK(model.write_control(0xFF27));
    CHECK_EQ(model.read_control(), 0x4000'FF25u);  // the strobe is not kept, and bit 30 reads 1
    CHECK(model.code_cached());
    CHECK_EQ(model.state.data_ways, 0xFu);
    model.write_control(0x0F25);  // no way for data
    CHECK(model.code_cached());
    CHECK_EQ(model.state.data_ways, 0u);
    model.write_control(0xFF24);  // off, whatever the ways
    CHECK(!model.code_cached());
    CHECK_EQ(model.state.data_ways, 0u);
}

// Two for a fill, four right after another, and three when the flash's line buffer has to read the line.
TEST(fill_and_hit) {
    CostModel model = cached_model();
    make_misses_flat(model);
    CHECK_EQ(load_cost(model, 0x5'0000), 2u + 2 + 3);
    CHECK_EQ(load_cost(model, 0x5'0004), 2u);
    CHECK_EQ(load_cost(model, 0x5'0010), 2u + 2);  // the other half of the flash's line
    CHECK_EQ(load_cost(model, 0x5'0020), 2u + 4 + 3);
    CHECK_EQ(load_cost(model, 0x5'0030), 2u + 4);
    CHECK_EQ(load_cost(model, 0x5'000C), 2u);
    CHECK_EQ(model.state.cache_data_misses, 4u);
    CHECK_EQ(load_cost(model, kData + 0x200), 2u + 2);
    CHECK_EQ(load_cost(model, kData + 0x20C), 2u);
    const uint32_t way = uint32_t(way_of(model, 0x5'0010));
    CHECK_EQ(model.state.tags[cache::tag_index(1, way)], 0x5'0001u);

    CostModel slow = cached_model(0xFF23);  // bit 2 clear
    make_misses_flat(slow);
    CHECK_EQ(load_cost(slow, kData), 3u + 2);
    CHECK_EQ(load_cost(slow, kData), 3u);
    CHECK_EQ(store_cost(slow, kData + 0x400), 3u);
}

// One pointer for the whole cache, which every fill moves and nothing else.
TEST(round_robin) {
    CostModel model = cached_model();
    model.state.victim = 3;
    constexpr uint32_t kA = kData + 0xF00;  // four lines and one of the flash, all of one set
    constexpr uint32_t kB = kA + 0x1000;
    constexpr uint32_t kC = kA + 0x2000;
    constexpr uint32_t kD = kA + 0x3000;
    constexpr uint32_t kE = 0x5'0F00;
    for (const uint32_t address : {kA, kB, kC, kD}) {
        load_cost(model, address);
    }
    CHECK_EQ(way_of(model, kA), 3);
    CHECK_EQ(way_of(model, kB), 0);
    CHECK_EQ(way_of(model, kC), 1);
    CHECK_EQ(way_of(model, kD), 2);
    for (int i = 0; i < 4; ++i) {
        CHECK_EQ(load_cost(model, kA), 2u);
        store_cost(model, kB);
        store_cost(model, kData + 0x7000);  // a miss
    }
    load_cost(model, kE);
    CHECK_EQ(way_of(model, kE), 3);
    CHECK_EQ(way_of(model, kA), -1);
    CHECK_EQ(model.state.victim, 0u);

    load_cost(model, kData + 0x100);  // another set
    CHECK_EQ(way_of(model, kData + 0x100), 0);
    load_cost(model, kA);
    CHECK_EQ(way_of(model, kA), 1);
    CHECK_EQ(way_of(model, kC), -1);

    model.state.seq = 1;
    cost_of(model, kAlu, 0x4'0800, CpuState{});  // a fetch
    CHECK_EQ(way_of(model, 0x4'0800), 2);
    CHECK_EQ(model.state.victim, 3u);

    // The invalidate does not reset it, and an invalid way gets no preference
    model.write_control(kCacheOn);
    model.state.fetch_line = kRamPc >> cache::kLineShift;
    load_cost(model, kData + 0x200);
    CHECK_EQ(way_of(model, kData + 0x200), 3);
}

TEST(round_robin_over_the_ways_that_may_be_filled) {
    CostModel model = cached_model(0x7F27);  // way 3 is not for data
    model.state.victim = 0;
    for (const auto& [address, way] : {std::pair{kData + 0x500, 0}, {kData + 0x510, 1}, {kData + 0x520, 2},
                                       {kData + 0x530, 0}}) {
        load_cost(model, address);
        CHECK_EQ(way_of(model, address), way);
    }

    // Data and instructions in turn, as the unit filled them
    model.state.victim = 1;
    std::vector<int> ways;
    for (uint32_t i = 0; i < 7; ++i) {
        const uint32_t address = (i % 2 == 0 ? kData + 0x800 : 0x4'0C00) + 0x10 * i;
        if (i % 2 == 0) {
            load_cost(model, address);
        } else {
            model.state.seq = 1;
            cost_of(model, kAlu, address, CpuState{});
        }
        ways.push_back(way_of(model, address));
    }
    CHECK(ways == (std::vector<int>{1, 2, 0, 1, 2, 3, 0}));

    const uint32_t victim = model.state.victim;
    model.write_control(0);
    model.write_control(0x7F27);
    CHECK_EQ(model.state.victim, victim);

    CostModel one_way = cached_model(0xF127);
    cost_of(one_way, kAlu, 0x4'0000, CpuState{});
    CHECK_EQ(way_of(one_way, 0x4'0000), 0);
}

TEST(invalidate_and_write_through) {
    CostModel model = cached_model();
    model.set_tag(7, 0x1234'5401);
    load_cost(model, kData);
    CHECK(model.ways_holding(kData) != 0);
    model.write_control(kCacheOn);
    CHECK_EQ(model.state.tags[7], 0x1234'5400u);  // the address stays
    CHECK_EQ(model.ways_holding(kData), 0u);

    CHECK_EQ(store_cost(model, kData + 0x40), 2u);
    CHECK_EQ(model.ways_holding(kData + 0x40), 0u);
    CHECK_EQ(model.state.cache_data_misses, 1u);
    CHECK_EQ(load_cost(model, kPeripheral), 5u);
    CHECK_EQ(store_cost(model, kPeripheral), 3u);
    CHECK_EQ(load_cost(model, 0xFFF0'0004), 2u);
    CHECK_EQ(model.state.cache_data_misses, 1u);
}

// Whatever the tags hold, the tables that the look-up uses are what they would be if worked out from them.
TEST(presence_follows_the_tags) {
    CostModel model = cached_model();
    constexpr uint32_t kLines[] = {0, 0x4000, 0x1'3570, 0x40'0000, 0x40'4000, 0x40'FFF0, 0x7'FFF0};
    const auto agrees = [&] {
        CostModel rebuilt = model;
        rebuilt.rebuild_presence();
        for (uint32_t i = 0; i < cache::kTagCount; ++i) {
            const uint32_t set = i / cache::kWays;
            for (const uint32_t line : {cache::line_address(model.state.tags[i], set), set << cache::kLineShift}) {
                if (line != cache::kNoAddress && model.ways_holding(line) != rebuilt.ways_holding(line)) {
                    return false;
                }
            }
        }
        for (const uint32_t line : kLines) {
            if (model.ways_holding(line) != rebuilt.ways_holding(line)) {
                return false;
            }
        }
        return true;
    };
    for (const uint32_t line : kLines) {
        load_cost(model, line);
        CHECK(agrees());
    }

    const auto put = [&](uint32_t way, uint32_t tag) {
        model.set_tag(cache::tag_index(cache::set_of(0x4000), way), tag);
        CHECK(agrees());
    };
    put(1, cache::tag_of(0x40'4000));        // the RAM's line of the same set
    put(1, cache::tag_of(0x90'0000));        // neither the flash's nor the RAM's
    CHECK_EQ(model.ways_holding(0x90'0000), 0u);
    put(2, 0x4000);                          // not valid
    put(3, cache::tag_of(0x4000) | 0xC00);   // another set's
    put(0, cache::tag_of(0x4000));
    put(1, cache::tag_of(0x4000));
    CHECK_EQ(model.ways_holding(0x4000), 3u);
    put(0, 0);
    CHECK_EQ(model.ways_holding(0x4000), 2u);
    model.write_control(kCacheOn);
    CHECK(agrees());
    CHECK_EQ(model.ways_holding(0x4000), 0u);
}

// The arrays through their registers: memory while the cache is off, and a line written there is what a read gets.
TEST(arrays) {
    constexpr uint32_t kControl = CacheController::kBase;
    constexpr uint32_t kTags = CacheController::kBase + CacheController::kTags;
    constexpr uint32_t kArray = CacheController::kBase + CacheController::kData;
    constexpr uint32_t kWord = 0xE814'77C7;
    Bench b;
    b.put32(0x600, kWord);
    b.start({}, psr::kS);
    b.machine.add(std::make_shared<CacheController>(), {CacheController::kBase, CacheController::kSize});
    Machine& m = b.machine;
    const auto read = [&](uint32_t address, unsigned size = 4) { return m.read(address, size, 0); };
    const auto write = [&](uint32_t address, uint32_t value) { m.write(address, 4, value, 0); };

    write(kTags + 0x40, 0x1122'3344);
    write(kArray + 0x1230, 0x5566'7788);
    CHECK_EQ(read(kTags + 0x40), 0x1122'3344u);
    CHECK_EQ(read(kArray + 0x1230), 0x5566'7788u);
    CHECK_EQ(read(kArray + 0x1232, 2), 0x7788u);
    CHECK_EQ(read(kControl), 0x4000'0000u);

    // A tag for address 0x600 in way 0 of its set, and a word
    write(kTags + 0x600, cache::tag_of(0x600));
    write(kArray + 0x600, 0xCAFE'F00D);
    CHECK_EQ(read(0x600), kWord);
    write(kControl, 0xF025);
    CHECK_EQ(read(kControl), 0x4000'F025u);
    CHECK_EQ(read(0x600), 0xCAFE'F00Du);
    CHECK_EQ(read(0x602, 2), 0xF00Du);
    write(kControl, 0xF027);  // invalidates it
    CHECK_EQ(read(0x600), kWord);
    CHECK_EQ(read(kTags + 0x600), 0x400u);

    // The data of a line that was filled is the memory's
    write(kControl, 0xFF25);
    m.cost.data(0x600, false);
    const int way = way_of(m.cost, 0x600);
    CHECK(way >= 0);
    CHECK_EQ(read(kArray + uint32_t(way) * 0x1000 + 0x600), kWord);
}

// A load of the lines' state gets the word that the fetch had last.
TEST(line_state_reads_the_bus) {
    constexpr uint32_t kState = CacheController::kBase + CacheController::kLineState;
    Bench b;
    b.put32(0x600, 0xE814'77C7);
    b.put(0x5F0, std::vector<uint16_t>(8, mov(1, 1)));
    b.start({}, psr::kS);
    b.machine.add(std::make_shared<CacheController>(), {CacheController::kBase, CacheController::kSize});
    b.machine.write(kState + 0x3C0, 1, 0, 0);
    b.machine.cost.state.seq = 2;  // not a change of flow's target
    CHECK_EQ(b.machine.read(kState + 0x3C0, 4, 0x5FC), 0xE814'77C7u);
    CHECK_EQ(b.machine.read(kState + 0x3C0, 4, 0x5FA), 0xE814'77C7u);
    CHECK_EQ(b.machine.read(kState + 0x3C2, 2, 0x5FA), 0x77C7u);
}

// ---------------------------------------------------------------------- fetches

TEST(fetch_by_line) {
    CostModel model = cached_model();
    CpuState state;
    model.state.victim = 2;
    model.state.seq = 1;
    CHECK_EQ(cost_of(model, kAlu, 0x4'0000, state), 1u + 1);
    CHECK_EQ(cost_of(model, kAlu, 0x4'0002, state), 1u);
    CHECK_EQ(cost_of(model, kAlu, 0x4'000E, state), 1u);
    CHECK_EQ(cost_of(model, kAlu, 0x4'0010, state), 1u + 1);
    CHECK_EQ(model.state.victim, 0u);
    CHECK_EQ(way_of(model, 0x4'0000), 2);
    CHECK_EQ(way_of(model, 0x4'0010), 3);

    // After a data access in the line's last slot
    for (const auto& [pc, wait] : {std::pair{0x4'2000u, 2u + 3}, {0x4'2010u, 2u}, {0x40'0200u, 2u}}) {
        model.state.prev_mem = 1;
        CHECK_EQ(cost_of(model, kAlu, pc, state), 1 + wait);
    }
    model.state.seq = 0;  // a change of flow's target
    CHECK_EQ(cost_of(model, kAlu, 0x4'3000, state), 1u + 4);
    CHECK_EQ(model.state.cache_fetch_misses, 6u);
}

// A data access in slot 4 to 7 of a line holds up the next line's fill, the longer the earlier it is.
TEST(fill_after_a_data_access) {
    constexpr uint32_t kLine = 0x4'1000;
    for (uint32_t slot = 0; slot < 8; ++slot) {
        CostModel model = cached_model();
        CpuState state;
        state.r[4] = kData;
        model.data(kData, false);
        model.state.fetch_line = kLine >> cache::kLineShift;
        model.state.seq = 3;
        model.state.buffer_lines[0] = model.flash_line_of(kLine);
        for (uint32_t i = 0; i < 8; ++i) {
            cost_of(model, i == slot ? kLoad : kAlu, kLine + 2 * i, state);
        }
        CHECK_EQ(cost_of(model, kAlu, kLine + 16, state) - 1, slot < 4 ? 1u : 2 + 7 - slot);
    }
    // For an lrw each slot counts as the one before
    CHECK_EQ(CostModel::prev_mem_after(kRamPc + 8, true, 0, false), 4u);
    CHECK_EQ(CostModel::prev_mem_after(kRamPc + 8, true, 0, true), 0u);
    CHECK_EQ(CostModel::prev_mem_after(kRamPc + 10, true, 0, true), 4u);
    CHECK_EQ(CostModel::prev_mem_after(kRamPc, true, 0, true), 0u);
}

// A fill keeps the bus from the data accesses right after it: 3 less their distance in sequence, 4 after a jump.
TEST(data_access_after_a_fill) {
    Bench b;
    b.put(0x5000, {kAlu, kLoad, br(4, 4), kLoad, kAlu, kAlu, kAlu, kAlu});
    b.put(0x6000, {kLoad, kLoad, kLoad, kLoad, kLoad, kAlu, kAlu, kAlu});
    b.put(0x7000, {kLoad, kAlu, kAlu, kAlu, kLoad, kAlu, kAlu, kAlu});
    b.put(0x7010, std::vector<uint16_t>(8, kAlu));
    b.start({}, psr::kS);
    CostModel& model = b.machine.cost;
    model.write_control(kCacheOn);
    model.data(kData, false);
    CpuState state;
    state.r[4] = kData;
    const auto cost_after = [&](uint32_t seq, uint16_t word, uint32_t pc) {
        model.state.seq = seq;
        model.state.prev_mem = 0;
        model.state.pair = 0;
        return cost_of(model, word, pc, state);
    };
    CHECK_EQ(cost_after(3, kAlu, 0x5000), 1u + 1 + 2);  // the load behind the br does not count
    CHECK_EQ(cost_after(0, kLoad, 0x6000), 2u + 4 + (4 + 3 + 2 + 1));

    uint32_t line = cost_after(3, kLoad, 0x7000);
    for (uint32_t i = 1; i < 8; ++i) {
        model.state.pair = 0;
        line += cost_of(model, i == 4 ? kLoad : kAlu, 0x7000 + 2 * i, state);
    }
    CHECK_EQ(line, 8u + 2 + 1 + 3);
    CHECK_EQ(cost_of(model, kAlu, 0x7010, state), 1u + (2 + 4 - 1) - 3);  // the two waits overlap

    CostModel alone = cached_model();  // with no code to look at
    alone.state.seq = 3;
    CHECK_EQ(cost_of(alone, kAlu, 0x5000, state), 1u + 1);
}

// The target of a taken change of flow waits for what the line that it leaves still has the bus for.
TEST(target_after_a_fill) {
    Bench b;
    const auto put_br = [&](uint32_t at, uint32_t to) { b.put16(at, br(at, to)); };
    for (uint32_t pc = 0x6000; pc < 0x6320; pc += 2) {
        b.put16(pc, kAlu);
    }
    put_br(0x6000, 0x6400);
    put_br(0x602E, 0x6440);
    put_br(0x605E, 0x6480);
    put_br(0x609E, 0x60B0);
    put_br(0x6100, 0x6400);
    put_br(0x614E, 0x6400);
    b.put16(0x6200, bt(0x6200, 0x6480));
    put_br(0x6312, 0x6600);
    b.start({}, psr::kS);
    CostModel& model = b.machine.cost;
    model.write_control(kCacheOn);
    CpuState state;
    const auto word_at = [&](uint32_t pc) { return load_be16(&b.rom[pc]); };

    // From a jump's target at `from` up to the br at `to`, whose cost is counted, and its target's
    const auto run = [&](uint32_t from, uint32_t to, uint32_t target) {
        jump_to(model);
        model.state.flow_pending = 0;
        uint32_t cost = 0;
        for (uint32_t pc = from; pc <= to; pc += 2) {
            cost = cost_of(model, word_at(pc), pc, state);
        }
        return cost + cost_of(model, kAlu, target, state);
    };
    constexpr uint32_t kBoth = 2 + 1;  // the br and the kAlu
    constexpr uint32_t kFill = 4;
    CHECK_EQ(run(0x6000, 0x6000, 0x6400), kFill + kBoth + kFill + 3);  // the line's own fill
    CHECK_EQ(run(0x602C, 0x602E, 0x6440), kBoth + kFill + 8);          // the next line's prefetch
    CHECK_EQ(run(0x605C, 0x605E, 0x6480), kBoth + kFill + 11);         // from another flash line
    CHECK_EQ(run(0x609C, 0x609E, 0x60B0), kBoth + kFill + 8);          // which the target is in
    CHECK_EQ(run(0x6100, 0x6100, 0x6400), kFill + kBoth);              // a target in the cache waits for no fill
    CHECK_EQ(run(0x614C, 0x614E, 0x6400), kBoth + 8);                  // but for a prefetch
    CHECK_EQ(run(0x630C, 0x6312, 0x6600), kBoth + kFill + 6);          // what the line before has left

    // Not taken, it drops the wait
    jump_to(model);
    for (uint32_t pc = 0x6200; pc < 0x6210; pc += 2) {
        cost_of(model, word_at(pc), pc, state);
    }
    CHECK_EQ(cost_of(model, kAlu, 0x6210, state), 1u + 1);

    CostModel alone = cached_model();
    jump_to(alone);
    cost_of(alone, br(0, 0x400), 0x1000, state);
    CHECK_EQ(cost_of(alone, kAlu, 0x1400, state), 1 + kFill);
}

// The same from a line that was entered in sequence, with nothing left of an earlier prefetch.
TEST(target_after_a_fill_in_sequence) {
    Bench b;
    for (uint32_t pc = 0x6000; pc < 0x6200; pc += 2) {
        b.put16(pc, kAlu);
    }
    b.put16(0x6002, br(0x6002, 0x6400));
    b.put16(0x6106, br(0x6106, 0x610C));
    b.start({}, psr::kS);
    CostModel& model = b.machine.cost;
    model.write_control(kCacheOn);
    CpuState state;
    const auto run = [&](uint32_t from, uint32_t to, uint32_t target) {
        jump_to(model);
        model.state.seq = 3;
        uint32_t cost = 0;
        for (uint32_t pc = from; pc <= to; pc += 2) {
            cost = cost_of(model, load_be16(&b.rom[pc]), pc, state);
        }
        return cost + cost_of(model, kAlu, target, state);
    };
    CHECK_EQ(run(0x6000, 0x6002, 0x6400), 3u + 4 + (3 - 1));
    CHECK_EQ(run(0x6100, 0x6106, 0x610C), 3u + 2);  // its own line: never less than 2
}

// A miss in a line that the fetch has just filled waits as after a miss or as after none, whatever the access before.
TEST(miss_in_a_fresh_line) {
    Bench b;
    b.put(0x6000, std::vector<uint16_t>(16, kAlu));
    b.put16(0x600E, kLoad);
    b.start({}, psr::kS);
    CostModel& model = b.machine.cost;
    model.write_control(kCacheOn);
    load_cost(model, kData + 0x100);
    load_cost(model, kData + 0x200);
    CpuState state;
    state.r[4] = kData + 0x100;
    model.state.pair = 0;
    cost_of(model, kLoad, kRamPc, state);  // a hit: 3 by the table
    jump_to(model);
    model.state.seq = 3;
    for (uint32_t pc = 0x6000; pc < 0x600E; pc += 2) {
        cost_of(model, kAlu, pc, state);
    }
    state.r[4] = kData + 0x900;
    CHECK_EQ(cost_of(model, kLoad, 0x600E, state), 2u + 2);
}

// A literal that hits is not the access before a miss.
TEST(literal_keeps_the_history) {
    CostModel model = cached_model();
    constexpr uint32_t kAt = 0x4'1000;
    model.data(kAt, false);
    CpuState state;
    state.r[4] = kData + 0x500;
    model.state.fetch_line = kAt >> cache::kLineShift;
    model.state.pair = 0;
    cost_of(model, kLoad, kAt, state);
    cost_of(model, lrw(3, kAt + 2, kAt + 12), kAt + 2, state);
    state.r[4] = kData + 0x900;
    CHECK_EQ(cost_of(model, kLoad, kAt + 4, state), 2u + 3);  // after a hit it would be 5
}

// Reading the last word of a line that it filled, the fetch brings the next one into the cache too.
TEST(prefetched_line) {
    CostModel model = cached_model();
    CpuState state;
    state.r[4] = kData + 0x8000;
    constexpr uint32_t kOut = 0x40'2000;
    // In from a jump at `from`, out by a br at `to`. A load at `load`.
    const auto run = [&](uint32_t from, uint32_t to, uint32_t out, uint32_t load = 0) {
        jump_to(model);
        for (uint32_t pc = from; pc < to; pc += 2) {
            cost_of(model, pc == load ? kLoad : kAlu, pc, state);
        }
        cost_of(model, br(to, out), to, state);
        cost_of(model, kAlu, out, state);
    };
    const auto enter = [&](uint32_t pc) {
        jump_to(model);
        return cost_of(model, kAlu, pc, state);
    };
    const uint64_t misses = model.state.cache_fetch_misses;
    const uint32_t victim = model.state.victim;
    run(0x40'1000, 0x40'100C, kOut);
    CHECK(model.ways_holding(0x40'1010) != 0);
    CHECK_EQ(model.state.cache_fetch_misses, misses + 3);
    CHECK_EQ(model.state.victim, (victim + 3) % cache::kWays);

    // Its first fetch pays a fill and places nothing
    CHECK_EQ(enter(0x40'1010), 1u + 4);
    CHECK_EQ(model.state.victim, (victim + 3) % cache::kWays);
    CHECK_EQ(enter(0x40'1010), 1u);

    run(0x40'300A, 0x40'300A, kOut);  // a target at byte 10 that leaves at once
    CHECK_EQ(model.ways_holding(0x40'3010), 0u);
    run(0x40'400C, 0x40'400C, kOut);  // at byte 12
    CHECK(model.ways_holding(0x40'4010) != 0);
    run(0x40'5000, 0x40'500E, kOut, 0x40'500C);  // a load after that read
    CHECK_EQ(model.ways_holding(0x40'5010), 0u);
    run(kOut, kOut + 0xE, 0x40'6000);  // a line that was in the cache
    CHECK_EQ(model.ways_holding(kOut + 0x10), 0u);

    jump_to(model);
    for (uint32_t pc = 0x40'9000; pc < 0x40'9010; pc += 2) {
        cost_of(model, kAlu, pc, state);
    }
    CHECK_EQ(cost_of(model, kAlu, 0x40'9010, state), 1u + 1);  // in sequence, a fill as any other

    model.cfg.prefetch_places = 0;
    run(0x40'A000, 0x40'A00C, kOut);
    CHECK_EQ(model.ways_holding(0x40'A010), 0u);
}

// The second cycle of a mult in a flash line's last slot is the next line's fill.
TEST(multiply_before_a_fill) {
    for (const uint32_t line : {0x4'1010u, 0x4'1000u}) {
        for (const uint32_t ry : {0x7FFF'FFFFu, 1u}) {
            CostModel model = cached_model();
            CpuState state;
            state.r[3] = ry;
            model.state.fetch_line = line >> cache::kLineShift;
            model.state.seq = 3;
            for (uint32_t i = 0; i < 7; ++i) {
                cost_of(model, kAlu, line + 2 * i, state);
            }
            CHECK_EQ(cost_of(model, mult(2, 3), line + 14, state), ry == 1 ? 1u : 2u);
            CHECK_EQ(cost_of(model, kAlu, line + 16, state), line == 0x4'1010 && ry != 1 ? 1u : 2u);
        }
    }
}

// ---------------------------------------------------------------------- data

// What a miss waits by the access before it and the instructions since.
TEST(miss_by_the_access_before_it) {
    constexpr uint32_t kNew = 0x500;
    constexpr uint32_t kHeld = 0x100;
    constexpr uint32_t kFilled = 0x200;  // by the last fill
    struct Case {
        const char* name;
        uint16_t word;
        uint32_t line;
        std::array<uint32_t, 5> waits;
        uint32_t beyond_a_branch;
    };
    constexpr Case kCases[] = {
        {"a miss", kLoad, kNew, {5, 3, 3, 2, 2}, 4},
        {"a hit", kLoad, kHeld, {5, 4, 3, 3, 3}, 3},
        {"a store", kStore, kHeld, {6, 3, 3, 3, 3}, 3},
        {"a hit in the line just filled", kLoad, kFilled, {4, 3, 3, 2, 2}, 2},
        {"a store into it", kStore, kFilled, {4, 3, 3, 2, 2}, 2},
    };
    for (const Case& c : kCases) {
        const auto wait = [&](uint32_t between, bool branch) {
            CostModel model = cached_model();
            load_cost(model, kData + kHeld);
            load_cost(model, kData + kFilled);
            CpuState state;
            state.r[4] = kData + c.line;
            model.state.pair = 0;
            cost_of(model, c.word, kRamPc, state);
            for (uint32_t i = 1; i <= between; ++i) {
                cost_of(model, branch && i == between ? br(0, 2) : movi(2, 0), kRamPc + 2 * i, state);
            }
            model.state.pair = 0;
            model.state.fetch_line = kRamPc >> cache::kLineShift;
            state.r[4] = kData + 0x900;
            return cost_of(model, kLoad, kRamPc + 2 + 2 * between, state) - 2;
        };
        for (uint32_t between = 0; between < c.waits.size(); ++between) {
            mctest::check(wait(between, false) == c.waits[between], c.name);
        }
        for (uint32_t between = 1; between < 4; ++between) {
            mctest::check(wait(between, true) == c.beyond_a_branch, c.name);
        }
    }
}

// A store waits for the rest of a fill, if it comes within three instructions.
TEST(store_after_a_fill) {
    for (uint32_t between = 0; between < 4; ++between) {
        CostModel model = cached_model();
        make_misses_flat(model);
        CpuState state;
        state.r[4] = kData + 0x300;
        CHECK_EQ(cost_of(model, kLoad, kRamPc, state), 2u + 2);
        for (uint32_t i = 1; i <= between; ++i) {
            cost_of(model, movi(2, 0), kRamPc + 2 * i, state);
        }
        const uint32_t pc = kRamPc + 2 + 2 * between;
        model.state.pair = 0;
        CHECK_EQ(cost_of(model, kStore, pc, state), between < 3 ? 4u : 2u);
        model.state.pair = 0;
        CHECK_EQ(cost_of(model, kStore, pc + 2, state), 2u);
    }
}

// Two accesses in a row share a cycle. An lrw costs one alone, and does not pair with the others.
TEST(accesses_pair) {
    CostModel model = cached_model();
    model.data(kData, false);
    model.data(kRamPc, false);
    CpuState state;
    state.r[4] = kData;
    const auto costs = [&](std::initializer_list<uint16_t> words) {
        model.state.pair = 0;
        std::vector<uint32_t> result;
        uint32_t pc = kRamPc + 2;
        for (const uint16_t word : words) {
            result.push_back(cost_of(model, word, pc, state));
            pc += 2;
        }
        return result;
    };
    constexpr uint16_t kLrw = lrw(3, 0, 0);
    using Costs = std::vector<uint32_t>;
    CHECK(costs({kLoad, kLoad, kLoad, kLoad, kAlu, kLoad}) == (Costs{2, 1, 2, 1, 1, 2}));
    CHECK(costs({kLrw, kAlu, kLrw, kLrw, kLrw, kAlu}) == (Costs{1, 1, 1, 2, 1, 1}));
    CHECK(costs({kLrw, kLoad, kLrw, kLoad, kLoad}) == (Costs{1, 2, 1, 2, 1}));

    CostModel off;
    off.state.pair = 1;
    CHECK_EQ(cost_of(off, kLoad, kRamPc, state), 3u);
}

// An lrw that misses in another flash line costs two more if the next instruction uses the register.
TEST(literal_used_at_once) {
    constexpr uint16_t kLrw = lrw(3, kRamPc, ((kRamPc + 2) & ~3u) + 1020);
    const auto miss_and_hit = [&](CostModel::CodeReads reads) {
        CostModel model = cached_model();
        model.code_reads = reads;
        const uint32_t miss = cost_of(model, kLrw, kRamPc, CpuState{});
        model.state.fetch_line = kRamPc >> cache::kLineShift;
        model.state.pair = 0;
        return std::pair{miss, cost_of(model, kLrw, kRamPc, CpuState{})};
    };
    const auto unused = miss_and_hit([](const void*, uint32_t, uint32_t) { return false; });
    const auto used = miss_and_hit([](const void*, uint32_t, uint32_t reg) { return reg == 3; });
    CHECK_EQ(used.first, unused.first + 2);
    CHECK_EQ(used.second, unused.second);
}

TEST(register_lists_and_registers_of_the_cache) {
    CostModel model = cached_model();
    model.data(kData + 0x800, false);
    model.data(kData + 0x810, false);
    CpuState state;
    state.r[0] = kData + 0x800;
    cost_of(model, kAlu, kRamPc, state);
    model.state.fill_streak = 0;
    CHECK_EQ(cost_of(model, stm(9), kRamPc + 2, state), 7u + 1);

    for (const uint32_t cost : {2u, 3u, 2u}) {
        CHECK_EQ(load_cost(model, CacheController::kBase), cost);
    }
    CHECK_EQ(load_cost(model, 0xFFF0'0004), 2u);
    CHECK_EQ(load_cost(model, 0xFFF0'0004), 2u);
}

// ---------------------------------------------------------------------- peripherals

TEST(peripheral_accesses) {
    CostModel model = cached_model();
    for (const uint32_t cost : {5u, 6u, 5u}) {
        CHECK_EQ(load_cost(model, kPeripheral), cost);
    }

    model.data(kRamPc, false);
    CpuState state;
    state.r[4] = kPeripheral;
    const auto after_a_read = [&](uint32_t between, uint16_t word) {
        model.state.bus_phase = 0;
        model.state.pair = 0;
        CHECK_EQ(cost_of(model, kLoad, kRamPc, state), 5u);
        for (uint32_t i = 1; i <= between; ++i) {
            cost_of(model, kAlu, kRamPc + 2 * i, state);
        }
        return cost_of(model, word, kRamPc + 2 + 2 * between, state);
    };
    // The write of a register's read-modify-write
    CHECK_EQ(after_a_read(0, kStore), 2u);
    CHECK_EQ(after_a_read(1, kStore), 2u);
    CHECK_EQ(after_a_read(2, kStore), 2u);
    CHECK_EQ(after_a_read(3, kStore), 3u);
    CHECK_EQ(cost_of(model, kStore, kRamPc + 10, state), 3u);

    // An lrw pays for the read right before it, if that has not paid itself
    const uint16_t literal = lrw(3, 0, 0);
    CHECK_EQ(after_a_read(1, literal), 1u);
    CHECK_EQ(after_a_read(0, literal), 2u);
    CHECK_EQ(cost_of(model, kLoad, kRamPc + 4, state), 5u);

    // Another data access between
    model.state.bus_phase = 0;
    cost_of(model, kLoad, kRamPc, state);
    state.r[4] = kData;
    cost_of(model, kLoad, kRamPc + 2, state);
    state.r[4] = kPeripheral;
    CHECK_EQ(cost_of(model, kStore, kRamPc + 4, state), 3u);
}

// With the MPU on.
TEST(peripheral_accesses_under_the_mpu) {
    CostModel model = cached_model();
    model.mpu_enabled = true;
    model.data(kRamPc, false);
    CpuState state;
    state.r[4] = kPeripheral;
    const auto five_of = [&](uint16_t word) {
        model.state.fill_streak = 0;
        std::vector<uint32_t> costs;
        for (uint32_t i = 0; i < 5; ++i) {
            costs.push_back(cost_of(model, word, kRamPc + 2 * i, state));
        }
        return costs;
    };
    CHECK(five_of(kLoad) == (std::vector<uint32_t>{5, 4, 5, 4, 5}));
    CHECK(five_of(kStore) == (std::vector<uint32_t>{6, 5, 4, 5, 4}));

    for (uint32_t between = 1; between <= 3; ++between) {
        model.state.fill_streak = 0;
        CHECK_EQ(cost_of(model, kLoad, kRamPc, state), 5u);
        for (uint32_t i = 1; i <= between; ++i) {
            cost_of(model, kAlu, kRamPc + 2 * i, state);
        }
        CHECK_EQ(cost_of(model, kStore, kRamPc + 2 + 2 * between, state), between < 3 ? 5u : 6u);
    }

    model.state.fill_streak = 0;
    cost_of(model, kLoad, kRamPc, state);
    state.r[4] = kData;
    cost_of(model, kLoad, kRamPc + 2, state);
    state.r[4] = kPeripheral;
    CHECK_EQ(cost_of(model, kStore, kRamPc + 4, state), 6u);
    model.state.fill_streak = 0;
    cost_of(model, lrw_here(kRamPc), kRamPc, state);
    CHECK_EQ(cost_of(model, kLoad, kRamPc + 2, state), 5u);

    CostModel off;
    off.mpu_enabled = true;
    CHECK_EQ(load_cost(off, kPeripheral), 5u);
    CHECK_EQ(store_cost(off, kPeripheral), 5u);
    CHECK_EQ(load_cost(off, kData), 3u);
}

// ---------------------------------------------------------------------- loops and programs

TEST(loops_fold) {
    CostModel model = cached_model();
    model.data(kRamPc, false);
    CpuState state;
    state.c = 1;
    const uint16_t back = bt(4, 0);
    const auto run = [&](uint32_t before) {
        uint32_t pc = kRamPc;
        for (uint32_t i = 0; i < before; ++i, pc += 2) {
            CHECK_EQ(cost_of(model, kAlu, pc, state), 1u);
        }
        return cost_of(model, back, pc, state);
    };
    model.state.seq = 0;
    CHECK_EQ(run(3), 0u);
    CHECK_EQ(run(2), 2u);  // too few since the target

    const auto after = [&](uint32_t seq, uint16_t word, uint32_t pc) {
        model.state.seq = seq;
        model.state.fetch_line = pc >> cache::kLineShift;
        return cost_of(model, word, pc, state);
    };
    CHECK_EQ(after(3, bt(0, 4), kRamPc), 2u);          // forwards
    CHECK_EQ(after(3, bt(32, 0), kRamPc + 32), 2u);    // further back than the run
    CHECK_EQ(after(4, br(16, 10), kRamPc + 16), 0u);
    CHECK_EQ(after(3, br(16, 10), kRamPc + 16), 2u);
    state.c = 0;
    CHECK_EQ(after(3, back, kRamPc + 4), 1u);
}

// A step is one instruction, also at a folded branch that costs no cycle.
TEST(step_over_a_branch_that_costs_nothing) {
    Bench b;
    b.start({addi(1, 1), addi(1, 1), addi(1, 1), addi(1, 1), br(8, 0)}, psr::kS);
    b.machine.cost.write_control(kCacheOn);
    b.machine.run_until(6000);
    bool free_branch = false;
    for (int i = 0; i < 40; ++i) {
        const uint32_t pc = b.machine.cpu.pc;
        const uint32_t count = b.r(1);
        const uint64_t cycles = b.machine.cpu.cycles;
        bool executed = false;
        b.machine.step_instruction(sim::kNever, executed);
        CHECK(executed);
        const bool branch = pc == kCode + 8;
        CHECK_EQ(b.machine.cpu.pc, branch ? kCode : pc + 2);
        CHECK_EQ(b.r(1), branch ? count : count + 1);
        free_branch = free_branch || (branch && b.machine.cpu.cycles == cycles);
    }
    CHECK(free_branch);
}

// Wherever a run ends, every engine is at the same instruction with the same state: a loop over several lines, one of
// them in the cache already, with a literal, a multiply, loads and stores, register lists, and a branch.
TEST(engines_agree_at_every_limit) {
    constexpr uint32_t kAt = 0x18;
    for (const uint32_t control : {kCacheOn, 0x0F27u, 0xF127u, 0xFF23u}) {
        for (uint64_t cycles = 1; cycles <= 160; ++cycles) {
            struct Outcome {
                CpuState cpu;
                CostState cost;
            };
            std::vector<Outcome> outcomes;
            for (const Engine engine : kEngines) {
                Bench b(engine);
                b.put(kCode + kAt, {movi(2, 3), lrw(4, kAt + 2, 0x40), subi(2, 1), mult(5, 2), ld(6, 7, 0),
                                    st(5, 7, 4), cmpnei(2, 0), stm(14), ldm(14), ld(6, 7, 32),
                                    bt(kAt + 20, kAt + 4), br(0, 0)});
                b.put32(kCode + 0x40, 0x1234'5678);
                b.start({}, psr::kS);
                CostModel& cost = b.machine.cost;
                cost.write_control(control);
                for (const auto& [address, way] : {std::pair{kCode + 0x20, 2u}, {kRam, 1u}}) {
                    cost.set_tag(cache::tag_index(cache::set_of(address), way), cache::tag_of(address));
                }
                // Each register a value of its own: an engine that loses one that the loop does not write is found
                for (uint32_t i = 0; i < 16; ++i) {
                    b.r(i) = 0x5A00'0000 + i * 0x0101'0101;
                }
                b.machine.cpu.pc = kCode + kAt;
                b.machine.cpu.c = 1;
                b.r(0) = kRam + 0x100;
                b.r(5) = 0x00FF'F00F;
                b.r(7) = kRam;
                b.machine.run_until(cycles * b.machine.ticks_per_core_cycle());
                outcomes.push_back({b.machine.cpu, cost.state});
            }
            const Outcome& first = outcomes.front();
            for (const Outcome& outcome : outcomes) {
                CHECK_EQ(outcome.cpu.pc, first.cpu.pc);
                CHECK_EQ(outcome.cpu.cycles, first.cpu.cycles);
                CHECK_EQ(outcome.cpu.c, first.cpu.c);
                CHECK(outcome.cpu.r == first.cpu.r);
                CHECK(outcome.cost == first.cost);
            }
        }
    }
}
