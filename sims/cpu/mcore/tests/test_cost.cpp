// The cost model with the code uncached: what an instruction costs by operation, operands, memory and place, against
// figures that were measured on a unit; the bound that the JIT relies on; and a program's cycles on every engine. With
// the code cached: test_cache.cpp.
#include <iterator>
#include <random>
#include <utility>
#include <vector>

#include "cost_cases.h"
#include "machine_cases.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;

namespace {

constexpr uint32_t kLine = 0x4'1000;       // a flash line, with the code
constexpr uint32_t kOtherLine = 0x4'1100;  // another, with data

// In the flash, its line in the buffer, after `seq` instructions in sequence.
uint32_t flash_cost(CostModel& model, uint16_t word, uint32_t pc, uint32_t seq, const CpuState& state) {
    model.state.buffer_lines[0] = model.flash_line_of(pc);
    model.state.seq = seq;
    return cost_of(model, word, pc, state);
}

// CostModel::code_alu_dest for code with one ALU instruction, at kAt, which writes kRegister.
template <uint32_t kAt, uint32_t kRegister>
uint32_t alu_at(const void*, uint32_t pc) {
    return pc == kAt ? kRegister : CostModel::kNoRegister;
}

// CostModel::code_read_neighbours with the same answer everywhere.
template <uint32_t kFound>
uint32_t neighbours(const void*, uint32_t, uint32_t) {
    return kFound;
}

}  // namespace

// ---------------------------------------------------------------------- single instructions

TEST(alu_and_branches) {
    CostModel model;
    CpuState state;
    CHECK_EQ(cost_of(model, kAlu, kRamPc, state), 1u);
    CHECK_EQ(cost_of(model, idly4(), kRamPc, state), 1u);
    CHECK_EQ(cost_of(model, loopt(3, kRamPc, kRamPc - 2), kRamPc, state), 1u);  // before the exception that it takes
    CHECK_EQ(cost_of(model, br(kRamPc, kRamPc), kRamPc, state), 4u);

    // A bt that follows an instruction in sequence, at a 2-byte address
    state.c = 1;
    model.state.seq = 1;
    CHECK_EQ(cost_of(model, bt(kRamPc + 2, kRamPc - 4), kRamPc + 2, state), 5u);
    CHECK_EQ(cost_of(model, bf(kRamPc, kRamPc - 4), kRamPc, state), 1u);
}

