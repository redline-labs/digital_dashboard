// What the tests of the cost model share: one instruction's cost, in a model on its own.
#pragma once

#include <bit>
#include <cstdint>
#include <initializer_list>

#include "mcore/assembler.h"
#include "mcore/cost.h"
#include "mcore/cpu_state.h"
#include "mcore/decode.h"

namespace sim::mcore::test {

inline constexpr uint32_t kRamPc = 0x40'0100;  // code in the RAM: the flash's line buffer plays no part
inline constexpr uint32_t kData = 0x40'0000;
inline constexpr uint32_t kPeripheral = 0xC0'8000;  // with nothing special about it
inline constexpr uint32_t kCacheOn = 0xFF27;        // every way for both, invalidated first

inline constexpr uint16_t kAlu = encode::addu(2, 3);
inline constexpr uint16_t kLoad = encode::ld(3, 4, 0);
inline constexpr uint16_t kStore = encode::st(3, 4, 0);

// An lrw at pc of the word that it is in, or the one after it.
constexpr uint16_t lrw_here(uint32_t pc) {
    return encode::lrw(3, pc, (pc + 2) & ~3u);
}

inline uint32_t cost_of(CostModel& model, uint16_t word, uint32_t pc, const CpuState& state) {
    return model.insn(state, decode(word, pc), pc);
}

// The code cached, and the line of kRamPc already read, so that an instruction there costs only what it is.
inline CostModel cached_model(uint32_t control = kCacheOn) {
    CostModel model;
    model.write_control(control);
    model.state.fetch_line = kRamPc >> cache::kLineShift;
    return model;
}

// Of a load or store that has nothing before it to pair with, and the store no fill.
inline uint32_t load_cost(CostModel& model, uint32_t address) {
    CpuState state;
    state.r[4] = address;
    model.state.pair = 0;
    return cost_of(model, kLoad, kRamPc, state);
}
inline uint32_t store_cost(CostModel& model, uint32_t address) {
    CpuState state;
    state.r[4] = address;
    model.state.pair = 0;
    model.state.fill_streak = 0;
    return cost_of(model, kStore, kRamPc, state);
}

// The way that holds the line of `address`, or -1.
inline int way_of(const CostModel& model, uint32_t address) {
    const uint32_t ways = model.ways_holding(address);
    return ways == 0 ? -1 : std::countr_zero(ways);
}

}  // namespace sim::mcore::test