TEST(accesses_by_memory) {
    constexpr uint32_t kMios = 0xF8'0000;
    constexpr uint32_t kQspi = 0xDB'0000;
    struct Case {
        const char* name;
        uint32_t address;
        uint32_t load;
        uint32_t store;
    };
    constexpr Case kCases[] = {
        {"RAM", kData + 0x200, 3, 3},
        {"a peripheral", kMios, 5, 5},
        {"a FlexCAN message buffer", 0xDD'0080, 6, 5},
        {"the other FlexCAN's", 0xFA'0278, 6, 5},
        {"FlexCAN's timer", 0xDD'0008, 5, 5},
        {"FlexCAN's last register before the buffers", 0xDD'007C, 5, 5},
        {"the QSPI's receive RAM", kQspi + 0x47C, 6, 6},
        {"the QSPI's registers", kQspi, 5, 5},
        {"the MPU", 0xFFF0'0004, 2, 2},
        {"the cache's control", 0xFFF8'0000, 3, 2},
    };
    for (const Case& c : kCases) {
        CostModel model;
        mctest::check(load_cost(model, c.address) == c.load, c.name);
        mctest::check(store_cost(model, c.address) == c.store, c.name);
    }
}

TEST(register_lists) {
    CostModel model;
    CpuState state;
    state.r[0] = kData + 0x300;
    state.r[3] = kData + 0x300;
    CHECK_EQ(cost_of(model, stm(9), kRamPc, state), 2u * 7 + 1);
    for (const uint16_t word : {stm(12), ldm(12), ldq(3), stq(3)}) {
        CHECK_EQ(cost_of(model, word, kRamPc, state), 2u * 4 + 1);
        CHECK_EQ(cost_of(model, word, kRamPc + 2, state), 2u * 4 + 2);  // the second half of a word
    }
}

// The same cached or not.
TEST(multiply_and_divide) {
    for (CostModel model : {CostModel(), cached_model()}) {
        const auto cost = [&](uint16_t word, uint32_t r1, uint32_t r2, uint32_t r3) {
            CpuState state;
            state.r[1] = r1;
            state.r[2] = r2;
            state.r[3] = r3;
            return cost_of(model, word, kRamPc, state);
        };
        for (const uint32_t ry : {0u, 1u, 0x7FFFu, 0xFFFF'8000u, 0xFFFF'FFFFu}) {
            CHECK_EQ(cost(mult(2, 3), 0, 0x7FFF'FFFF, ry), 1u);
        }
        for (const uint32_t ry : {0x8000u, 0xFFFF'7FFFu, 0xFFFFu, 0x8000'0000u, 0x7FFF'FFFFu}) {
            CHECK_EQ(cost(mult(2, 3), 0, 0, ry), 2u);
            CHECK_EQ(cost(mulsh(2, 3), 0, 0, ry), 1u);
        }

        CHECK_EQ(cost(divu(2), 7, 100, 0), 9u);
        CHECK_EQ(cost(divu(2), 7, 3, 0), 4u);  // the divisor is the larger
        CHECK_EQ(cost(divu(2), 1, 0xFFFF'FFFF, 0), 36u);
        CHECK_EQ(cost(divs(2), 7, uint32_t(-100), 0), 11u);
        CHECK_EQ(cost(divs(2), 1, 0x8000'0000, 0), 38u);
        CHECK_EQ(cost(divs(2), uint32_t(-1), 0x8000'0000, 0), 37u);
        CHECK_EQ(cost(divs(2), 1, uint32_t(-1), 0), 7u);
        CHECK_EQ(cost(divs(2), uint32_t(-1), 0x7FFF'FFFF, 0), 37u);
        CHECK_EQ(cost(divs(2), 1, 0x7FFF'FFFF, 0), 36u);
    }
}

// Two for the PSR and the FPSR, whatever is written, cached or not.
TEST(control_register_writes) {
    for (CostModel model : {CostModel(), cached_model()}) {
        CpuState state;
        for (const uint32_t value : {0x8000'0110u, 0x8000'0140u, 0x8000'0100u}) {
            state.r[1] = value;
            CHECK_EQ(cost_of(model, mtcr(1, 0), kRamPc, state), 2u);
        }
        CHECK_EQ(cost_of(model, mtcr(1, 3), kRamPc, state), 2u);
        CHECK_EQ(cost_of(model, mtcr(1, control::kEpc), kRamPc, state), 1u);
        CHECK(model.bound(decode(mtcr(1, 3), kRamPc), kRamPc) >= 2);
    }
}

// The round trips that were measured: a trap 10.9 uncached and 8.9 cached, an interrupt 12.8 and 8.0.
TEST(exception_entry) {
    constexpr uint32_t kUncachedReturn = 4;
    constexpr uint32_t kCachedReturn = 2;
    CostModel off;
    CHECK_EQ(off.enter(kData, false) + 1 + kUncachedReturn, 11u);
    CHECK_EQ(off.enter(kData, true) + kUncachedReturn, 13u);
    CHECK_EQ(off.enter(0x4'0000 + 4 * 60, true), 5u + 1 + 2 + 1 + 3);  // the vector in the flash

    CostModel on = cached_model();
    on.data(kData, false);  // the vector's line
    CHECK_EQ(on.enter(kData, false) + 1 + kCachedReturn, 9u);
    CHECK_EQ(on.enter(kData, true) + kCachedReturn, 8u);

    // To a handler that starts with a jump
    CHECK_EQ(off.enter(kData, false, true) + 2, off.enter(kData, false, false));
    CHECK_EQ(on.enter(kData, false, true) + 1, on.enter(kData, false, false));
    CHECK_EQ(on.enter(kData, true, true) + 1, on.enter(kData, true, false));
}

// A return resumes the interrupted instructions in sequence only if its handler ran straight through, and not for
// uncached code in the flash.
TEST(return_from_a_straight_handler) {
    constexpr uint32_t kHandler = kRamPc + 0x40;
    const auto seq_after = [](CostModel& model, uint32_t handler, bool branch, uint32_t to) {
        CpuState state;
        state.cr[control::kFpc] = to;
        model.state.seq = 10;
        model.enter(kData, true, false, handler);
        CHECK_EQ(model.state.seq, 0u);
        cost_of(model, kAlu, kHandler, state);
        cost_of(model, branch ? br(0, 2) : kAlu, kHandler + 2, state);
        cost_of(model, rfi(), kHandler + 4, state);
        return model.state.seq;
    };
    CostModel on = cached_model();
    CHECK_EQ(seq_after(on, kHandler, false, kRamPc), 13u);  // with the handler's two and the rfi
    CHECK_EQ(seq_after(on, kHandler, true, kRamPc), 0u);
    CHECK_EQ(seq_after(on, CostState::kNoLine, false, kRamPc), 0u);
    CostModel off;
    CHECK_EQ(seq_after(off, kHandler, false, kRamPc), 13u);
    CHECK_EQ(seq_after(off, kHandler, false, 0x4'0000), 0u);
}

// ---------------------------------------------------------------------- branches

TEST(branches_by_place_and_target) {
    CostModel model;
    CpuState state;
    const auto br_cost = [&](uint32_t from, uint32_t to) {
        return flash_cost(model, br(kLine + from, kLine + to), kLine + from, 0, state);
    };
    CHECK_EQ(br_cost(30, 0x22), 4u);           // from the line's last word into the next line
    CHECK_EQ(br_cost(30, 0x10), 4u + 6);       // into its own
    CHECK_EQ(br_cost(30, uint32_t(-0x10)), 4u + 3);  // elsewhere
    CHECK_EQ(br_cost(24, 0x10), 4u);           // from before the last word it makes no difference
    CHECK_EQ(br_cost(24, uint32_t(-0x10)), 4u);

    // Through a register the same
    const auto jump_cost = [&](uint16_t word, uint32_t from, uint32_t to, uint32_t seq) {
        state.r[5] = kLine + to;
        return flash_cost(model, word, kLine + from, seq, state);
    };
    CHECK_EQ(jump_cost(jmp(5), 8, 0x40, 0), 4u);
    CHECK_EQ(jump_cost(jmp(5), 8, 0x42, 1), 5u);  // a 2-byte target, after an instruction in sequence
    CHECK_EQ(jump_cost(jsr(5), 28, 0x10, 0), 4u + 6);
    CHECK_EQ(jump_cost(jsr(5), 28, 0x20, 0), 4u);

    // Not taken in the last slot of the line's first half
    CHECK_EQ(flash_cost(model, bt(kLine + 14, kLine), kLine + 14, 1, state), 2u);
    CHECK_EQ(flash_cost(model, bt(kLine + 12, kLine), kLine + 12, 1, state), 1u);

    CostModel cached = cached_model();
    state.r[5] = kLine + 0x42;
    cached.state.fetch_line = (kLine + 28) >> cache::kLineShift;
    cached.state.seq = 1;
    CHECK_EQ(cost_of(cached, jmp(5), kLine + 28, state), 2u);
}

// A loop folds in the flash up to 32 bytes back.
TEST(loop_in_the_flash) {
    CostModel model;
    CpuState state;
    state.c = 1;
    const auto bt_back = [&](uint32_t bytes) {
        const uint32_t pc = kLine + 30;
        return flash_cost(model, bt(pc, pc - bytes), pc, CostModel::kSeqCap, state);
    };
    CHECK_EQ(bt_back(18), 1u);  // the bt is in its word's second half
    CHECK_EQ(bt_back(32), 2u);  // and the target at a 2-byte address
    CHECK(bt_back(34) > 2);
    CHECK_EQ(bt_back(50) + 2, bt_back(42));  // into the first half of the line before, and into its second
}

// What folds, and what it costs then, from code in the RAM.
TEST(loop_in_the_ram) {
    CostModel model;
    CpuState state;
    state.c = 1;
    const auto back = [&](uint16_t word, uint32_t pc, uint32_t seq) {
        model.state.seq = seq;
        return cost_of(model, word, pc, state);
    };
    const auto bt_back = [&](uint32_t at, uint32_t bytes, uint32_t seq) {
        return back(bt(at, at - bytes), kRamPc + at, seq);
    };
    constexpr uint32_t kAt = 0x10;
    CHECK_EQ(bt_back(kAt, 4, 3), 0u);
    CHECK_EQ(bt_back(kAt, 6, 3), 1u);
    CHECK_EQ(bt_back(kAt + 2, 8, 4), 2u);
    CHECK_EQ(bt_back(kAt + 2, 6, 3), 1u);
    CHECK_EQ(bt_back(kAt, 4, 1), 6u);  // not folded: two more than from the flash

    const auto br_back = [&](uint32_t at, uint32_t bytes, uint32_t seq) {
        return back(br(at, at - bytes), kRamPc + at, seq);
    };
    CHECK_EQ(br_back(kAt, 6, 3), 1u);
    CHECK_EQ(br_back(kAt, 6, 4), 1u);
    CHECK_EQ(br_back(kAt + 2, 6, 4), 2u);
    CHECK_EQ(br_back(kAt + 2, 6, 3), 3u);
    CHECK_EQ(br_back(kAt, 6, 2), 5u);        // too few before it
    CHECK_EQ(br_back(kAt + 2, 18, 5), 3u);   // a branch taken inside the loop: not folded
}

// A folded loop over two flash lines keeps both in the fetch's queue, unless it accesses data and more than its branch
// is in the second.
TEST(loop_over_two_lines) {
    Bench b;
    b.put(0x5012, {kAlu, kAlu, kLoad, kAlu, kAlu, kAlu, kAlu, kAlu, kAlu});
    b.put(0x6012, {kAlu, kAlu, kAlu, kAlu, kAlu, kAlu, kAlu, kAlu, kAlu});
    b.put(0x700E, {kAlu, kAlu, kLoad, kAlu, kAlu, kAlu, kAlu, kAlu, kAlu});
    b.start({}, psr::kS);
    const CostModel& model = b.machine.cost;
    const auto line_after = [&](uint32_t pc, uint32_t target) {
        return model.loop_line_after(CacheMode{}, Op::Br, pc, target, CostModel::kSeqCap);
    };
    CHECK_EQ(line_after(0x5024, 0x5012), 0u);
    CHECK_EQ(line_after(0x6024, 0x6012), model.flash_line_of(0x6012) + 1);
    CHECK_EQ(line_after(0x7020, 0x700E), model.flash_line_of(0x700E) + 1);
}

// ---------------------------------------------------------------------- the flash's line buffer

TEST(one_line_buffer) {
    CostModel model;
    CpuState state;
    CHECK_EQ(cost_of(model, kAlu, 0x4'0000, state), 4u);
    CHECK_EQ(cost_of(model, kAlu, 0x4'0002, state), 1u);
    CHECK_EQ(cost_of(model, lrw(3, 0x4'0004, 0x4'0004), 0x4'0004, state), 3u);  // from the code's own line
    model.state.seq = 0;
    CHECK_EQ(cost_of(model, lrw(3, 0x4'0006, 0x4'0048), 0x4'0006, state), 6u);
    CHECK_EQ(cost_of(model, kAlu, 0x4'0008, state), 4u);  // the code's line again
    state.r[4] = 0x9'0000;
    CHECK_EQ(cost_of(model, kLoad, 0x4'000A, state), 6u);
    CHECK_EQ(cost_of(model, kAlu, 0x4'000C, state), 4u);

    CostModel data;
    CHECK_EQ(load_cost(data, 0x5'0000), 6u);
    CHECK_EQ(load_cost(data, 0x5'001C), 3u);
    CHECK_EQ(load_cost(data, 0x9'0000), 6u);
    CHECK_EQ(load_cost(data, 0x5'0000), 6u);
}

// Code that reads the flash loses its line, unless the fetch's queue has the rest.
TEST(flash_read_by_code_in_the_flash) {
    CostModel model;
    CpuState state;
    state.r[4] = kOtherLine;
    const auto cost = [&](uint16_t word, uint32_t offset) { return cost_of(model, word, kLine + offset, state); };
    model.state.buffer_lines[0] = model.flash_line_of(kLine);
    model.state.seq = 1;
    CHECK_EQ(cost(kLoad, 0), 6u);
    CHECK_EQ(cost(kLoad, 2), 5u);  // in a run
    CHECK_EQ(cost(kAlu, 4), 4u);   // the code's line again
    CHECK_EQ(cost(kAlu, 20), 1u);
    CHECK_EQ(cost(kLoad, 22), 6u);  // at the queue's window
    CHECK_EQ(cost(kAlu, 24), 1u);
    CHECK_EQ(cost(kAlu, 26), 1u);
    CHECK_EQ(cost(kAlu, 28), 1u);
    CHECK_EQ(cost(kLoad, 30), 9u);  // the next line's read is lost
    CHECK_EQ(cost(kAlu, 32), 4u);

    // An lrw's window is one instruction later
    const auto lrw_cost = [&](uint32_t offset) { return cost(lrw(3, kLine + offset, kLine + 0x158), offset); };
    model.state.buffer_lines[0] = model.flash_line_of(kLine + 0x40);
    CHECK_EQ(lrw_cost(0x56), 6u);
    CHECK_EQ(cost(kAlu, 0x58), 4u);
    model.state.seq = 0;
    CHECK_EQ(lrw_cost(0x58), 6u);
    CHECK_EQ(cost(kAlu, 0x5A), 1u);
}

// A change of flow right after such a read does not wait for the code's line.
TEST(change_of_flow_after_a_flash_read) {
    CostModel model;
    CpuState state;
    state.r[4] = kOtherLine;
    state.r[15] = kLine + 0x10;
    // What the read saves it, against a fetch that finds another line in the buffer
    const auto saving = [&](uint16_t word, uint32_t pc) {
        model.state.buffer_lines[0] = model.flash_line_of(kOtherLine);
        model.state.flash_read_next = 0;
        model.state.seq = 1;
        const uint32_t without = cost_of(model, word, pc, state);
        flash_cost(model, kLoad, pc - 2, 1, state);
        return int(without) - int(cost_of(model, word, pc, state));
    };
    CHECK_EQ(saving(jmp(15), kLine + 6), 3);
    CHECK_EQ(saving(jmp(15), kLine + 8), 3);
    const uint16_t forward = bt(kLine + 6, kLine + 10);
    state.c = 1;
    CHECK_EQ(saving(forward, kLine + 6), 3);
    state.c = 0;  // not taken
    CHECK_EQ(saving(forward, kLine + 6), 0);
    state.r[15] = kLine + 0x20;  // from the line's last word into the next line
    CHECK_EQ(saving(jmp(15), kLine + 30), 0);

    // A read at the queue's window, and a loop back within the line
    flash_cost(model, kLoad, kLine + 22, 1, state);
    CHECK_EQ(cost_of(model, kAlu, kLine + 24, state), 1u);
    model.code_loops_back = [](const void*, uint32_t, uint32_t) { return true; };
    flash_cost(model, kLoad, kLine + 22, 1, state);
    CHECK_EQ(cost_of(model, kAlu, kLine + 24, state), 4u);
}

// An address that the instruction before it in the word has just worked out.
TEST(address_interlock) {
    CostModel model;
    CpuState state;
    state.r[4] = kData + 0x4400;
    const auto cost = [&](uint16_t word, uint32_t offset, uint32_t seq) {
        model.state.buffer_lines[0] = model.flash_line_of(kLine);
        model.state.seq = seq;
        return cost_of(model, word, kLine + offset, state);
    };
    model.code_alu_dest = &alu_at<kLine + 12, 4>;
    CHECK_EQ(cost(kLoad, 14, 1), 5u);
    CHECK_EQ(cost(kLoad, 14, 0), 3u);  // a branch's target: the one before has not run
    CHECK_EQ(cost(kStore, 14, 1), 3u);
    model.code_alu_dest = &alu_at<kLine + 14, 4>;
    CHECK_EQ(cost(kLoad, 16, 1), 3u);  // in another word
    model.code_alu_dest = &alu_at<kLine + 28, 4>;
    CHECK_EQ(cost(kLoad, 30, 1), 3u);  // the next instruction is in another line
    model.code_alu_dest = &alu_at<kLine + 12, 5>;
    CHECK_EQ(cost(kLoad, 14, 1), 3u);  // another register
}

// Two reads of one flash line, two instructions apart.
TEST(read_after_read) {
    CostModel model;
    CpuState state;
    const auto second = [&](CostModel::CodeReadNeighbours code, uint32_t address) {
        model.code_read_neighbours = code;
        state.r[4] = kOtherLine;
        flash_cost(model, kLoad, kLine + 2, 5, state);
        cost_of(model, kAlu, kLine + 4, state);
        state.r[4] = address;
        return cost_of(model, kLoad, kLine + 6, state);
    };
    constexpr uint32_t kTriple = CostModel::kBothLrw | CostModel::kAccessBetween;
    constexpr uint32_t kChain = kTriple | CostModel::kAccessBefore | CostModel::kChained;
    CHECK_EQ(second(nullptr, kOtherLine), 6u);
    CHECK_EQ(second(&neighbours<kTriple>, kOtherLine), 1u);
    CHECK_EQ(second(&neighbours<kChain>, kOtherLine), 3u);
    CHECK_EQ(second(&neighbours<CostModel::kBothLrw>, kOtherLine), 6u);
    CHECK_EQ(second(&neighbours<kTriple>, kOtherLine + 0x100), 6u);  // of different lines
}

// ---------------------------------------------------------------------- the bound

TEST(no_instruction_costs_more_than_its_bound) {
    std::mt19937 random(7);
    CostConfig config;
    config.periph_ws = 2;
    CostModel model(config);
    constexpr uint32_t kPcs[] = {0x4'0000, 0x7'FFFE, 0x8'0000, 0x40'0000};
    for (int i = 0; i < 200'000; ++i) {
        const uint32_t pc = kPcs[random() % std::size(kPcs)];
        const Insn insn = decode(uint16_t(random()), pc);
        CpuState state;
        state.c = random() & 1;
        for (uint32_t& value : state.r) {
            value = uint32_t(random());
        }
        CHECK(model.insn(state, insn, pc) <= model.bound(insn, pc));
    }
}

// The bound of a branch that is known to fall through leaves out what only a taken one pays.
TEST(bound_of_a_branch_that_falls_through) {
    std::mt19937 random(11);
    constexpr uint32_t kPcs[] = {0x4'0000, 0x4'0006, 0x4'000E, 0x7'FFFE, 0x8'0000, 0x40'0000, 0x40'0106};
    bool taken_costs_more = false;
    for (const bool cached : {false, true}) {
        for (int i = 0; i < 20'000; ++i) {
            const uint32_t pc = kPcs[random() % std::size(kPcs)];
            const bool on_true = random() & 1;
            const Insn insn = decode(uint16_t((on_true ? 0xE000u : 0xE800u) | (random() & 0x7FF)), pc);
            const uint32_t held = random() % 8;
            const auto cost = [&](bool taken) {
                CostModel model;
                if (cached) {
                    model.write_control(kCacheOn);
                }
                model.state.flow_held = held;
                CpuState state;
                state.c = on_true == taken ? 1 : 0;
                return std::pair{model.insn(state, insn, pc), model.bound(insn, pc, true, true)};
            };
            const auto [falls_through, bound] = cost(false);
            CHECK(falls_through <= bound);
            taken_costs_more = taken_costs_more || cost(true).first > bound;
        }
    }
    CHECK(taken_costs_more);
}

// With nothing else that would cover the interlock.
TEST(bound_has_the_address_interlock) {
    CostConfig config;
    config.flash_ws = 0;
    config.ram_ws = 0;
    config.periph_ws = 0;
    config.slow_periph_ws = 0;
    config.interlock_store_ws = 1;
    CostModel model(config);
    model.code_alu_dest = &alu_at<kLine + 12, 4>;
    CpuState state;
    state.r[4] = kData + 0x4400;
    for (const uint16_t word : {kLoad, kStore}) {
        const Insn insn = decode(word, kLine + 14);
        const uint32_t cost = flash_cost(model, word, kLine + 14, 1, state);
        CHECK(cost > CostModel::base(insn.op));
        CHECK(cost <= model.bound(insn, kLine + 14));
    }
}

// ---------------------------------------------------------------------- programs

// 21 cycles: movi 1 and its line 3; three times subi and cmpnei, 6; the bt 2 folded, 4 not folded, 1 not taken; br 4.
TEST(cycles_of_a_loop) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(2, 3), subi(2, 1), cmpnei(2, 0), bt(6, 2), br(8, 8)}, psr::kS);
        b.run();
        CHECK_EQ(b.r(2), 0u);
        CHECK_EQ(b.machine.first_spin().at, 21 * b.machine.ticks_per_core_cycle());
        CHECK_EQ(b.machine.cost.state.flash_fetch_off_page, 1u);
        CHECK_EQ(b.machine.cost.state.flash_data_off_page, 0u);
    }
}

// Wherever a run ends, every engine is at the same instruction with the same state: a loop that crosses a flash line,
// with a literal in another, a multiply by its operand, a load and a store, and a branch taken and not.
TEST(engines_agree_at_every_limit) {
    constexpr uint32_t kAt = 0x18;
    constexpr uint32_t kStored = kRam + 4;
    bool stored = false;
    for (uint64_t cycles = 1; cycles <= 80; ++cycles) {
        struct Outcome {
            CpuState cpu;
            CostState cost;
            uint32_t word;
        };
        std::vector<Outcome> outcomes;
        for (const Engine engine : kEngines) {
            Bench b(engine);
            b.put(kCode + kAt, {movi(2, 3), lrw(4, kAt + 2, 0x40), subi(2, 1), mult(5, 2), ld(6, 7, 0), st(5, 7, 4),
                                cmpnei(2, 0), bt(kAt + 14, kAt + 4), br(0, 0)});
            b.put32(kCode + 0x40, 0x1234'5678);
            b.start({}, psr::kS);
            b.machine.cpu.pc = kCode + kAt;
            b.r(5) = 0x00FF'F00F;
            b.r(7) = kRam;
            b.machine.run_until(cycles * b.machine.ticks_per_core_cycle());
            outcomes.push_back({b.machine.cpu, b.machine.cost.state, b.machine.mem.read(kStored, 4)});
        }
        const Outcome& first = outcomes.front();
        for (const Outcome& outcome : outcomes) {
            CHECK_EQ(outcome.cpu.pc, first.cpu.pc);
            CHECK_EQ(outcome.cpu.cycles, first.cpu.cycles);
            CHECK(outcome.cpu.r == first.cpu.r);
            CHECK_EQ(outcome.word, first.word);
            CHECK(outcome.cost == first.cost);
        }
        stored = stored || first.word != 0;
    }
    CHECK(stored);
}
