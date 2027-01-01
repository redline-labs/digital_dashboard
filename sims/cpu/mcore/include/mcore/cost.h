// What each instruction costs in cycles, as the MMC2107's core and cache spend them in an SC560002: a base cost by
// operation, the parts that depend on the operands, and what the memory adds by address and by the cache's state. An
// exception's entry has a cost of its own. The figures were measured on a unit at 80 MHz; where one is "chosen",
// nothing has measured it. docs/sims/mcore-timing.md has the measurements. It is a set of integer rules, not a
// pipeline: there is no contention between the fetch and the data of uncached code in RAM, and a wake from wait, doze
// or stop costs nothing.
//
// The cache: 16 KiB, 4 ways of 256 sets of 16-byte lines, over the flash and the RAM but not the peripherals or the
// core's space, written through, a store allocating nothing. CORE_RAM_CONTROL (0xFFF80000) has the enable in bit 0, a
// strobe that invalidates every line in bit 1, the ways that fetches may fill in bits 11:8 and those that data may in
// 15:12; with bit 2 clear, a cached data access takes a cycle more. One round-robin pointer serves the whole cache.
// cache.h has the registers.
//
// The code is cached while the cache is on with a way for instructions. An instruction then pays for its fetch only if
// it is the first from its 16-byte line. Otherwise the code is uncached: a fetch from the flash waits for its line in
// the flash's one 32-byte line buffer, which data reads and the cache's fills share, and taken branches and data
// accesses cost more.
//
// Every engine charges by this model. The JIT takes the fixed part of a block's cost from it when it translates, and
// its code updates CostState itself or calls the model (the jit_ functions) where the cache decides.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <vector>

#include "mcore/cpu_state.h"
#include "mcore/isa.h"

namespace sim::mcore {

// The cache's geometry and its control word.
namespace cache {
constexpr uint32_t kWays = 4;
constexpr uint32_t kSets = 256;
constexpr uint32_t kLineShift = 4;  // 16-byte lines
constexpr uint32_t kLineBytes = 1u << kLineShift;
constexpr uint32_t kSetMask = kSets - 1;
constexpr uint32_t kTagCount = kWays * kSets;       // ARRAY0: the word of set s, way w at s * 4 + w
constexpr uint32_t kWayBytes = kSets * kLineBytes;  // ARRAY1: way w's lines at w * 0x1000 + s * 16
constexpr uint32_t kDataBytes = kWays * kWayBytes;
constexpr uint32_t kTagAddressMask = 0xFFFFFC00;  // a tag word holds address bits 31:10 as they are
constexpr uint32_t kTagValid = 1;
constexpr uint32_t kTagSetShift = 10;  // a tag's bits 11:10 are its set's top two bits
constexpr uint32_t kSetTopShift = 6;   // bits 7:6 of the set
constexpr uint32_t kSetTopMask = 3;

// CORE_RAM_CONTROL
constexpr uint32_t kControlEnable = 0x1;
constexpr uint32_t kControlInvalidate = 0x2;  // write-only: invalidates every line, reads 0
constexpr uint32_t kControlFastData = 0x4;    // clear: a cached data access costs a cycle more
constexpr uint32_t kControlInstructionWaysShift = 8;
constexpr uint32_t kControlDataWaysShift = 12;
constexpr uint32_t kWayMask = 0xF;
constexpr uint32_t kControlFixedOnes = 0x40000000;  // bit 30 reads 1 whatever is written
constexpr uint32_t kControlReset = 0x40000000;

constexpr uint32_t set_of(uint32_t address) {
    return (address >> kLineShift) & kSetMask;
}

constexpr uint32_t tag_index(uint32_t set, uint32_t way) {
    return set * kWays + way;
}

constexpr uint32_t data_offset(uint32_t set, uint32_t way) {
    return way * kWayBytes + set * kLineBytes;
}

// The address of the line that a tag word stands for in its set, or kNoAddress if no address can match it: it is not
// valid, or its bits 11:10 are not the set's top two.
constexpr uint32_t kNoAddress = ~0u;
constexpr uint32_t line_address(uint32_t tag, uint32_t set) {
    if (!(tag & kTagValid) || ((tag >> kTagSetShift) & kSetTopMask) != (set >> kSetTopShift)) {
        return kNoAddress;
    }

    return (tag & kTagAddressMask) | ((set << kLineShift) & ~kTagAddressMask);
}

constexpr uint32_t tag_of(uint32_t address) {
    return (address & kTagAddressMask) | kTagValid;
}
}  // namespace cache

// The model's figures. Cycles ("_ws") are beyond the one-clock memory cycle that the base costs include.
struct CostConfig {
    // A data access to the RAM or the flash with data uncached: 3 in all for a load or store, and for the flash its
    // line too.
    uint32_t ram_ws = 1;
    // A peripheral, 0xC00000..0xFFFFFF, with the code uncached: 5 in all, read or write, whatever the module and width.
    uint32_t periph_ws = 3;
    // With the code cached, a peripheral read: 5 in all, and a cycle of recovery right after a read that paid none
    // (CostState::bus_phase): 5, 6, 5, 6 back to back.
    uint32_t periph_read_cached_ws = 3;
    // An lrw right after a peripheral read that paid no recovery pays it, cached. A load or store of the RAM there does
    // not.
    uint32_t lrw_after_periph_read_ws = 1;
    // The first cached peripheral read after an lrw, up to periph_after_lrw_within instructions on (0: at any
    // distance), in sequence (CostState::lrw_read). Measured to be nothing: the cycle is the lrw's, above.
    uint32_t periph_after_lrw_ws = 0;
    uint32_t periph_after_lrw_within = 3;
    // More for a read of a FlexCAN message buffer, at any width, and for any access to the QSPI's RAMs, cached or not.
    // A write to a buffer, and FlexCAN's registers below the buffers, cost what any peripheral does.
    uint32_t slow_periph_ws = 1;
    std::array<uint32_t, 2> flexcan_bases = {0xDD0000, 0xFA0000};
    uint32_t flexcan_bytes = 0x1000;
    uint32_t flexcan_buffers = 0x80;  // where a module's message buffers start
    uint32_t qspi_ram_lo = 0xDB0400;  // the transmit, receive and command RAMs
    uint32_t qspi_ram_hi = 0xDB0500;
    // A peripheral write with the code cached: 3 in all.
    uint32_t periph_write_cached_ws = 1;
    // The core's space, 0xFFF00000 on (the MPU and the cache's registers): 2 in all, never cached. Measured for reads,
    // chosen for writes.
    uint32_t core_ws = 0;
    // More for a read of the cache's registers with the code uncached; cached, only right after a read that did not pay
    // it, as a peripheral read's recovery: 2, 3, 2, 3. Measured on CORE_RAM_CONTROL, chosen for the arrays.
    uint32_t core_cache_lo = 0xFFF80000;
    uint32_t core_cache_read_ws = 1;
    // With the MPU on and the code cached, a peripheral access alone: a read costs nothing more, a write 3, the write
    // of a read-modify-write too. In a run (within periph_write_after_read_within instructions of another, but for a
    // write after a read), reads and writes alike wait mpu_periph_run_ws, and mpu_periph_phase_ws more after one that
    // did not: 4, 5, 4, 5. Uncached code, the RAM, the flash and the core's space pay nothing for the MPU.
    uint32_t mpu_periph_read_ws = 0;
    uint32_t mpu_periph_write_ws = 3;
    uint32_t mpu_periph_run_ws = 2;
    uint32_t mpu_periph_phase_ws = 1;
    // A cached peripheral write this soon after a peripheral read, with no data access between, costs less: the store
    // of a register's read-modify-write.
    uint32_t periph_write_after_read_saving = 1;
    uint32_t periph_write_after_read_within = 2;
    // A taken change of flow with the code uncached, whatever the instruction.
    uint32_t branch_ws = 2;
    // A taken bt, bf, br, bsr, jmp or jsr, uncached, right after an instruction that ran in sequence: one more to a
    // target whose address has bit 1 set, one less from such an address. The targets of jmpi, jsri, rte and rfi are not
    // looked at. Only while the history is kept (uncached_fold).
    uint32_t odd_target_ws = 1;
    uint32_t odd_source_saving = 1;
    // A taken bt or bf from uncached code in the RAM, more than a br. From the flash they cost the same.
    uint32_t cond_branch_ram_ws = 2;
    // A bt or bf that is not taken in the last slot of the first half of its flash line, uncached: the next line's read
    // starts there. (A taken one in the line's last word: CostModel::branch_ws.)
    uint32_t half_line_not_taken_ws = 1;
    // What a folded loop's branch costs uncached (CostModel::folded_cycles): a bt or bf one to a 2-byte target and one
    // in the second half of its word; a br one, and one in its word's second half, or two there with fewer than four
    // instructions before it.
    uint32_t folded_odd_target_ws = 1;
    uint32_t folded_second_half_ws = 1;
    uint32_t folded_br_ws = 1;
    // An uncached loop in the flash whose branch is not folded and goes back from one flash line into the first half of
    // the line before costs this much less, and the second figure less again with the branch in its word's first half.
    // Never less than the branch's base, which in that half leaves the model about a cycle a pass over the unit.
    uint32_t unfolded_back_saving = 2;
    uint32_t unfolded_back_first_half_saving = 2;
    // An ldm, stm, ldq or stq, uncached, in the second half of its word. Measured as half a cycle an instruction in
    // code that alternates the halves; that it is the second which pays is chosen.
    uint32_t register_list_second_half_ws = 1;
    // An uncached load of the RAM by code in the flash, in the second half of its word, through a register that the ALU
    // instruction in the word's first half has just written: the two issue together and the address waits. Not when the
    // next instruction is in another flash line, whose read hides it. A store was measured at about half a cycle; none
    // is chosen.
    uint32_t interlock_load_ws = 2;
    uint32_t interlock_store_ws = 0;
    // What a cached load's miss waits, by the data access before it (CostState::fill_streak): another miss; a hit in
    // another line; a store to another line; a hit or a store in the line that the last miss brought. By how long ago
    // it was (CostState::since_access): 1, 2, 3, or 4 and more instructions, or beyond a taken change of flow. Integers
    // fitted to the unit's averages, to within 1.5 % of the cases that isolate them.
    static constexpr uint32_t kSinceCap = 4;
    static constexpr uint32_t kSinceFlow = 4;  // since_access after a taken change of flow
    static constexpr uint32_t kSinceEntries = 5;
    std::array<uint32_t, kSinceEntries> miss_after_fill_ws = {5, 3, 3, 2, 4};
    std::array<uint32_t, kSinceEntries> miss_after_hit_ws = {5, 4, 3, 3, 3};
    std::array<uint32_t, kSinceEntries> miss_after_store_ws = {6, 3, 3, 3, 3};
    std::array<uint32_t, kSinceEntries> miss_after_filled_ws = {4, 3, 3, 2, 2};
    // 1: a literal of the flash that hits (lrw, jmpi, jsri) is not such an access.
    uint32_t literal_keeps_history = 1;
    // Of the wait that an instruction fill charged for the data accesses after it (fill_busy_ws), what a load that
    // misses in that line still pays. kMissBusyOff: all of it. On the unit, a miss in the first three slots costs 5.5
    // whatever the slot; refunding the wait makes longer code too fast.
    static constexpr uint32_t kMissBusyOff = 0xFFFF;
    uint32_t miss_busy_keep = kMissBusyOff;
    // 1: such a miss, with no taken change of flow since the fill, waits fill_ws after another miss and fill_first_ws
    // otherwise, not what the tables above say.
    uint32_t miss_fresh_plain = 1;
    // A store waits for the rest of a data fill (fill_ws - fill_first_ws) only if it comes fewer instructions after it
    // than this.
    uint32_t store_after_fill_within = 3;
    // Uncached code in the flash that reads the flash takes the line buffer from itself, and the next fetch reads the
    // code's line again. A read from this offset in the line, or from the next instruction's, does not cause that: the
    // fetch's queue holds the rest. An lrw's is literal_queue_window, one instruction later.
    uint32_t load_queue_window = 22;
    // What an lrw saves, uncached, soon after another lrw from the same flash line (CostModel::read_after_read). With
    // one independent data access between them, the triple's figure, or flash_ws if the first ended such a triple too.
    // Right after it, and not in a longer run, the pair's, or flash_ws if there is an lrw three instructions after the
    // second and none two after. An access is independent if no lrw or load just before it wrote its base.
    uint32_t read_after_read_triple_ws = 5;
    uint32_t read_after_read_pair_ws = 2;
    uint32_t literal_queue_window = 24;
    // The flash's line buffer: flash_line bytes, and flash_ws for an access to another line while it reads that.
    // Measured to be one buffer for the whole flash; flash_bank_bit is the address bit that would choose between two.
    uint32_t flash_ws = 3;
    uint32_t flash_line = 32;
    uint32_t flash_bank_bit = 31;
    uint32_t flash_end = 0x100000;  // the flash is from 0 to here
    // The RAM that the cache holds lines of, as well as the flash's.
    uint32_t ram_lo = 0x400000;
    uint32_t ram_hi = 0x410000;
    // The peripherals.
    uint32_t periph_lo = 0xC00000;
    uint32_t periph_hi = 0x1000000;
    // The core's space, from here to the top.
    uint32_t core_lo = 0xFFF00000;
    // A load's miss right after another: the bus is still bringing the rest of that line. The miss tables above have
    // the figure for each distance; this and the next set a store's wait after a fill, and a load's under
    // miss_fresh_plain.
    uint32_t fill_ws = 4;
    // A miss with no fill right before it: the line streams in behind the load.
    uint32_t fill_first_ws = 2;
    // An instruction's miss when the one before ran in sequence and accessed no data: the line streams in with the
    // fetch, a cycle for 8 instructions, the flash's line buffer included.
    uint32_t fetch_fill_ws = 1;
    // The same after a data access in the second half of the line before: this, the flash's line buffer, and a cycle
    // for each slot that the access was before the last (CostState::prev_mem).
    uint32_t fetch_fill_after_data_ws = 2;
    // The same for the target of a taken change of flow, which waits for its own word.
    uint32_t fetch_fill_target_ws = 4;
    // An instruction fill keeps the bus for this many instructions, the one that missed included; the second figure is
    // for a jump's target. A data access n instructions after the first waits the figure less n. Charged with the fill,
    // for the line's instructions up to its first change of flow (CostModel::code_scan). The next line's fill in
    // sequence waits that much less after a data access: the two overlap.
    uint32_t fill_busy_ws = 3;
    uint32_t fill_busy_target_ws = 4;
    // The target of a taken change of flow waits for the bus too (CostModel::flow_wait). The fill of the line it leaves
    // holds the bus for fill_flow_ws after a jump's target, or what the line before left of its prefetch, else
    // fill_flow_seq_ws, for a line entered in sequence. Once the run reaches byte prefetch_from of the line, the fetch
    // asks for the next one, if no way holds it: for prefetch_ws, and flash_ws more if that is in another flash line
    // than the code and the target. It starts k - 1 instructions after the line's first, k being those before
    // prefetch_from, or when the line's own fill ends, whichever is later. The wait is what is left of that after the n
    // instructions before the change of flow and the fill's own busy wait. A branch to the next line does not wait for
    // it, and a target that the cache holds in another line waits only for a prefetch. Code in the flash only: code in
    // the RAM showed no such wait.
    uint32_t fill_flow_ws = 3;
    uint32_t fill_flow_seq_ws = 3;
    // The least such wait for a target in the branch's own line, when that line was entered in sequence and the branch
    // is before byte prefetch_from: about 2 on the unit, however many instructions come before it.
    uint32_t fill_flow_seq_min_ws = 2;
    // How many slots before a load's an lrw counts as its line's late data access (CostModel::prev_mem_after), 0 or 1:
    // its read leaves the bus a cycle earlier.
    uint32_t lrw_late_slot_shift = 1;
    // An lrw that misses, its literal in another flash line than the code, when the next instruction uses the register:
    // the word comes later than the miss's wait says.
    uint32_t literal_use_ws = 2;
    // The prefetch of the next line (fill_flow_ws).
    uint32_t prefetch_from = 10;
    uint32_t prefetch_ws = 6;
    // Whether the line that the fetch prefetches goes into the cache: 0 no, 1 from every line, 2 from a line that the
    // fetch itself filled, which is what the unit does. Reading a line's last word (the run reaches byte prefetch_from
    // in sequence, or an instruction at a later byte) places the next line when the fetch moves to another, whether or
    // not the run goes there, and moves the round robin. The first fetch from it still pays a fill, so the rule changes
    // what later fills evict, not that line's own cost.
    uint32_t prefetch_places = 2;
    static constexpr uint32_t kPrefetchFromFills = 2;
    uint32_t prefetch_data_drops = 1;  // 1: a data access after that read cancels the prefetch
    // Loops fold with the code uncached too, and the history that it needs is kept.
    bool uncached_fold = true;
    // An exception, from its recognition to the handler's first instruction; the read of the vector comes on top. An
    // interrupt adds the controller's clock. The last two were measured on round trips: a trap 8.9 cached and 10.9
    // uncached, an interrupt 8.0 and 12.8.
    uint32_t entry = 5;
    uint32_t intc_sync = 1;
    uint32_t cached_exception_ws = 1;
    uint32_t uncached_interrupt_ws = 2;
    // What an entry saves when the handler's first instruction is a jmp or jsr, whose fetch overlaps it. Measured on
    // traps: 1.2 to 1.5 cached, 2 uncached.
    uint32_t entry_jump_cached_saving = 1;
    uint32_t entry_jump_uncached_saving = 2;
    // 1: an rte or rfi whose handler had no taken change of flow goes on with the instructions in sequence that the
    // entry interrupted, the handler's counted among them, so that an interrupted loop still folds. Not for uncached
    // code in the flash, whose lines the fetch's queue has lost by then.
    uint32_t return_resumes_sequence = 1;
    // An mtcr to one of these registers, cached or not, whatever the value: the PSR and the FPSR. The EPC and SS0 were
    // measured to cost nothing more, and the rest are taken to be like them.
    uint32_t mtcr_ws = 1;
    uint32_t mtcr_slow_registers = 0x9;  // a bit for each: cr0, cr3
    // With the code cached, the second cycle of a mult in the last slot of a 16-byte line overlaps the next line's
    // fill, if that line starts another flash line: 30. 14 would be both of a flash line's halves, 0 none. The unit
    // shows one fill in two; that it is the second is chosen.
    uint32_t mult_fill_overlap_from = 30;

    bool operator==(const CostConfig&) const = default;
};

// The model for a program with no memory map: every address is RAM that answers in one clock, and there is no cache.
constexpr CostConfig one_clock_memory() {
    CostConfig config;
    config.ram_ws = 0;
    config.periph_ws = 0;
    config.branch_ws = 0;
    config.odd_target_ws = 0;
    config.odd_source_saving = 0;
    config.cond_branch_ram_ws = 0;
    config.half_line_not_taken_ws = 0;
    config.folded_odd_target_ws = 0;
    config.folded_second_half_ws = 0;
    config.folded_br_ws = 0;
    config.unfolded_back_saving = 0;
    config.unfolded_back_first_half_saving = 0;
    config.register_list_second_half_ws = 0;
    config.read_after_read_triple_ws = 0;
    config.read_after_read_pair_ws = 0;
    config.interlock_load_ws = 0;
    config.interlock_store_ws = 0;
    config.slow_periph_ws = 0;
    config.fill_busy_ws = 0;
    config.fill_busy_target_ws = 0;
    config.fill_flow_ws = 0;
    config.fill_flow_seq_min_ws = 0;
    config.literal_use_ws = 0;
    config.fill_flow_seq_ws = 0;
    config.prefetch_ws = 0;
    config.prefetch_places = 0;
    config.uncached_fold = false;
    config.uncached_interrupt_ws = 0;
    config.core_cache_read_ws = 0;
    config.mpu_periph_read_ws = 0;
    config.mpu_periph_write_ws = 0;
    config.mpu_periph_run_ws = 0;
    config.mpu_periph_phase_ws = 0;
    config.lrw_after_periph_read_ws = 0;
    config.return_resumes_sequence = 0;
    config.mtcr_ws = 0;
    config.entry_jump_cached_saving = 0;
    config.mult_fill_overlap_from = 0;
    config.entry_jump_uncached_saving = 0;
    config.flash_end = 0;
    config.ram_lo = 0;
    config.ram_hi = 0;
    config.periph_lo = 0;
    config.periph_hi = 0;
    config.core_lo = ~0u;
    return config;
}

// Line buffers, by address bit CostConfig::flash_bank_bit.
constexpr uint32_t kPageBufferCount = 2;

// What the model remembers from one instruction to the next, and what it counts. Plain data, because the JIT's code
// reads and writes it in place. The order is for that code: a taken change of flow resets neighbours with one store
// (fetch_line with busy_fresh, seq to prev_mem, flow_held with lrw_read).
struct CostState {
    static constexpr uint32_t kNoLine = ~0u;  // a buffer that holds no line, as after the flash's reset

    std::array<uint32_t, kPageBufferCount> buffer_lines = {kNoLine, kNoLine};

    // CORE_RAM_CONTROL as written, without the strobe; the ways that data may use, 0 while it is uncached; and the
    // 16-byte line that the fetch has read.
    uint32_t control = cache::kControlReset;
    uint32_t data_ways = 0;
    uint32_t fetch_line = kNoLine;
    // No change of flow has been taken since the fill of busy_line.
    uint32_t busy_fresh = 0;
    // The instructions run in sequence before the next one, to CostModel::kSeqCap; and, cached, whether the last was a
    // load or store that the next can pair with. Both 0 after a change of the mode and at an exception's entry.
    uint32_t seq = 0;
    uint32_t pair = 0;
    uint32_t bus_phase = 0;  // the last instruction was a peripheral read that paid no recovery
    uint32_t prev_mem = 0;   // the wait that a data access left for the next line's fill
    // The way at which the next fill starts to look. One pointer for the whole cache: every fill, of data or
    // instructions, in any set, moves it, and nothing else does, neither a hit, a store, the invalidate nor a write of
    // the arrays.
    uint32_t victim = 0;
    // The line (address >> 4) that the last data fill brought, until a device that reads through it takes it
    // (take_fill).
    uint32_t filled_line = kNoLine;
    // What the last data access was, literals that hit aside (CostConfig::literal_keeps_history): a fill, a store, or
    // 0, a load that hit.
    static constexpr uint32_t kStreakFill = 1;
    static constexpr uint32_t kStreakStore = 2;
    static constexpr uint32_t kStreakFilled = 3;  // a hit or a store in data_line
    // Added to it with the code cached: the last data access was a peripheral read.
    static constexpr uint32_t kStreakPeriphRead = 8;
    // Added with the MPU on: it was an access to a peripheral, and one in a run that did not pay mpu_periph_phase_ws.
    static constexpr uint32_t kStreakPeriphFree = 16;
    static constexpr uint32_t kStreakPeriphAccess = 32;
    static constexpr uint32_t kStreakPeriph = kStreakPeriphRead | kStreakPeriphFree | kStreakPeriphAccess;
    uint32_t fill_streak = 0;
    // The line (address >> 4) that the last data fill brought.
    uint32_t data_line = kNoLine;
    // The instructions since the last data access less one, to kSinceCap - 1, or CostConfig::kSinceFlow.
    uint32_t since_access = 0;
    // Uncached: the first flash line, plus 1, of a folded loop over two, whose fetches then cost nothing; 0 for none.
    // And the cycles of mult and divide in the second half of flash line overlap_line, during which the flash already
    // reads the next: that read costs as much less.
    uint32_t loop_line = 0;
    uint32_t overlap = 0;
    uint32_t overlap_line = kNoLine;
    // Uncached: the address after the last load or lrw of the flash by code in the flash; bit 0 is set if the next
    // fetch must read the code's line again.
    uint32_t flash_read_next = 0;
    // The flash line that it read.
    uint32_t flash_read_line = 0;
    // Cached: the wait that the fill of busy_line (address >> 4) charged for the data accesses after it.
    uint32_t busy_paid = 0;
    uint32_t busy_line = kNoLine;
    // Cached: the line that the run went on into from the last fill, with no change of flow, and for how many cycles
    // after its first instruction the bus is still bringing it.
    uint32_t flow_line = kNoLine;
    uint32_t flow_rest = 0;
    // The wait of the first change of flow after the last fill: in flow_held if the change of flow pays it when taken,
    // which covers targets that the cache holds, or in flow_pending if the target's fill does.
    uint32_t flow_pending = 0;
    uint32_t flow_held = 0;
    // Cached: the address, with bit 0 set, of an lrw since the last peripheral read and taken change of flow.
    uint32_t lrw_read = 0;
    // Cached: the line whose last word the fetch has read, and the next line, to be placed when the fetch moves on
    // (CostConfig::prefetch_places).
    uint32_t prefetch_line = kNoLine;
    uint32_t prefetch_pending = kNoLine;
    // The instructions in sequence at the last exception's entry, and its handler's first instruction
    // (CostConfig::return_resumes_sequence).
    uint32_t seq_at_entry = 0;
    uint32_t entry_handler = kNoLine;

    // The counts. A miss is counted once, as a fetch's or a data access's.
    uint64_t entries = 0;
    uint64_t flash_fetch_off_page = 0;
    uint64_t flash_data_off_page = 0;
    uint64_t cache_fetch_misses = 0;
    uint64_t cache_data_misses = 0;

    // For each tag word, whether the prefetch placed its line and no fetch has read it yet.
    std::array<uint8_t, cache::kTagCount> prefetched{};

    // The cache's arrays: the tag words, the bytes, and whether a line's bytes were written through ARRAY1 since its
    // fill. Only then does a hit read them; otherwise they equal the memory, which every store reaches.
    std::array<uint32_t, cache::kTagCount> tags{};
    std::array<uint8_t, cache::kDataBytes> data{};
    std::array<uint8_t, cache::kTagCount> planted{};

    uint64_t flash_off_page() const {
        return flash_fetch_off_page + flash_data_off_page;
    }

    bool operator==(const CostState&) const = default;
};

// A CostState without its arrays. Code that stores nothing changes them only in ways that the counts show, so that two
// states of it with equal histories are equal.
struct CostHistory {
    std::array<uint32_t, kPageBufferCount> buffer_lines{};
    uint32_t control = 0;
    uint32_t data_ways = 0;
    uint32_t fetch_line = 0;
    uint32_t victim = 0;
    uint32_t filled_line = 0;
    uint32_t seq = 0;
    uint32_t pair = 0;
    uint32_t bus_phase = 0;
    uint32_t prev_mem = 0;
    uint32_t fill_streak = 0;
    uint32_t data_line = 0;
    uint32_t since_access = 0;
    uint32_t loop_line = 0;
    uint32_t overlap = 0;
    uint32_t overlap_line = 0;
    uint32_t flash_read_next = 0;
    uint32_t flash_read_line = 0;
    uint32_t lrw_read = 0;
    uint32_t prefetch_line = 0;
    uint32_t prefetch_pending = 0;
    uint32_t seq_at_entry = 0;
    uint32_t entry_handler = 0;
    uint32_t busy_paid = 0;
    uint32_t busy_line = 0;
    uint32_t busy_fresh = 0;
    uint32_t flow_line = 0;
    uint32_t flow_rest = 0;
    uint32_t flow_pending = 0;
    uint32_t flow_held = 0;
    uint64_t entries = 0;
    uint64_t flash_fetch_off_page = 0;
    uint64_t flash_data_off_page = 0;
    uint64_t cache_fetch_misses = 0;
    uint64_t cache_data_misses = 0;

    static CostHistory of(const CostState& state) {
        return CostHistory{state.buffer_lines,
                           state.control,
                           state.data_ways,
                           state.fetch_line,
                           state.victim,
                           state.filled_line,
                           state.seq,
                           state.pair,
                           state.bus_phase,
                           state.prev_mem,
                           state.fill_streak,
                           state.data_line,
                           state.since_access,
                           state.loop_line,
                           state.overlap,
                           state.overlap_line,
                           state.flash_read_next,
                           state.flash_read_line,
                           state.lrw_read,
                           state.prefetch_line,
                           state.prefetch_pending,
                           state.seq_at_entry,
                           state.entry_handler,
                           state.busy_paid,
                           state.busy_line,
                           state.busy_fresh,
                           state.flow_line,
                           state.flow_rest,
                           state.flow_pending,
                           state.flow_held,
                           state.entries,
                           state.flash_fetch_off_page,
                           state.flash_data_off_page,
                           state.cache_fetch_misses,
                           state.cache_data_misses};
    }

    bool operator==(const CostHistory&) const = default;
};
static_assert(sizeof(CostState) == sizeof(CostHistory) + sizeof(CostState::tags) + sizeof(CostState::data) +
                                       sizeof(CostState::planted) + sizeof(CostState::prefetched),
              "a field of CostState that CostHistory leaves out");

// What a block's translation depends on in the cache's state.
struct CacheMode {
    bool enabled = false;
    bool code_cached = false;
    uint8_t instruction_ways = 0;
    uint8_t data_hit_ws = 0;

    bool operator==(const CacheMode&) const = default;
};

// Where an access goes, for its wait.
enum class MemoryClass : uint8_t {
    Flash,
    Peripheral,
    Core,
    Ram,   // and everything else
};

class CostModel {
   public:
    explicit CostModel(const CostConfig& c = {}) : cfg(c) {
        line_shift_ = uint32_t(std::countr_zero(c.flash_line));
        flash_lines_ = c.flash_end >> cache::kLineShift;
        const uint32_t ram_lines = c.ram_hi > c.ram_lo ? (c.ram_hi - c.ram_lo) >> cache::kLineShift : 0;
        // The last byte is for a tag that stands for no line.
        presence_.assign(size_t(flash_lines_) + ram_lines + 1, 0);
        no_line_ = flash_lines_ + ram_lines;
        tag_presence_.fill(no_line_);
    }

    CostConfig cfg;

    // A bt or bf that is taken, more than one that is not.
    static constexpr uint32_t kTakenBranchExtra = 1;

    // The base cost with memory that answers in one clock. insn() adds what depends on the operands.
    static constexpr uint8_t base(Op op);

    static constexpr uint8_t base_of(Op op) {
        switch (op) {
            // Two clocks for a change of flow. A bt or bf that is not taken is one.
            case Op::Br:
            case Op::Bsr:
            case Op::Jmp:
            case Op::Jsr:
                return 2;
            // Chosen, like a jump: not measured.
            case Op::Dispatch:
                return 2;
            // The literal's read and the jump.
            case Op::Jmpi:
            case Op::Jsri:
                return 3;
            // Two with one-clock memory; one less when it pairs (history()).
            case Op::Lrw:
            case Op::Ld:
            case Op::Ldh:
            case Op::Ldb:
            case Op::St:
            case Op::Sth:
            case Op::Stb:
                return 2;
            // N + 1; insn() adds the words.
            case Op::Ldm:
            case Op::Stm:
            case Op::Ldq:
            case Op::Stq:
                return 1;
            // mulsh is one for any operands; mult and the divides depend on theirs (insn()).
            case Op::Mult:
            case Op::Mulsh:
                return 1;
            case Op::Divu:
                return 4;
            case Op::Divs:
                return 5;
            // As a jump.
            case Op::Rte:
            case Op::Rfi:
                return 2;
            // One clock. Not measured for sync, stop, wait, doze, psrset and psrclr. trap and bkpt have the entry on
            // top.
            case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Stop: case Op::Wait:
            case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv: case Op::Dect: case Op::Decf:
            case Op::Inct: case Op::Incf: case Op::Ff1: case Op::Brev: case Op::Xtrb: case Op::Zextb: case Op::Sextb:
            case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt: case Op::Decne:
            case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt: case Op::Subu: case Op::Addc:
            case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt: case Op::Tst: case Op::Cmpne:
            case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr: case Op::Rsub: case Op::Ixw:
            case Op::And: case Op::Xor: case Op::Mtcr: case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh:
            case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei:
            case Op::Bmaski: case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Bseti: case Op::Btsti:
            case Op::Xsr: case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc:
            case Op::Lsri: case Op::Movi: case Op::Loopt: case Op::Bt: case Op::Bf: case Op::Count_:
                return 1;
        }
        return 1;
    }

    // ---------------------------------------------------------------- the cache's state

    // The cache is on with a way for instructions.
    bool code_cached() const {
        return (state.control & cache::kControlEnable) && instruction_ways() != 0;
    }

    uint32_t instruction_ways() const {
        return (state.control >> cache::kControlInstructionWaysShift) & cache::kWayMask;
    }

    // What the last instruction's fetch waited.
    uint32_t fetch_wait_of_last_instruction() const {
        return fetch_last_;
    }

    // A cached data access's extra cycle, with control bit 2 clear.
    uint32_t data_hit_ws() const {
        return (state.control & cache::kControlFastData) ? 0 : 1;
    }

    // An ldm, stm, ldq or stq at pc: CostConfig::register_list_second_half_ws.
    uint32_t register_list_ws(const CacheMode& m, uint32_t pc) const {
        return !m.code_cached && (pc & kHalfwordBit) ? cfg.register_list_second_half_ws : 0;
    }

    CacheMode mode() const {
        CacheMode mode;
        mode.enabled = (state.control & cache::kControlEnable) != 0;
        mode.code_cached = code_cached();
        mode.instruction_ways = mode.code_cached ? uint8_t(instruction_ways()) : 0;
        mode.data_hit_ws = uint8_t(data_hit_ws());
        return mode;
    }

    // CORE_RAM_CONTROL as it reads.
    uint32_t read_control() const {
        return state.control | cache::kControlFixedOnes;
    }

    // Writes CORE_RAM_CONTROL. True if the mode has changed, for which the JIT must translate again.
    [[gnu::noinline]] bool write_control(uint32_t value) {
        const CacheMode before = mode();

        if (value & cache::kControlInvalidate) {
            invalidate_all();
        }

        state.control = (value & ~cache::kControlInvalidate) | cache::kControlFixedOnes;
        state.data_ways = (state.control & cache::kControlEnable)
                              ? (state.control >> cache::kControlDataWaysShift) & cache::kWayMask
                              : 0;

        const bool changed = mode() != before;
        if (changed) {
            state.fetch_line = CostState::kNoLine;
            state.prefetch_line = CostState::kNoLine;
            state.prefetch_pending = CostState::kNoLine;
            state.seq = 0;
            state.pair = 0;
            state.bus_phase = 0;
            state.lrw_read = 0;
            state.prev_mem = 0;
            state.fill_streak = 0;
            state.since_access = CostConfig::kSinceCap - 1;
            state.loop_line = 0;
            state.overlap_line = CostState::kNoLine;
            state.busy_line = CostState::kNoLine;
            state.busy_fresh = 0;
            state.data_line = CostState::kNoLine;
        }

        return changed;
    }

    // Clears every tag's valid bit and keeps its address.
    void invalidate_all() {
        for (uint32_t index = 0; index < cache::kTagCount; index++) {
            set_tag(index, state.tags[index] & ~cache::kTagValid);
        }
        state.prefetch_pending = CostState::kNoLine;  // a prefetch on its way is not placed
    }

    // Writes ARRAY0's word `index`, set * 4 + way, and keeps the presence tables in step with it.
    void set_tag(uint32_t index, uint32_t tag) {
        const uint8_t way_bit = uint8_t(1u << (index % cache::kWays));
        presence_[tag_presence_[index]] &= uint8_t(~way_bit);
        state.tags[index] = tag;
        state.prefetched[index] = 0;
        const uint32_t slot = presence_slot(cache::line_address(tag, index / cache::kWays));
        presence_[slot] |= way_bit;
        tag_presence_[index] = slot;
    }

    // Works the presence tables out again from the tags, after those were written directly.
    void rebuild_presence() {
        std::fill(presence_.begin(), presence_.end(), uint8_t(0));

        for (uint32_t index = 0; index < cache::kTagCount; index++) {
            const uint32_t slot = presence_slot(cache::line_address(state.tags[index], index / cache::kWays));
            presence_[slot] |= uint8_t(1u << (index % cache::kWays));
            tag_presence_[index] = slot;
        }
    }

    // The ways, a bit each, that hold the line of `address`.
    uint32_t ways_holding(uint32_t address) const {
        const uint32_t slot = presence_slot(address);
        return slot != no_line_ ? presence_[slot] : 0;
    }

    // The flash, and the RAM that the cache covers.
    bool cacheable(uint32_t address) const {
        if (address < cfg.flash_end) {
            return true;
        }

        const bool peripheral = address >= cfg.periph_lo && address < cfg.periph_hi;
        return !peripheral && address < cfg.core_lo && address - cfg.ram_lo < cfg.ram_hi - cfg.ram_lo;
    }

    // A byte for each 16-byte line, a bit for each way that holds it: the flash's from address 0, the RAM's from
    // ram_lo. They do not move while the model lives.
    const uint8_t* flash_presence() const {
        return presence_.data();
    }

    const uint8_t* ram_presence() const {
        return presence_.data() + flash_lines_;
    }

    // The way from which a cached read of `address` takes bytes that were written through ARRAY1, or -1.
    int planted_hit(uint32_t address) const {
        const uint32_t ways = state.data_ways & ways_holding(address);
        const uint32_t set = cache::set_of(address);

        for (uint32_t way = 0; way < cache::kWays; way++) {
            if ((ways >> way) & 1 && state.planted[cache::tag_index(set, way)]) {
                return int(way);
            }
        }

        return -1;
    }

    // Whether the data access under way has filled the line of `address`. Once only.
    bool take_fill(uint32_t address) {
        if (state.filled_line != address >> cache::kLineShift) {
            return false;
        }

        state.filled_line = CostState::kNoLine;
        return true;
    }

    // ---------------------------------------------------------------- the costs

    // The cycles of the instruction `d` at pc, from the state before it runs.
    [[gnu::always_inline]] inline uint32_t insn(const CpuState& s, const Insn& d, uint32_t pc) {
        uint32_t cost =
            base(d.op) + (flow_after_read(s, d, pc) ? (fetch_last_ = 0) + flow_after_read_ws(s, d, pc) : fetch(pc));
        const auto& r = s.r;
        bool taken_flow = false;              // the next instruction is not the next word's
        bool memory = false;                  // it accesses data
        uint32_t paired_access = kNoAddress;  // of a load or store that may pair

        switch (d.op) {
            case Op::Bt:
            case Op::Bf:
                if ((d.op == Op::Bt) == (s.c != 0)) {
                    cost += uint32_t(taken_delta(mode(), d.op, pc, d.imm, state.seq));
                    taken_flow = true;
                } else {
                    cost += not_taken_ws(mode(), pc);
                }

                break;
            case Op::Br:
            case Op::Bsr:
                cost += uint32_t(taken_delta(mode(), d.op, pc, d.imm, state.seq));
                taken_flow = true;
                break;
            case Op::Jmp:
            case Op::Jsr:
                cost += jump_ws(pc, r[d.x]);
                taken_flow = true;
                break;
            case Op::Rte:
            case Op::Rfi:
                cost += flow_ws();
                taken_flow = true;
                resume_ = resumes(pc, s.cr[d.op == Op::Rfi ? kFpcRegister : kEpcRegister]);
                break;
            case Op::Lrw:
                cost += lrw_read_ws(pc, d.imm, d.x);
                paired_access = d.imm;
                memory = true;
                break;
            case Op::Jmpi:
            case Op::Jsri:
                cost += literal(d.imm) + flow_ws();
                taken_flow = true;
                memory = true;
                break;
            case Op::Mtcr:
                cost += mtcr_extra(d.imm, r[d.x]);
                break;
            case Op::Ld:
            case Op::Ldh:
            case Op::Ldb:
                // CostConfig::periph_after_lrw_within
                if (state.lrw_read != 0) [[unlikely]] {
                    lrw_read_expire(pc, r[d.y] + d.imm);
                }

                if (uncached_flash_read(pc, r[d.y] + d.imm)) [[unlikely]] {
                    cost += flash_read(pc, r[d.y] + d.imm, cfg.load_queue_window);
                } else {
                    cost += data(r[d.y] + d.imm, false) + interlock_ws(pc, d, r[d.y] + d.imm, false);
                }

                paired_access = r[d.y] + d.imm;
                memory = true;
                break;
            case Op::St:
            case Op::Sth:
            case Op::Stb:
                cost += data(r[d.y] + d.imm, true) + interlock_ws(pc, d, r[d.y] + d.imm, true);
                paired_access = r[d.y] + d.imm;
                memory = true;
                break;
            case Op::Ldm:
            case Op::Stm: {
                memory = true;
                cost += register_list_ws(mode(), pc);
                uint32_t address = r[0];
                const uint32_t words = register_list_words(d.imm);

                // All in the flash and uncached, a common case: without the calls.
                if (state.data_ways == 0 && address < cfg.flash_end && words * 4 <= cfg.flash_end - address) {
                    for (uint32_t i = 0; i < words; i++, address += 4) {
                        cost += 1 + cfg.ram_ws + line_buffer(address, false);
                    }

                    break;
                }

                for (uint32_t i = d.imm; i < kRegisterCount; i++, address += 4) {
                    cost += 1 + data(address, d.op == Op::Stm);
                }

                break;
            }
            case Op::Ldq:
            case Op::Stq: {
                memory = true;
                cost += register_list_ws(mode(), pc);
                uint32_t address = r[d.y];
                for (uint32_t i = 0; i < kQuadWords; i++, address += 4) {
                    cost += 1 + data(address, d.op == Op::Stq);
                }

                break;
            }
            case Op::Mult: {
                const uint32_t extra = multiply_extra(r[d.y]);
                cost += extra;
                if (extra != 0 && overlaps(pc)) [[unlikely]] {
                    earn_overlap(pc, extra);
                }

                break;
            }
            case Op::Divu:
            case Op::Divs: {
                const uint32_t cycles =
                    d.op == Op::Divu ? div_cycles(r[d.x], r[d.y], false, 0) : divs_cycles(r[d.x], r[d.y]);
                cost = fetch_last_ + cycles;
                if (overlaps(pc)) {
                    earn_overlap(pc, cycles - 1);
                }

                break;
            }
            case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Stop: case Op::Wait:
            case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv: case Op::Dect: case Op::Decf:
            case Op::Inct: case Op::Incf: case Op::Ff1: case Op::Brev: case Op::Dispatch: case Op::Xtrb: case Op::Zextb:
            case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt:
            case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt: case Op::Subu:
            case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt: case Op::Tst:
            case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr:
            case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Asr: case Op::Lsl: case Op::Addu:
            case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi:
            case Op::Cmpnei: case Op::Bmaski: case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Bseti:
            case Op::Btsti: case Op::Xsr: case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli:
            case Op::Lsrc: case Op::Lsri: case Op::Movi: case Op::Mulsh: case Op::Loopt: case Op::Count_:
                break;
        }

        if (code_cached()) {
            cost = history(cost, d, pc, taken_flow, memory, paired_access != kNoAddress && cacheable(paired_access));
        } else if (cfg.uncached_fold) {
            uncached_history(d, pc, taken_flow);
        }

        return cost;
    }

    // With the code cached, what the instructions before change. A cached load, store or lrw right after one that did
    // not pair pairs with it and costs one less, so that loads in a run cost 1.5 each. Whether it hits or misses makes
    // no difference; for a miss that is chosen. Uncached, nothing pairs.
    [[gnu::always_inline]] inline uint32_t history(uint32_t cost, const Insn& d, uint32_t pc, bool taken_flow,
                                                   bool memory, bool pairable) {
        // For an lrw it is the other way round: one cycle alone, two as the second of a pair.
        const bool lrw = d.op == Op::Lrw;
        const uint32_t kind = lrw ? kPairLrw : kPairAccess;
        if (pairable && (lrw ? state.pair != kPairLrw : state.pair == kPairAccess)) {
            cost -= kPairSaving;
        }

        state.bus_phase = periph_read_now_ ? 1 : 0;
        periph_read_now_ = false;

        state.pair = (pairable && state.pair != kind) ? kind : 0;
        // A literal's read counts only if it missed.
        state.since_access = (memory && !(lrw && literal_hit_)) ? 0
                             : taken_flow                       ? CostConfig::kSinceFlow
                                                                : since_after(state.since_access, 1);
        literal_hit_ = false;
        // CostConfig::prefetch_data_drops
        if (memory && cfg.prefetch_data_drops != 0) {
            state.prefetch_pending = CostState::kNoLine;
        }
        state.prev_mem =
            taken_flow ? (memory ? 1 : 0)
                       : prev_mem_after(pc, memory, state.prev_mem, d.op == Op::Lrw && cfg.lrw_late_slot_shift != 0);
        state.seq = resume_ ? resumed_seq() : next_seq(d, taken_flow);
        resume_ = false;
        // The target's line is fetched again: a loop within one line brings it back after a data fill has evicted it.
        if (taken_flow) {
            state.fetch_line = CostState::kNoLine;
            state.busy_fresh = 0;
            cost += state.flow_held;
            state.flow_held = 0;
            state.lrw_read = 0;
        }
        return cost;
    }

    // Uncached: the instructions in sequence, and the folded loop over two flash lines, which any other taken change of
    // flow ends.
    void uncached_history(const Insn& d, uint32_t pc, bool taken_flow) {
        if (taken_flow) {
            state.loop_line = loop_line_after(mode(), d.op, pc, d.imm, state.seq);
        }

        state.seq = resume_ ? resumed_seq() : next_seq(d, taken_flow);
        resume_ = false;
    }

    // CostState::prev_mem after the instruction at pc, cached. A data access in slot k of 8, from 4 on, leaves 8 - k:
    // the next line's fill waits a cycle more for each slot that it was before the last. The line's later instructions
    // keep it; an instruction in the first half leaves 0. `literal`: an lrw, which counts a slot earlier.
    static uint32_t prev_mem_after(uint32_t pc, bool memory, uint32_t before, bool literal = false) {
        const uint32_t slot =
            ((pc >> 1) & (cache::kLineBytes / kInstructionBytes - 1)) - ((literal && (pc & 0xE) != 0) ? 1 : 0);
        if (slot < kFillWaitFromSlot) {
            return 0;
        }

        return memory ? cache::kLineBytes / kInstructionBytes - slot : before;
    }

    static constexpr uint32_t kFillWaitFromSlot = 4;

    // Whether a return at pc to `to` resumes the instructions in sequence that its entry left
    // (CostConfig::return_resumes_sequence): `seq` still counts every instruction from the handler's first.
    bool resumes(uint32_t pc, uint32_t to) const {
        return cfg.return_resumes_sequence != 0 && state.entry_handler != CostState::kNoLine &&
               pc - state.entry_handler == state.seq * kInstructionBytes && (code_cached() || to >= cfg.flash_end);
    }

    // CostState::seq after such a return.
    uint32_t resumed_seq() const {
        return std::min(state.seq_at_entry + state.seq + 1, kSeqCap);
    }

    // CostState::seq after any other instruction.
    uint32_t next_seq(const Insn& /*d*/, bool taken_flow) const {
        return taken_flow ? 0 : std::min(state.seq + 1, kSeqCap);
    }

    static constexpr bool changes_flow(Op op) {
        return op == Op::Bt || op == Op::Bf || op == Op::Br || op == Op::Bsr || op == Op::Jmp || op == Op::Jsr ||
               op == Op::Jmpi || op == Op::Jsri || op == Op::Rte || op == Op::Rfi;
    }

    static constexpr bool is_conditional(Op op) {
        return op == Op::Bt || op == Op::Bf;
    }

    // A bt, bf or br back to an earlier instruction, no further than CostState::seq counts. One to itself does not
    // fold, nor does a forward branch.
    static constexpr bool loop_branch(Op op, uint32_t pc, uint32_t target) {
        return (is_conditional(op) || op == Op::Br) && target < pc && (pc - target) / kInstructionBytes <= kSeqCap;
    }

    // Whether a taken loop branch folds: the whole loop from its target has run in sequence, and at least kFoldAfter
    // instructions, or kBrFoldAfter for a cached br. A branch taken inside the loop prevents it.
    bool folds(const CacheMode& mode, Op op, uint32_t pc, uint32_t target, uint32_t seq) const {
        if (!loop_branch(op, pc, target) || !(mode.code_cached || cfg.uncached_fold)) {
            return false;
        }

        // Uncached in the flash, only a loop that the fetch's queue holds: 32 bytes back folds, 34 does not.
        if (!mode.code_cached && pc < cfg.flash_end && pc - target >= kFlashFoldReach) {
            return false;
        }

        const uint32_t after = (op == Op::Br && mode.code_cached) ? kBrFoldAfter : kFoldAfter;
        return seq >= std::max(after, (pc - target) / kInstructionBytes);
    }

    static constexpr uint32_t kFlashFoldReach = 34;

    // What a taken bt, bf, br or bsr costs beyond its base, after `seq` instructions in sequence. Negative for a fold.
    int32_t taken_delta(const CacheMode& mode, Op op, uint32_t pc, uint32_t target, uint32_t seq) const {
        if (folds(mode, op, pc, target, seq)) {
            return int32_t(folded_cycles(mode, op, pc, target, seq)) - int32_t(base(op));
        }

        const bool conditional = is_conditional(op);
        const uint32_t unfolded = (conditional ? kTakenBranchExtra : 0) +
                                  branch_ws(mode, pc, target, conditional, cfg.uncached_fold && seq > 0);
        // Never less than the base.
        return int32_t(unfolded - std::min(unfolded, unfolded_back_saving(mode, op, pc, target, seq)));
    }

    // CostConfig::unfolded_back_saving for this branch, or 0.
    uint32_t unfolded_back_saving(const CacheMode& mode, Op op, uint32_t pc, uint32_t target, uint32_t seq) const {
        if (mode.code_cached || pc >= cfg.flash_end || !loop_branch(op, pc, target) || !cfg.uncached_fold ||
            seq < (pc - target) / kInstructionBytes || flash_line_of(target) + 1 != flash_line_of(pc) ||
            (target & (cfg.flash_line - 1)) >= cfg.flash_line / 2) {
            return 0;
        }

        return cfg.unfolded_back_saving + ((pc & kHalfwordBit) == 0 ? cfg.unfolded_back_first_half_saving : 0);
    }

    uint32_t folded_cycles(const CacheMode& mode, Op op, uint32_t pc, uint32_t target, uint32_t seq) const {
        if (mode.code_cached) {
            return 0;
        }

        const uint32_t second_half = (pc & kHalfwordBit) ? cfg.folded_second_half_ws : 0;
        if (op == Op::Br) {
            return cfg.folded_br_ws + second_half + (seq < kBrFoldAfter ? second_half : 0);
        }

        return second_half + ((target & kHalfwordBit) ? cfg.folded_odd_target_ws : 0);
    }

    // CostState::loop_line after a taken bt, bf or br: the first of the two flash lines that a folded loop spans, plus
    // 1. None if the loop accesses data and has more than its branch in the second line: the access takes the fetch's
    // queue, and every pass reads both lines again, 6 cycles.
    uint32_t loop_line_after(const CacheMode& mode, Op op, uint32_t pc, uint32_t target, uint32_t seq) const {
        if (mode.code_cached || pc >= cfg.flash_end || !folds(mode, op, pc, target, seq)) {
            return 0;
        }

        const uint32_t first = flash_line_of(target);
        if (first == flash_line_of(pc)) {
            return 0;
        }

        const bool only_the_branch = (pc & (cfg.flash_line - 1)) == 0;
        const bool accesses = code_accesses != nullptr && code_accesses(code_context, target, pc);
        return accesses && !only_the_branch ? 0 : first + 1;
    }

    // CostConfig::interlock_load_ws for the load or store `d` at pc.
    uint32_t interlock_ws(uint32_t pc, const Insn& d, uint32_t address, bool store) const {
        // The cheap tests first: every load and store comes here.
        if (state.data_ways != 0 || (pc & kHalfwordBit) == 0 || state.seq == 0 || !interlock_at(mode(), pc) ||
            memory_class(address) != MemoryClass::Ram) [[likely]] {
            return 0;
        }

        if (code_alu_dest == nullptr || code_alu_dest(code_context, pc - kInstructionBytes) != d.y) {
            return 0;
        }

        return store ? cfg.interlock_store_ws : cfg.interlock_load_ws;
    }

    // Whether an access at pc can pay it, as far as its place decides.
    bool interlock_at(const CacheMode& m, uint32_t pc) const {
        return !m.code_cached && cfg.uncached_fold && pc < cfg.flash_end && (pc & kHalfwordBit) != 0 &&
               ((pc + kInstructionBytes) & (cfg.flash_line - 1)) != 0;
    }

    // The register that an ALU instruction writes, or kNoRegister for any other.
    static uint32_t alu_dest(const Insn& d) {
        switch (d.op) {
            case Op::Xtrb:
                return 1;
            case Op::Dect:
            case Op::Decf:
            case Op::Inct:
            case Op::Incf:
            case Op::Ff1:
            case Op::Brev:
            case Op::Zextb:
            case Op::Sextb:
            case Op::Zexth:
            case Op::Sexth:
            case Op::Declt:
            case Op::Decgt:
            case Op::Decne:
            case Op::Clrt:
            case Op::Clrf:
            case Op::Abs:
            case Op::Not:
            case Op::Movt:
            case Op::Mult:
            case Op::Subu:
            case Op::Addc:
            case Op::Subc:
            case Op::Movf:
            case Op::Lsr:
            case Op::Mov:
            case Op::Bgenr:
            case Op::Rsub:
            case Op::Ixw:
            case Op::And:
            case Op::Xor:
            case Op::Asr:
            case Op::Lsl:
            case Op::Addu:
            case Op::Ixh:
            case Op::Or:
            case Op::Andn:
            case Op::Addi:
            case Op::Subi:
            case Op::Rsubi:
            case Op::Bmaski:
            case Op::Andi:
            case Op::Bclri:
            case Op::Bgeni:
            case Op::Bseti:
            case Op::Xsr:
            case Op::Rotli:
            case Op::Asrc:
            case Op::Asri:
            case Op::Lslc:
            case Op::Lsli:
            case Op::Lsrc:
            case Op::Lsri:
            case Op::Movi:
            case Op::Mvc:
            case Op::Mvcv:
                return d.x;
            case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
            case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Ldq: case Op::Stq:
            case Op::Ldm: case Op::Stm: case Op::Jmp: case Op::Jsr: case Op::Dispatch: case Op::Tstnbz: case Op::Cmphs:
            case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset:
            case Op::Mtcr: case Op::Cmplti: case Op::Cmpnei: case Op::Divu: case Op::Divs: case Op::Btsti:
            case Op::Mulsh: case Op::Loopt: case Op::Lrw: case Op::Jmpi: case Op::Jsri: case Op::Bt: case Op::Bf:
            case Op::Br: case Op::Bsr: case Op::Ld: case Op::St: case Op::Ldb: case Op::Stb: case Op::Ldh: case Op::Sth:
            case Op::Count_:
                return kNoRegister;
        }
        return kNoRegister;
    }

    static constexpr uint32_t kNoRegister = ~0u;

    // Whether the extra cycles of a mult or divide at pc overlap the next line's read: uncached, from byte kOverlapFrom
    // of a flash line; cached, a mult in the slot that CostConfig::mult_fill_overlap_from says.
    bool overlaps(uint32_t pc) const {
        if (code_cached()) {
            return cfg.mult_fill_overlap_from != 0 && pc < cfg.flash_end &&
                   (pc & (cache::kLineBytes - 1)) == cache::kLineBytes - kInstructionBytes &&
                   (pc & (cfg.flash_line - 1)) >= cfg.mult_fill_overlap_from;
        }

        return cfg.uncached_fold && pc < cfg.flash_end && (pc & (cfg.flash_line - 1)) >= kOverlapFrom;
    }

    void earn_overlap(uint32_t pc, uint32_t cycles) {
        if (code_cached()) {
            state.overlap = cycles;
            state.overlap_line = pc >> cache::kLineShift;
            return;
        }

        const uint32_t line = flash_line_of(pc);
        const uint32_t before = state.overlap_line == line ? state.overlap : 0;
        state.overlap = std::min(before + cycles, cfg.flash_ws);
        state.overlap_line = line;
    }

    static constexpr uint32_t kOverlapFrom = 8;

    // The instructions in sequence before a branch that folds. A loop of two and its bt does not: 4.1 a pass cached,
    // 6.2 uncached.
    static constexpr uint32_t kFoldAfter = 3;
    static constexpr uint32_t kBrFoldAfter = 4;
    // Where CostState::seq stops: the longest loop that folds.
    static constexpr uint32_t kSeqCap = 255;
    // CostState::since_access `n` instructions on, with no data access among them.
    static constexpr uint32_t since_after(uint32_t since, uint32_t n) {
        return std::max(since, std::min(since + n, CostConfig::kSinceCap - 1));
    }
    // for CostConfig::miss_fresh_plain
    static constexpr uint32_t kSincePlain = 0xFF;
    static constexpr uint32_t kPairSaving = 1;

    // The longest wait of a data fill.
    uint32_t miss_wait_bound() const {
        uint32_t most = cfg.fill_ws;
        for (const auto* table :
             {&cfg.miss_after_fill_ws, &cfg.miss_after_hit_ws, &cfg.miss_after_store_ws, &cfg.miss_after_filled_ws}) {
            most = std::max(most, *std::max_element(table->begin(), table->end()));
        }

        return most;
    }

    // The most that insn() can charge for `d` at pc in the present mode, whatever the operands, the line buffer and the
    // cache hold: the JIT checks a block's deadline against it. `line_entry`: it may be the first that the fetch reads
    // of its line. `falls_through`: a bt or bf known not to be taken.
    uint32_t bound(const Insn& d, uint32_t pc, bool line_entry = true, bool falls_through = false) const {
        const bool not_taken = falls_through && is_conditional(d.op);
        const bool cached = code_cached();
        uint32_t fetch_bound = 0;
        if (cached) {
            // A data access in slot kFillWaitFromSlot.
            const uint32_t fill_wait = cache::kLineBytes / kInstructionBytes - kFillWaitFromSlot - 1;
            // A data access in every slot of the window.
            const uint32_t busy = std::max(cfg.fill_busy_ws * (cfg.fill_busy_ws + 1) / 2,
                                           cfg.fill_busy_target_ws * (cfg.fill_busy_target_ws + 1) / 2);
            // The most of flow_wait().
            const uint32_t flow = std::max({cfg.fill_flow_ws, cfg.fill_flow_seq_ws, kFlowRestCap,
                                            cfg.prefetch_from / kInstructionBytes}) +
                                  cfg.prefetch_ws + cfg.flash_ws;
            fetch_bound = line_entry
                              ? std::max({cfg.fetch_fill_ws, cfg.fetch_fill_after_data_ws + fill_wait + cfg.flash_ws,
                                          cfg.fetch_fill_target_ws}) +
                                    busy
                              : 0;
            // CostState::flow_held
            fetch_bound += changes_flow(d.op) && !not_taken ? flow : 0;
        } else if (pc < cfg.flash_end) {
            fetch_bound = cfg.flash_ws;
        }

        const uint32_t uncached_data = std::max(
            {cfg.ram_ws + cfg.flash_ws, cfg.core_ws + cfg.core_cache_read_ws, cfg.periph_ws + cfg.slow_periph_ws});
        const uint32_t cached_data = std::max(
            {cfg.ram_ws + cfg.flash_ws, miss_wait_bound() + cfg.flash_ws + 1, cfg.core_ws + cfg.core_cache_read_ws,
             cfg.periph_read_cached_ws + 1 + cfg.slow_periph_ws, cfg.periph_write_cached_ws + cfg.slow_periph_ws,
             cfg.periph_read_cached_ws + cfg.mpu_periph_read_ws + cfg.periph_after_lrw_ws + cfg.slow_periph_ws,
             cfg.periph_write_cached_ws + cfg.mpu_periph_write_ws + cfg.slow_periph_ws,
             cfg.mpu_periph_run_ws + cfg.mpu_periph_phase_ws + cfg.slow_periph_ws});
        const uint32_t data_bound =
            (state.control & cache::kControlEnable) ? std::max(cached_data, uncached_data) : uncached_data;
        const uint32_t flow_bound = cached ? 0 : cfg.branch_ws;
        const uint32_t start = base(d.op) + fetch_bound;

        switch (d.op) {
            case Op::Bt:
            case Op::Bf:
                if (not_taken) {
                    return start + (cached ? 0 : cfg.half_line_not_taken_ws);
                }

                return start + (cached ? kTakenBranchExtra : kTakenBranchExtra + uncached_branch_bound());
            case Op::Br:
            case Op::Bsr:
                return start + (cached ? 0 : uncached_branch_bound());
            case Op::Jmp:
            case Op::Jsr:
                return start + (cached ? 0 : uncached_branch_bound());
            case Op::Rte:
            case Op::Rfi:
                return start + flow_bound;
            case Op::Lrw:
                // Uncached, flash_read()'s last word; cached, the recovery of a peripheral read.
                return start + data_bound + (cached ? cfg.lrw_after_periph_read_ws : cfg.flash_ws);
            case Op::Jmpi:
            case Op::Jsri:
                return start + data_bound + flow_bound;
            case Op::Ld:
            case Op::Ldh:
            case Op::Ldb:
                // flash_read()'s last word, or the interlock.
                return start + data_bound + (cached ? 0 : std::max(cfg.flash_ws, cfg.interlock_load_ws));
            case Op::St:
            case Op::Sth:
            case Op::Stb:
                return start + data_bound + (cached ? 0 : cfg.interlock_store_ws);
            case Op::Ldm:
            case Op::Stm:
                return start + (cached ? 0 : cfg.register_list_second_half_ws) +
                       register_list_words(d.imm) * (1 + data_bound);
            case Op::Ldq:
            case Op::Stq:
                return start + (cached ? 0 : cfg.register_list_second_half_ws) + kQuadWords * (1 + data_bound);
            case Op::Mult:
                return start + 1;
            case Op::Divu:
                return fetch_bound + div_cycles(kLongestDividend, 0, false, 0);
            case Op::Divs:
                return fetch_bound + div_cycles(kLongestDividend, 0, true, 1);
            case Op::Mtcr:
                return start + cfg.mtcr_ws;
            case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Stop: case Op::Wait:
            case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv: case Op::Dect: case Op::Decf:
            case Op::Inct: case Op::Incf: case Op::Ff1: case Op::Brev: case Op::Dispatch: case Op::Xtrb: case Op::Zextb:
            case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt:
            case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt: case Op::Subu:
            case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt: case Op::Tst:
            case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr:
            case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Asr: case Op::Lsl: case Op::Addu:
            case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi:
            case Op::Cmpnei: case Op::Bmaski: case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Bseti:
            case Op::Btsti: case Op::Xsr: case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli:
            case Op::Lsrc: case Op::Lsri: case Op::Movi: case Op::Mulsh: case Op::Loopt: case Op::Count_:
                return start;
        }
        return start;
    }

    // What is at an address.
    MemoryClass memory_class(uint32_t address) const {
        if (address < cfg.flash_end) {
            return MemoryClass::Flash;
        }

        if (address >= cfg.periph_lo && address < cfg.periph_hi) {
            return MemoryClass::Peripheral;
        }

        if (address >= cfg.core_lo) {
            return MemoryClass::Core;
        }

        return MemoryClass::Ram;
    }

    // Every address from first to last is MemoryClass::Ram.
    bool only_ram(uint32_t first, uint32_t last) const {
        const bool clear_of_flash = first >= cfg.flash_end;
        const bool clear_of_peripherals = last < cfg.periph_lo || first >= cfg.periph_hi;
        const bool clear_of_core = last < cfg.core_lo;
        return clear_of_flash && clear_of_peripherals && clear_of_core;
    }

    // 1 if the cache covers every address from first to last, 0 if none, -1 if some.
    int ram_cacheable(uint32_t first, uint32_t last) const {
        const bool first_in = first - cfg.ram_lo < cfg.ram_hi - cfg.ram_lo;
        const bool last_in = last - cfg.ram_lo < cfg.ram_hi - cfg.ram_lo;
        if (first_in && last_in) {
            return 1;
        }

        const bool apart = last < cfg.ram_lo || first >= cfg.ram_hi;
        return apart ? 0 : -1;
    }

    // The line buffer that an address is read through.
    uint32_t page_buffer_of(uint32_t address) const {
        return (address >> cfg.flash_bank_bit) & 1;
    }

    uint32_t flash_line_of(uint32_t address) const {
        return address >> line_shift_;
    }

    uint32_t flash_line_shift() const {
        return line_shift_;
    }

    // The wait of an uncached access to anything but the flash, where it depends on nothing else.
    uint32_t fixed_wait(MemoryClass memory) const {
        switch (memory) {
            case MemoryClass::Peripheral:
                return cfg.periph_ws;
            case MemoryClass::Core:
                return cfg.core_ws;
            case MemoryClass::Flash: case MemoryClass::Ram:
                return cfg.ram_ws;
        }
        return cfg.ram_ws;
    }

    // What a taken change of flow adds in a mode.
    uint32_t flow_ws(const CacheMode& mode) const {
        return mode.code_cached ? 0 : cfg.branch_ws;
    }

    // What a taken bt or bf (conditional), br or bsr at pc adds in a mode: CostConfig::branch_ws, odd_target_ws,
    // odd_source_saving and cond_branch_ram_ws.
    uint32_t branch_ws(const CacheMode& mode, uint32_t pc, uint32_t target, bool conditional, bool in_sequence) const {
        if (mode.code_cached) {
            return 0;
        }

        uint32_t extra = cfg.branch_ws;
        if (in_sequence) {
            extra += (target & kHalfwordBit) ? cfg.odd_target_ws : 0;
            extra -= std::min(extra, (pc & kHalfwordBit) ? cfg.odd_source_saving : 0);
        }

        if (conditional && pc >= cfg.flash_end) {
            extra += cfg.cond_branch_ram_ws;
        }

        // By the line's last word the fetch has asked for the next line. A target elsewhere waits for that read, and
        // one in the branch's own line then needs that line read again: 12.2 a pass against 6.2 for the same loop
        // elsewhere.
        const uint32_t last_word = cfg.flash_line - kWordBytes;
        if (pc < cfg.flash_end && (pc & (cfg.flash_line - 1)) >= last_word) {
            const uint32_t line = flash_line_of(pc);
            const uint32_t target_line = flash_line_of(target);
            extra += target_line == line ? 2 * cfg.flash_ws : (target_line != line + 1 ? cfg.flash_ws : 0);
        }

        return extra;
    }

    // An uncached jmp or jsr costs what a br there would.
    uint32_t jump_ws(uint32_t pc, uint32_t target) const {
        return jump_ws_after(pc, target, state.seq);
    }

    // The same with CostState::seq given.
    uint32_t jump_ws_after(uint32_t pc, uint32_t target, uint32_t seq) const {
        if (code_cached()) {
            return 0;
        }

        return branch_ws(mode(), pc, target & ~1u, false, cfg.uncached_fold && seq > 0);
    }

    // CostConfig::half_line_not_taken_ws
    uint32_t not_taken_ws(const CacheMode& mode, uint32_t pc) const {
        const bool last_of_first_half =
            pc < cfg.flash_end && (pc & (cfg.flash_line - 1)) == cfg.flash_line / 2 - kInstructionBytes;
        return !mode.code_cached && last_of_first_half ? cfg.half_line_not_taken_ws : 0;
    }

    // An uncached branch here follows an instruction in sequence.
    bool after_sequence() const {
        return cfg.uncached_fold && state.seq > 0;
    }

    // The most that branch_ws() and not_taken_ws() add uncached.
    uint32_t uncached_branch_bound() const {
        return cfg.branch_ws + cfg.odd_target_ws + cfg.cond_branch_ram_ws + 2 * cfg.flash_ws +
               cfg.half_line_not_taken_ws;
    }

    static constexpr uint32_t kHalfwordBit = 2;  // set in a 2-byte address
    static constexpr uint32_t kInstructionBytes = 2;
    static constexpr uint32_t kEpcRegister = 4;  // rte's return address
    static constexpr uint32_t kFpcRegister = 5;  // rfi's
    static constexpr uint32_t kWordBytes = 4;

    // A mult's second cycle: ry is not a signed 16-bit value. rx does not matter.
    static uint32_t multiply_extra(uint32_t multiplier) {
        return uint32_t(multiplier + 0x8000u) > 0xFFFFu ? 1 : 0;
    }

    // An exception's entry. `vaddr` is the vector's address; `jump_first`: the handler starts with a jmp or jsr.
    [[gnu::always_inline]] inline uint32_t enter(uint32_t vaddr, bool interrupt, bool jump_first = false,
                                                 uint32_t handler = CostState::kNoLine) {
        const bool cached = code_cached();
        const uint32_t extra =
            interrupt ? (cached ? 0 : cfg.uncached_interrupt_ws) : (cached ? cfg.cached_exception_ws : 0);
        const uint32_t saving =
            jump_first ? (cached ? cfg.entry_jump_cached_saving : cfg.entry_jump_uncached_saving) : 0;
        const uint32_t cost = cfg.entry + (interrupt ? cfg.intc_sync : 0) + extra + data(vaddr, false) - saving;

        // The handler's first instruction is a target.
        if (cached || cfg.uncached_fold) {
            state.seq_at_entry = state.seq;
            state.entry_handler = handler;
            state.seq = 0;
            state.pair = 0;
            state.prev_mem = 0;
            state.loop_line = 0;
        }

        if (cached) {
            state.fetch_line = CostState::kNoLine;
        }

        state.entries++;
        return cost;
    }

    // One bit a clock from the dividend's leading one, and at least 4 for divu and 5 for divs. Measured to the cycle.
    static uint32_t div_cycles(uint32_t dividend, uint32_t divisor, bool sign, uint32_t sign_fix) {
        const uint32_t dividend_zeros = nlz(dividend);
        const uint32_t divisor_zeros = nlz(divisor);
        if (divisor_zeros < dividend_zeros) {
            return sign ? 5 : 4;
        }

        return (sign ? 6 : 5) + divisor_zeros - dividend_zeros + sign_fix;
    }

    // On the magnitudes, and one more for a negative quotient: 0x80000000 / 1 is 38, / -1 is 37. Dividing by 0 costs as
    // much before it traps.
    static uint32_t divs_cycles(uint32_t dividend_bits, uint32_t divisor_bits) {
        const int64_t dividend = int32_t(dividend_bits);
        const int64_t divisor = int32_t(divisor_bits);
        const uint32_t dividend_magnitude = uint32_t(dividend < 0 ? -dividend : dividend);
        const uint32_t divisor_magnitude = uint32_t(divisor < 0 ? -divisor : divisor);
        const bool negative_quotient = divisor != 0 && dividend / divisor < 0;
        return div_cycles(dividend_magnitude, divisor_magnitude, true, negative_quotient ? 1 : 0);
    }

    static uint32_t nlz(uint32_t v) {
        return v ? uint32_t(__builtin_clz(v)) : 32;
    }

    static uint32_t bitlen(uint32_t v) {
        return 32 - nlz(v);
    }

    // ---------------------------------------------------------------- for the JIT
    // Where the cache decides, its code calls these. Each returns the cycles beyond what the translation charged, which
    // can be negative, and updates the state as insn() would. They are inline so that the routine which calls one calls
    // nothing else.

    // The fetch from a new 16-byte line, cached.
    static int32_t jit_fetch_line(CostModel* model, uint32_t pc, uint32_t /*unused*/) {
        return int32_t(model->fetch_line_enter(pc));
    }

    // The same with the history that it reads given, and the fill's plan from fill_plan(), or 0 to look it up.
    [[gnu::always_inline]] static int32_t jit_fetch_line_with(CostModel* model, uint32_t pc, uint32_t seq,
                                                              uint32_t prev_mem, uint32_t plan = 0) {
        return int32_t(model->fetch_line_enter(pc, seq, prev_mem, plan));
    }

    // The fetch reads a line's last word (prefetch_place()).
    [[gnu::always_inline]] static int32_t jit_prefetch(CostModel* model, uint32_t pc, uint32_t seq) {
        model->prefetch_place(pc, seq);
        return 0;
    }

    // As jit_fetch_line_with, for a line known to be in no instruction way.
    [[gnu::always_inline]] static int32_t jit_fetch_miss(CostModel* model, uint32_t pc, uint32_t seq, uint32_t prev_mem,
                                                         uint32_t plan = 0) {
        return int32_t(model->fetch_miss(pc, seq, prev_mem, plan));
    }

    // An uncached lrw of a literal in the flash. `argument` is its pc, and its register from bit kLiteralRegisterShift.
    static constexpr uint32_t kLiteralRegisterShift = 24;
    [[gnu::always_inline]] static int32_t jit_uncached_literal(CostModel* model, uint32_t address, uint32_t argument) {
        const uint32_t pc = argument & ((1u << kLiteralRegisterShift) - 1);
        return int32_t(model->lrw_read_ws(pc, address, argument >> kLiteralRegisterShift));
    }

    // The busy waits and plan of a fill at pc, for the JIT to keep as a constant, or 0 if they must be looked up at the
    // time. For code in the flash, whose blocks go when it changes.
    uint32_t fill_plan(uint32_t pc) const {
        if (code_flow == nullptr || pc >= cfg.flash_end || (pc >> 1) >= busy_table_halfwords) {
            return 0;
        }

        fill_busy(pc, true);  // has the plan worked out
        const uint16_t index = busy_table[pc >> 1];
        return index != kPlanUnread ? plan_table[index] : 0;
    }

    // A mult's extra cycles that the next line's read overlaps.
    static int32_t jit_earn_overlap(CostModel* model, uint32_t pc, uint32_t cycles) {
        model->earn_overlap(pc, cycles);
        return 0;
    }

    // A data access with the cache on, charged as a hit.
    [[gnu::always_inline]] static int32_t jit_data(CostModel* model, uint32_t address, uint32_t store) {
        return int32_t(model->data<kFillInline>(address, store != 0)) - int32_t(model->data_hit_ws());
    }

    // A load or literal of cacheable memory, known to be in no data way. `use`: an lrw whose next instruction reads its
    // register.
    [[gnu::always_inline]] static int32_t jit_cacheable_load(CostModel* model, uint32_t address, uint32_t use) {
        if (model->state.data_ways == 0) [[unlikely]] {
            return jit_data(model, address, 0);
        }

        return int32_t(model->load_miss<kFillInline>(address)) - int32_t(model->data_hit_ws()) +
               int32_t(use != 0 ? model->cfg.literal_use_ws : 0);
    }

    // The words of an ldm, stm, ldq or stq, each charged as a hit. Bit 31 of `words_and_store`: a store.
    [[gnu::always_inline]] static int32_t jit_register_list(CostModel* model, uint32_t address,
                                                            uint32_t words_and_store) {
        constexpr uint32_t kStoreFlag = 0x80000000u;
        const bool store = (words_and_store & kStoreFlag) != 0;
        const uint32_t words = words_and_store & ~kStoreFlag;
        int32_t extra = 0;

        for (uint32_t i = 0; i < words; i++, address += 4) {
            extra += int32_t(model->data<kFillInline>(address, store)) - int32_t(model->data_hit_ws());
        }

        return extra;
    }

    CostState state;
    // What the model asks about the code around an instruction, when it needs it, so that code which changes is read as
    // it is then. CodeScan answers; without it, none of the rules that need an answer apply.
    //
    // The busy wait of a fill at pc over `window` instructions (fill_busy()).
    using CodeScan = uint32_t (*)(const void* context, uint32_t pc, uint32_t window);
    CodeScan code_scan = nullptr;
    // Whether an instruction in [from, to) accesses data.
    using CodeAccesses = bool (*)(const void* context, uint32_t from, uint32_t to);
    CodeAccesses code_accesses = nullptr;
    // What is around two reads of the flash: the k bits below (read_after_read()).
    using CodeReadNeighbours = uint32_t (*)(const void* context, uint32_t first, uint32_t second);
    CodeReadNeighbours code_read_neighbours = nullptr;
    // Whether the instruction at pc reads the register.
    using CodeReads = bool (*)(const void* context, uint32_t pc, uint32_t reg);
    CodeReads code_reads = nullptr;
    // The register that the ALU instruction at pc writes (alu_dest()).
    using CodeAluDest = uint32_t (*)(const void* context, uint32_t pc);
    CodeAluDest code_alu_dest = nullptr;
    // Whether the first change of flow after pc, in its line of `line_bytes`, is a bt, bf or br back to pc or before it
    // in that line.
    using CodeLoopsBack = bool (*)(const void* context, uint32_t pc, uint32_t line_bytes);
    CodeLoopsBack code_loops_back = nullptr;
    // The plan of a fill at pc: what the code decides of the wait for the bus of its first change of flow
    // (flow_wait()). After a jump, that wait without the next line's prefetch and with it; for a fill in sequence, the
    // instructions and busy wait before the change of flow, and the prefetch's start and whether it reads another flash
    // line. With no change of flow in the line (kPlanChanges clear), what the bus has left at its end.
    using CodeFlow = uint32_t (*)(const void* context, uint32_t pc);
    CodeFlow code_flow = nullptr;
    static constexpr uint32_t kPlanShift = 8;
    static constexpr uint32_t kPlanNibble = 0xF;
    static constexpr uint32_t kPlanTargetPrefetchShift = 4;
    static constexpr uint32_t kPlanBeforeShift = 8;
    static constexpr uint32_t kPlanStartShift = 12;
    static constexpr uint32_t kPlanStartMask = 7;
    static constexpr uint32_t kPlanOtherFlashLine = 1u << 15;
    static constexpr uint32_t kPlanPrefetch = 1u << 16;
    static constexpr uint32_t kPlanChanges = 1u << 17;
    static constexpr uint32_t kPlanOwnLine = 1u << 18;
    static constexpr uint32_t kPlanRead = 1u << 19;
    // the most that flow_rest holds
    static constexpr uint32_t kFlowRestCap = 15;
    const void* code_context = nullptr;
    // The plans that have been worked out: for each halfword of the code, an index into plan_table. An entry has the
    // busy waits in its low byte (in sequence in the low nibble, after a jump in the high one) and the plan from
    // kPlanShift.
    const uint16_t* busy_table = nullptr;
    const uint32_t* plan_table = nullptr;
    static constexpr uint16_t kPlanUnread = 0xFFFF;
    uint32_t busy_table_halfwords = 0;
    static constexpr uint8_t kBusyUnknown = 0xFF;
    static constexpr uint32_t kBusyNibble = 0xF;
    static constexpr uint32_t kBusyNibbleBits = 4;
    // The flash was reset: its buffers hold no line.
    void reset_buffers() {
        state.buffer_lines.fill(CostState::kNoLine);
    }

    // What a taken jmpi, jsri, rte or rfi adds.
    uint32_t flow_ws() const {
        return code_cached() ? 0 : cfg.branch_ws;
    }

    // CostConfig::slow_periph_ws for this access, or 0.
    uint32_t slow_periph(uint32_t a, bool store) const {
        const auto buffer_of = [&](uint32_t base) {
            return a - base < cfg.flexcan_bytes && a - base >= cfg.flexcan_buffers;
        };
        const bool flexcan = buffer_of(cfg.flexcan_bases[0]) || buffer_of(cfg.flexcan_bases[1]);
        const bool qspi_ram = a - cfg.qspi_ram_lo < cfg.qspi_ram_hi - cfg.qspi_ram_lo;
        return ((flexcan && !store) || qspi_ram) ? cfg.slow_periph_ws : 0;
    }

    // An lrw's read of its literal at `address` into register `reg`.
    [[gnu::always_inline]] inline uint32_t lrw_read_ws(uint32_t pc, uint32_t address, uint32_t reg) {
        uint32_t cost = 0;
        if (uncached_flash_read(pc, address)) [[unlikely]] {
            cost = flash_read(pc, address, cfg.literal_queue_window);
        } else {
            const uint64_t misses = state.cache_data_misses;
            cost = literal(address);
            cost += state.cache_data_misses != misses && literal_use(pc, address, reg) ? cfg.literal_use_ws : 0;
        }

        // CostConfig::lrw_after_periph_read_ws
        cost += code_cached() && state.bus_phase != 0 ? cfg.lrw_after_periph_read_ws : 0;
        state.lrw_read = code_cached() && cfg.periph_after_lrw_ws != 0 ? lrw_read_mark(pc) : state.lrw_read;
        return cost;
    }

    // CostConfig::mtcr_ws for control register cr, or 0.
    uint32_t mtcr_extra(uint32_t cr, [[maybe_unused]] uint32_t value) const {
        return cr < 32 && ((cfg.mtcr_slow_registers >> cr) & 1) != 0 ? cfg.mtcr_ws : 0;
    }

    // Forgets an lrw that is too far before the peripheral read at pc (CostConfig::periph_after_lrw_within).
    void lrw_read_expire(uint32_t pc, uint32_t address) {
        if (cfg.periph_after_lrw_within != 0 && address >= cfg.periph_lo && address < cfg.periph_hi &&
            pc - (state.lrw_read & ~1u) > cfg.periph_after_lrw_within * kInstructionBytes) {
            state.lrw_read = 0;
        }
    }

    // CostState::lrw_read after an lrw at pc.
    static constexpr uint32_t lrw_read_mark(uint32_t pc) {
        return pc | 1u;
    }

    uint32_t literal(uint32_t address) {
        const uint32_t streak = state.fill_streak;
        const uint64_t misses = state.cache_data_misses;
        const uint32_t cycles = data(address, false);
        literal_hit_ = cfg.literal_keeps_history && address < cfg.flash_end && state.cache_data_misses == misses &&
                       state.data_ways != 0;
        if (literal_hit_) {
            state.fill_streak = streak;
        }
        return cycles;
    }

    // Uncached code in the flash that reads the flash.
    bool uncached_flash_read(uint32_t pc, uint32_t address) const {
        return ((pc | address) < cfg.flash_end) & (state.data_ways == 0) & !code_cached();
    }

    // What such a read adds, its effect on the fetch included. One right after another hides the fetch's second read of
    // the code's line and a cycle of its own: 5 a read in a run. One at the queue's window leaves the fetch the rest of
    // its line (CostConfig::load_queue_window). One in the line's last word loses the next line's read, which has
    // started: flash_ws more.
    //
    // The cases that have to look at the code are in a function of their own, so that this one saves no registers.
    [[gnu::noinline]] uint32_t flash_read(uint32_t pc, uint32_t address, uint32_t window) {
        if (flash_read_reads_code(pc, address, window)) [[unlikely]] {
            return flash_read_reading_code(pc, address, window);
        }

        return flash_read_with<false>(pc, address, window);
    }

    [[gnu::noinline]] uint32_t flash_read_reading_code(uint32_t pc, uint32_t address, uint32_t window) {
        return flash_read_with<true>(pc, address, window);
    }

    // Whether the read is one of those: soon after another of the same line, or at the queue's window. Otherwise
    // read_after_read() is 0 and loops_back() is not asked.
    bool flash_read_reads_code(uint32_t pc, uint32_t address, uint32_t window) const {
        const uint32_t last = (state.flash_read_next & ~kRereadBit) - kInstructionBytes;
        const bool after_last =
            pc - last - 1 < 2 * kInstructionBytes && flash_line_of(address) == state.flash_read_line;
        const bool at_window = (pc & (cfg.flash_line - 1)) - window <= kInstructionBytes;
        return after_last || at_window;
    }

    template <bool kReadsCode>
    [[gnu::always_inline]] inline uint32_t flash_read_with(uint32_t pc, uint32_t address, uint32_t window) {
        const uint32_t code_line = flash_line_of(pc);
        const uint32_t line = flash_line_of(address);
        const uint32_t buffer = page_buffer_of(address);
        const bool takes_code = line != code_line && state.buffer_lines[buffer] != line && page_buffer_of(pc) == buffer;
        const bool in_a_row = pc == (state.flash_read_next & ~kRereadBit) && state.seq != 0;
        // What this instruction's own fetch has been charged for the last read.
        const uint32_t reread = (state.flash_read_next & kRereadBit) != 0 ? cfg.flash_ws : 0;
        uint32_t read = cfg.ram_ws + line_buffer(address, false);
        bool rereads = takes_code;
        const uint32_t overlap =
            line == state.flash_read_line && (takes_code || in_a_row) && kReadsCode ? read_after_read(pc) : 0;
        if (takes_code) {
            const uint32_t offset = pc & (cfg.flash_line - 1);
            if (offset - window <= kInstructionBytes && !(kReadsCode && loops_back(pc))) {
                state.buffer_lines[buffer] = code_line;
                rereads = false;
            } else if (offset == cfg.flash_line - kInstructionBytes && !in_a_row) {
                read += cfg.flash_ws;
            }
        }

        state.flash_read_next = (pc + kInstructionBytes) | (rereads ? kRereadBit : 0);
        state.flash_read_line = line;
        // The fetch's second read has been charged, so it comes off here. What read_after_read() saves may be more than
        // the wait: it comes off the whole instruction, and the sum wraps back in insn().
        return (in_a_row ? read - std::min(read, reread + cfg.ram_ws) : read) - overlap;
    }

    static constexpr uint32_t kRereadBit = 1;

    // Whether the lrw at pc pays CostConfig::literal_use_ws if it misses.
    bool literal_use(uint32_t pc, uint32_t address, uint32_t reg) const {
        return cfg.literal_use_ws != 0 && code_reads != nullptr && flash_line_of(address) != flash_line_of(pc) &&
               code_reads(code_context, pc + kInstructionBytes, reg);
    }

    // CostConfig::read_after_read_triple_ws or read_after_read_pair_ws for the lrw at pc, or 0. Every instruction from
    // the first read's has to have run in sequence.
    uint32_t read_after_read(uint32_t pc) const {
        const uint32_t last = (state.flash_read_next & ~kRereadBit) - kInstructionBytes;
        if (pc <= last || pc - last > 2 * kInstructionBytes || code_read_neighbours == nullptr) {
            return 0;
        }

        const uint32_t steps = (pc - last) / kInstructionBytes;
        if (state.seq < steps) {
            return 0;
        }

        const uint32_t found = code_read_neighbours(code_context, last, pc);
        if (steps == 1) {
            if ((found & kBothLrw) == 0) {
                return 0;
            }

            return (found & kLrwAfter) ? cfg.flash_ws : cfg.read_after_read_pair_ws;
        }

        if ((found & kAccessBetween) == 0) {
            return 0;
        }

        return (found & kChained) && state.seq > steps + 1 ? cfg.flash_ws : cfg.read_after_read_triple_ws;
    }

    static constexpr uint32_t kBothLrw = 1;        // both reads are lrw
    static constexpr uint32_t kAccessBefore = 2;   // an independent access right before the first
    static constexpr uint32_t kAccessBetween = 4;  // one between them
    static constexpr uint32_t kChained = 8;        // the first ended such a triple too
    static constexpr uint32_t kLrwAfter = 16;      // an lrw three instructions after the second, none two after

    // Whether the run branches back to pc or before it within the flash line: a loop that the queue's window does not
    // help, whose read at the window costs the second read after all, 3 a pass.
    bool loops_back(uint32_t pc) const {
        return code_loops_back != nullptr && code_loops_back(code_context, pc, cfg.flash_line);
    }

    // Uncached, a change of flow taken right after a read that took the line buffer from the code does not wait for the
    // code's line again: the fetch goes straight to the target. Any other instruction there does.
    [[gnu::always_inline]] inline bool flow_after_read(const CpuState& s, const Insn& d, uint32_t pc) const {
        if (state.flash_read_next != (pc | kRereadBit) || code_cached()) [[likely]] {
            return false;
        }

        switch (d.op) {
            case Op::Bt:
                return s.c != 0;
            case Op::Bf:
                return s.c == 0;
            case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
            case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv:
            case Op::Ldq: case Op::Stq: case Op::Ldm: case Op::Stm: case Op::Dect: case Op::Decf: case Op::Inct:
            case Op::Incf: case Op::Jmp: case Op::Jsr: case Op::Ff1: case Op::Brev: case Op::Dispatch: case Op::Xtrb:
            case Op::Zextb: case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz:
            case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt:
            case Op::Mult: case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs:
            case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov:
            case Op::Bgenr: case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Mtcr: case Op::Asr:
            case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti:
            case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Divu: case Op::Andi:
            case Op::Bclri: case Op::Bgeni: case Op::Divs: case Op::Bseti: case Op::Btsti: case Op::Xsr: case Op::Rotli:
            case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri: case Op::Movi:
            case Op::Mulsh: case Op::Loopt: case Op::Lrw: case Op::Jmpi: case Op::Jsri: case Op::Br: case Op::Bsr:
            case Op::Ld: case Op::St: case Op::Ldb: case Op::Stb: case Op::Ldh: case Op::Sth: case Op::Count_:
                return changes_flow(d.op);
        }
        return false;
    }

    // What it pays after all in the line's last word, to a target in the next line. The targets of jmpi, jsri, rte and
    // rfi are not looked at.
    uint32_t flow_after_read_ws(const CpuState& s, const Insn& d, uint32_t pc) const {
        if ((pc & (cfg.flash_line - 1)) != cfg.flash_line - kInstructionBytes) {
            return 0;
        }

        uint32_t target = kNoAddress;
        switch (d.op) {
            case Op::Bt:
            case Op::Bf:
            case Op::Br:
            case Op::Bsr:
                target = d.imm;
                break;
            case Op::Jmp:
            case Op::Jsr:
                target = s.r[d.x];
                break;
            case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
            case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv:
            case Op::Ldq: case Op::Stq: case Op::Ldm: case Op::Stm: case Op::Dect: case Op::Decf: case Op::Inct:
            case Op::Incf: case Op::Ff1: case Op::Brev: case Op::Dispatch: case Op::Xtrb: case Op::Zextb:
            case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt:
            case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt: case Op::Mult:
            case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt:
            case Op::Tst: case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr:
            case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Mtcr: case Op::Asr: case Op::Lsl:
            case Op::Addu: case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi:
            case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Divu: case Op::Andi: case Op::Bclri:
            case Op::Bgeni: case Op::Divs: case Op::Bseti: case Op::Btsti: case Op::Xsr: case Op::Rotli: case Op::Asrc:
            case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri: case Op::Movi: case Op::Mulsh:
            case Op::Loopt: case Op::Lrw: case Op::Jmpi: case Op::Jsri: case Op::Ld: case Op::St: case Op::Ldb:
            case Op::Stb: case Op::Ldh: case Op::Sth: case Op::Count_:
                break;
        }

        return target != kNoAddress && flash_line_of(target) == flash_line_of(pc) + 1 ? cfg.flash_ws : 0;
    }

    // CostState::pair: a load or store, or an lrw, that did not pair. The two do not pair with each other.
    static constexpr uint32_t kPairAccess = 1;
    static constexpr uint32_t kPairLrw = 2;

    // Whether a fill is inline: in the JIT's functions, each of which makes one, but not in the engines' loops.
    static constexpr bool kFillOutOfLine = false;
    static constexpr bool kFillInline = true;

    // What a data access at `a` adds. A store writes through and allocates nothing.
    template <bool kInlineFill = kFillOutOfLine>
    [[gnu::always_inline]] inline uint32_t data(uint32_t a, bool store) {
        if (a < cfg.flash_end) {
            // Without the hint for the JIT's functions: it would put the uncached flash in a call, for which they would
            // save registers.
            if constexpr (kInlineFill) {
                if (state.data_ways != 0) {
                    return cached_data<kInlineFill>(a, store);
                }
            } else if (state.data_ways != 0) [[likely]] {
                return cached_data<kInlineFill>(a, store);
            }

            return cfg.ram_ws + line_buffer(a, false);
        }

        if (a >= cfg.periph_lo && a < cfg.periph_hi) {
            const uint32_t slow = slow_periph(a, store);
            if (!code_cached()) {
                return cfg.periph_ws + slow;
            }

            if (mpu_enabled) [[unlikely]] {
                return mpu_periph(store, slow);
            }

            if (store) {
                // CostConfig::periph_write_after_read_saving
                const uint32_t saving = (state.fill_streak & CostState::kStreakPeriphRead) != 0 &&
                                                state.since_access <= cfg.periph_write_after_read_within
                                            ? cfg.periph_write_after_read_saving
                                            : 0;
                state.fill_streak &= ~CostState::kStreakPeriph;
                return cfg.periph_write_cached_ws + slow - saving;
            }

            // Any other access writes fill_streak anew.
            state.fill_streak = (state.fill_streak & ~CostState::kStreakPeriph) | CostState::kStreakPeriphRead;

            // CostConfig::periph_read_cached_ws. history() clears bus_phase after any other instruction.
            const uint32_t recovery = std::max(state.bus_phase, state.lrw_read != 0 ? cfg.periph_after_lrw_ws : 0);
            state.lrw_read = 0;
            periph_read_now_ = recovery == 0;
            return cfg.periph_read_cached_ws + recovery + slow;
        }

        if (a >= cfg.core_lo) {
            return core_wait(a, store);
        }

        if (a - cfg.ram_lo < cfg.ram_hi - cfg.ram_lo && state.data_ways != 0) [[likely]] {
            return cached_data<kInlineFill>(a, store);
        }

        return cfg.ram_ws;
    }

    // A cached peripheral access with the MPU on, in all: a read alone 5, a write alone 6, a write soon after a read 5;
    // any other access soon after one 4, or 5 if that paid 4.
    uint32_t mpu_periph(bool store, uint32_t slow) {
        const uint32_t streak = state.fill_streak;
        const bool near = state.since_access <= cfg.periph_write_after_read_within;
        const bool in_run = near && (streak & CostState::kStreakPeriphAccess) != 0;
        const bool after_read = near && (streak & CostState::kStreakPeriphRead) != 0;
        uint32_t wait = 0;
        bool free = false;  // the next one in the run pays mpu_periph_phase_ws
        if (store && after_read) {
            wait = cfg.periph_write_cached_ws + cfg.mpu_periph_write_ws - cfg.periph_write_after_read_saving;
        } else if (in_run) {
            const bool phase = (streak & CostState::kStreakPeriphFree) != 0;
            wait = cfg.mpu_periph_run_ws + (phase ? cfg.mpu_periph_phase_ws : 0);
            free = !phase;
        } else if (store) {
            wait = cfg.periph_write_cached_ws + cfg.mpu_periph_write_ws;
            free = true;
        } else {
            wait = cfg.periph_read_cached_ws + cfg.mpu_periph_read_ws +
                   (state.lrw_read != 0 ? cfg.periph_after_lrw_ws : 0);
        }

        if (!store) {
            state.lrw_read = 0;
        }

        state.fill_streak = (streak & ~CostState::kStreakPeriph) | CostState::kStreakPeriphAccess |
                            (store ? 0 : CostState::kStreakPeriphRead) | (free ? CostState::kStreakPeriphFree : 0);
        return wait + slow;
    }
    // An access to the core's space (CostConfig::core_cache_read_ws).
    uint32_t core_wait(uint32_t a, bool store) {
        state.fill_streak &= ~CostState::kStreakPeriph;
        if (store || a < cfg.core_cache_lo) {
            return cfg.core_ws;
        }

        if (!code_cached()) {
            return cfg.core_ws + cfg.core_cache_read_ws;
        }

        const uint32_t recovery = state.bus_phase != 0 ? cfg.core_cache_read_ws : 0;
        periph_read_now_ = recovery == 0;
        return cfg.core_ws + recovery;
    }

    // The MPU is on. The machine keeps this up to date.
    bool mpu_enabled = false;

   private:
    static constexpr uint32_t kRegisterCount = 16;  // ldm and stm go from their first register to the last
    static constexpr uint32_t kNoAddress = ~0u;
    static constexpr uint32_t kQuadWords = 4;                 // ldq and stq
    static constexpr uint32_t kLongestDividend = 0x80000000;  // no leading zero

    // What the fetch of the instruction at pc waits.
    [[gnu::always_inline]] inline uint32_t fetch(uint32_t pc) {
        fetch_last_ = 0;

        if (code_cached()) {
            if ((pc >> cache::kLineShift) != state.fetch_line) {
                fetch_last_ = fetch_line_enter(pc);
            }
            if ((pc & (cache::kLineBytes - 1)) >= cfg.prefetch_from && (pc >> cache::kLineShift) != state.prefetch_line)
                [[unlikely]] {
                prefetch_place(pc, state.seq);
            }

            return fetch_last_;
        }

        if (pc >= cfg.flash_end) {
            return 0;
        }

        if (state.buffer_lines[page_buffer_of(pc)] != flash_line_of(pc)) [[unlikely]] {
            fetch_last_ = uncached_fetch_miss(pc);
        }

        return fetch_last_;
    }

    // Cached, the fetch goes to a new line. Out of line, to keep the engines' loops small.
    [[gnu::noinline]] uint32_t fetch_line_enter(uint32_t pc) {
        return fetch_line_enter(pc, state.seq, state.prev_mem);
    }

    // The same with the history that it reads given: the JIT's code may not have stored it yet.
    [[gnu::always_inline]] inline uint32_t fetch_line_enter(uint32_t pc, uint32_t seq, uint32_t prev_mem,
                                                            uint32_t plan = 0) {
        // The line that the fetch prefetched goes in before the new one is looked up.
        const uint32_t line = pc >> cache::kLineShift;
        if (state.prefetch_pending != CostState::kNoLine) [[unlikely]] {
            place_prefetch(line);
        }
        // A target that the cache holds drops the waits that are left.
        if (!cacheable(pc) || (ways_holding(pc) & instruction_ways()) != 0) {
            // The first fetch from a prefetched line pays a fill.
            if (cacheable(pc) && prefetched_way(pc) != kNoWay) [[unlikely]] {
                state.prefetched[cache::tag_index(cache::set_of(pc), prefetched_way(pc))] = 0;
                state.cache_fetch_misses++;  // CostHistory relies on it
                state.fetch_line = line;
                state.prefetch_line = CostState::kNoLine;
                return fetch_fill<false>(pc, instruction_ways(), seq, prev_mem, plan);
            }
            state.fetch_line = line;
            state.prefetch_line = cfg.prefetch_places == CostConfig::kPrefetchFromFills ? line : CostState::kNoLine;
            state.flow_pending = 0;
            state.flow_held = 0;
            return 0;
        }

        return fetch_miss(pc, seq, prev_mem, plan);
    }

    // The fetch reads the last word of pc's line: the next line, if no instruction way holds it, will be placed when
    // the fetch moves on. A target at byte prefetch_from is decoded before that read and does not count.
    void prefetch_place(uint32_t pc, uint32_t seq) {
        if (cfg.prefetch_places == 0 ||
            ((pc & (cache::kLineBytes - 1)) < cfg.prefetch_from + kInstructionBytes && seq == 0)) {
            return;
        }

        const uint32_t line = pc >> cache::kLineShift;
        state.prefetch_line = line;
        const uint32_t next = (line + 1) << cache::kLineShift;
        if (cacheable(next) && (ways_holding(next) & instruction_ways()) == 0) {
            state.prefetch_pending = line + 1;
        }
    }

    // Places the prefetched line as the fetch moves to `line`, unless that is the one: then its own fetch fills it.
    void place_prefetch(uint32_t line) {
        const uint32_t next = state.prefetch_pending;
        state.prefetch_pending = CostState::kNoLine;
        if (next != line && (ways_holding(next << cache::kLineShift) & instruction_ways()) == 0) {
            place_line(next << cache::kLineShift, instruction_ways());
            const uint32_t way = (state.victim + cache::kWays - 1) % cache::kWays;  // the one that place_line took
            state.prefetched[cache::tag_index(cache::set_of(next << cache::kLineShift), way)] = 1;
            state.cache_fetch_misses++;
        }
    }

    // The instruction way that holds the line of `address` and that no fetch has read since the prefetch placed it.
    static constexpr uint32_t kNoWay = ~0u;
    uint32_t prefetched_way(uint32_t address) const {
        const uint32_t ways = ways_holding(address) & instruction_ways();
        for (uint32_t way = 0; way < cache::kWays; way++) {
            if (((ways >> way) & 1) && state.prefetched[cache::tag_index(cache::set_of(address), way)] != 0) {
                return way;
            }
        }

        return kNoWay;
    }

    // The fetch's new line is in no instruction way.
    [[gnu::always_inline]] inline uint32_t fetch_miss(uint32_t pc, uint32_t seq, uint32_t prev_mem, uint32_t plan = 0) {
        state.fetch_line = pc >> cache::kLineShift;
        state.prefetch_line = CostState::kNoLine;
        state.cache_fetch_misses++;
        return fetch_fill(pc, instruction_ways(), seq, prev_mem,
                          plan);
    }

    // A data access to cacheable memory, with ways for data.
    template <bool kInlineFill>
    [[gnu::always_inline]] inline uint32_t cached_data(uint32_t a, bool store) {
        const uint32_t hit = data_hit_ws();

        // Hit or miss, a store moves no line and not the round robin.
        if (store) {
            const uint32_t after_fill =
                (state.fill_streak == CostState::kStreakFill && state.since_access < cfg.store_after_fill_within &&
                 cfg.fill_ws > cfg.fill_first_ws)
                    ? cfg.fill_ws - cfg.fill_first_ws
                    : 0;
            state.fill_streak =
                (a >> cache::kLineShift) == state.data_line ? CostState::kStreakFilled : CostState::kStreakStore;
            return hit + after_fill;
        }

        if ((ways_holding(a) & state.data_ways) != 0) [[likely]] {
            state.fill_streak = (a >> cache::kLineShift) == state.data_line ? CostState::kStreakFilled : 0;
            return hit;
        }

        return load_miss<kInlineFill>(a);
    }

    // A load that misses, the hit's cycle included.
    template <bool kInlineFill>
    [[gnu::always_inline]] inline uint32_t load_miss(uint32_t a) {
        state.cache_data_misses++;
        uint32_t refund = 0;
        uint32_t since = state.since_access;
        if (state.fetch_line == state.busy_line && state.busy_fresh != 0) [[unlikely]] {
            if (cfg.miss_busy_keep != CostConfig::kMissBusyOff) {
                refund = std::min(state.busy_paid, cfg.fill_busy_target_ws);
                refund -= std::min(refund, cfg.miss_busy_keep);
                state.busy_paid -= refund;
            }
            if (cfg.miss_fresh_plain) {
                since = kSincePlain;
            }
        }
        if constexpr (kInlineFill) {
            const uint32_t cycles = data_hit_ws() + data_fill(a, state.data_ways, since);
            return cycles - std::min(cycles, refund);
        } else {
            const uint32_t cycles = data_hit_ws() + fill(a, state.data_ways, since);
            return cycles - std::min(cycles, refund);
        }
    }

    // Fills the line of `address` for a load and returns its wait.
    [[gnu::noinline]] uint32_t fill(uint32_t address, uint32_t ways, uint32_t since) {
        return data_fill(address, ways, since);
    }

    // `since` is CostState::since_access, or kSincePlain.
    [[gnu::always_inline]] inline uint32_t data_fill(uint32_t address, uint32_t ways, uint32_t since) {
        place_line(address, ways);
        state.filled_line = address >> cache::kLineShift;
        const uint32_t buffer_wait = address < cfg.flash_end ? line_buffer_unpredicted(address, false) : 0;
        const uint32_t kind = state.fill_streak & ~CostState::kStreakPeriph;
        const uint32_t wait = (since == kSincePlain ? (kind == CostState::kStreakFill ? cfg.fill_ws : cfg.fill_first_ws)
                               : kind == CostState::kStreakFill   ? cfg.miss_after_fill_ws[since]
                               : kind == CostState::kStreakStore  ? cfg.miss_after_store_ws[since]
                               : kind == CostState::kStreakFilled ? cfg.miss_after_filled_ws[since]
                                                                  : cfg.miss_after_hit_ws[since]) +
                              buffer_wait;
        state.fill_streak = CostState::kStreakFill;
        state.data_line = address >> cache::kLineShift;
        return wait;
    }

    // Puts the line of `address` into the first of `ways` at or after the round robin's pointer, which then goes to the
    // way after that. An invalid way gets no preference. As set_tag(), for a line that is known.
    [[gnu::always_inline]] inline void place_line(uint32_t address, uint32_t ways) {
        uint32_t way = state.victim % cache::kWays;
        while (!((ways >> way) & 1)) {
            way = (way + 1) % cache::kWays;
        }

        state.victim = (way + 1) % cache::kWays;

        const uint32_t index = cache::tag_index(cache::set_of(address), way);
        const uint8_t way_bit = uint8_t(1u << way);
        presence_[tag_presence_[index]] &= uint8_t(~way_bit);
        state.tags[index] = cache::tag_of(address);
        state.prefetched[index] = 0;
        const uint32_t slot = presence_slot(address & ~(cache::kLineBytes - 1));
        presence_[slot] |= way_bit;
        tag_presence_[index] = slot;
        state.planted[index] = 0;
    }

    // The fill for an instruction fetch, with the history that it reads given. Without kPlace the line is there
    // already.
    template <bool kPlace = true>
    [[gnu::always_inline]] inline uint32_t fetch_fill(uint32_t address, uint32_t ways, uint32_t seq, uint32_t prev_mem,
                                                      uint32_t plan = 0) {
        if constexpr (kPlace) {
            place_line(address, ways);
        }
        const uint32_t buffer_wait = address < cfg.flash_end ? line_buffer_unpredicted(address, true) : 0;

        // A target's wait or a streaming line's. Chosen with masks: which one it is cannot be predicted, and a table
        // would need a stack frame.
        const uint32_t after_data = 0u - uint32_t(prev_mem != 0);
        const uint32_t in_sequence = 0u - uint32_t(seq != 0);
        const uint32_t line = address >> cache::kLineShift;
        // The data access of the line before, less the busy wait that its own fill charged: the two overlap.
        const uint32_t data_wait = cfg.fetch_fill_after_data_ws + prev_mem - 1 + buffer_wait;
        const uint32_t covered =
            state.busy_line + 1 == line ? std::min(state.busy_paid, data_wait - cfg.fetch_fill_ws) : 0;
        const uint32_t streaming = cfg.fetch_fill_ws ^ ((cfg.fetch_fill_ws ^ (data_wait - covered)) & after_data);
        uint32_t wait = cfg.fetch_fill_target_ws ^ ((cfg.fetch_fill_target_ws ^ streaming) & in_sequence);
        // CostConfig::mult_fill_overlap_from
        if (state.overlap_line + 1 == line && seq != 0) [[unlikely]] {
            wait -= std::min(wait, state.overlap);
            state.overlap = 0;
        }
        const uint32_t busy =
            plan != 0 ? (seq != 0 ? plan : plan >> kBusyNibbleBits) & kBusyNibble : fill_busy(address, seq != 0);
        state.busy_paid = busy;
        state.busy_line = line;
        state.busy_fresh = 1;
        // The change of flow that came here was taken.
        const uint32_t taken = seq == 0 ? state.flow_pending : 0;
        flow_wait(address, seq != 0, plan >> kPlanShift);
        return wait + busy + taken;
    }

    // The wait for the bus of the first change of flow after a fill at pc (CostConfig::fill_flow_ws), kept in the state
    // until something pays it. With no change of flow in the line, what the bus has left goes to flow_rest.
    [[gnu::always_inline]] inline void flow_wait(uint32_t pc, bool in_sequence, uint32_t plan) {
        const uint32_t line = pc >> cache::kLineShift;
        const bool carried = in_sequence && state.flow_line == line;
        const int32_t rest = int32_t(state.flow_rest);
        state.flow_line = CostState::kNoLine;
        state.flow_pending = 0;
        state.flow_held = 0;
        if (code_flow == nullptr || pc >= cfg.flash_end) [[unlikely]] {
            return;
        }

        // What the code decides; the run decides the rest.
        const uint32_t halfword = pc >> 1;
        if (!(plan & kPlanRead) && halfword < busy_table_halfwords && busy_table[halfword] != kPlanUnread) {
            plan = plan_table[busy_table[halfword]] >> kPlanShift;
        }
        if (!(plan & kPlanRead)) [[unlikely]] {
            plan = code_flow(code_context, pc);
        }

        // The run reaches byte prefetch_from, does not branch to the next line, and no instruction way holds that.
        const uint32_t next = (line + 1) << cache::kLineShift;
        const bool prefetch = (plan & kPlanPrefetch) && (ways_holding(next) & instruction_ways()) == 0;
        int32_t wait;
        if (!in_sequence) {
            wait = int32_t(prefetch ? (plan >> kPlanTargetPrefetchShift) & kPlanNibble : plan & kPlanNibble);
        } else {
            const int32_t own = carried ? rest : int32_t(cfg.fill_flow_seq_ws);
            const int32_t start = int32_t((plan >> kPlanStartShift) & kPlanStartMask);
            const int32_t length = int32_t(cfg.prefetch_ws + ((plan & kPlanOtherFlashLine) ? cfg.flash_ws : 0));
            const int32_t before = int32_t((plan >> kPlanBeforeShift) & kPlanNibble);
            wait = (prefetch ? std::max(own, start) + length : own) - before;
        }

        if (in_sequence && (plan & kPlanChanges) && (plan & kPlanOwnLine) && !prefetch) {
            wait = std::max(wait, int32_t(cfg.fill_flow_seq_min_ws));
        }

        if (!(plan & kPlanChanges)) {
            state.flow_line = line + 1;
            state.flow_rest = uint32_t(std::clamp(wait, 0, int32_t(kFlowRestCap)));
            return;
        }

        // A target in the line itself waits whether it hits or not. One that the cache holds elsewhere waits for a
        // prefetch.
        (prefetch || (plan & kPlanOwnLine) ? state.flow_held : state.flow_pending) = uint32_t(std::max(wait, 0));
    }

    // CostConfig::fill_busy_ws for a fill at pc: from the tables if they have it, or from the code.
    uint32_t fill_busy(uint32_t pc, bool in_sequence) const {
        const uint32_t window = in_sequence ? cfg.fill_busy_ws : cfg.fill_busy_target_ws;
        const uint32_t halfword = pc >> 1;
        if (halfword < busy_table_halfwords) [[likely]] {
            const uint16_t index = busy_table[halfword];
            if (index != kPlanUnread) [[likely]] {
                const uint32_t entry = plan_table[index];
                return in_sequence ? entry & kBusyNibble : (entry >> kBusyNibbleBits) & kBusyNibble;
            }
        }

        return code_scan != nullptr && window != 0 ? code_scan(code_context, pc, window) : 0;
    }

    // Uncached, the fetch needs another line. Nothing in a folded loop over two lines, and less what a mult or divide
    // has overlapped.
    [[gnu::noinline]] uint32_t uncached_fetch_miss(uint32_t pc) {
        const uint32_t line = flash_line_of(pc);
        state.buffer_lines[page_buffer_of(pc)] = line;
        if (cfg.uncached_fold && state.loop_line != 0 && line + 1 - state.loop_line <= 1) {
            return 0;
        }

        state.flash_fetch_off_page++;
        uint32_t overlapped = 0;
        if (cfg.uncached_fold && state.overlap_line + 1 == line) {
            overlapped = std::min(state.overlap, cfg.flash_ws);
            state.overlap = 0;
        }

        return cfg.flash_ws - overlapped;
    }

    // line_buffer() without a branch, for a fill, where it could not be predicted.
    [[gnu::always_inline]] inline uint32_t line_buffer_unpredicted(uint32_t a, bool fetch) {
        const uint32_t line = a >> line_shift_;
        const uint32_t buffer = (a >> cfg.flash_bank_bit) & 1;
        const uint32_t other = state.buffer_lines[buffer] != line ? 1 : 0;
        state.buffer_lines[buffer] = line;
        (fetch ? state.flash_fetch_off_page : state.flash_data_off_page) += other;
        return other * cfg.flash_ws;
    }

    // The flash's line buffer, which reads the line of `a` if it holds another.
    [[gnu::always_inline]] inline uint32_t line_buffer(uint32_t a, bool fetch) {
        const uint32_t line = a >> line_shift_;
        const uint32_t buffer = (a >> cfg.flash_bank_bit) & 1;
        if (state.buffer_lines[buffer] == line) [[likely]] {
            return 0;
        }

        state.buffer_lines[buffer] = line;
        (fetch ? state.flash_fetch_off_page : state.flash_data_off_page)++;
        return cfg.flash_ws;
    }

    // The line of `address` in presence_, or no_line_.
    uint32_t presence_slot(uint32_t address) const {
        const uint32_t line = address >> cache::kLineShift;
        if (line < flash_lines_) {
            return line;
        }

        const uint32_t ram = address - cfg.ram_lo;
        return ram < cfg.ram_hi - cfg.ram_lo ? flash_lines_ + (ram >> cache::kLineShift) : no_line_;
    }

    uint32_t line_shift_ = 5;
    uint32_t fetch_last_ = 0;       // the wait of the current instruction's fetch
    bool resume_ = false;           // the current instruction is a return that resumes()
    bool periph_read_now_ = false;  // ... a peripheral read that pays no recovery
    bool literal_hit_ = false;      // ... a read of a literal in the flash that hit
    // A byte for each line of the flash, then of the RAM, with a bit for each way that holds it; the last is no line's.
    std::vector<uint8_t> presence_;
    uint32_t flash_lines_ = 0;
    uint32_t no_line_ = 0;
    // For each tag word, the byte of presence_ that has its way's bit.
    std::array<uint32_t, cache::kTagCount> tag_presence_{};
};

namespace cost_detail {

inline constexpr std::array<uint8_t, size_t(Op::Count_)> kBaseCycles = [] {
    std::array<uint8_t, size_t(Op::Count_)> cycles{};

    for (size_t op = 0; op < cycles.size(); op++) {
        cycles[op] = CostModel::base_of(Op(op));
    }

    return cycles;
}();

}  // namespace cost_detail

constexpr uint8_t CostModel::base(Op op) {
    return cost_detail::kBaseCycles[static_cast<size_t>(op)];
}

}  // namespace sim::mcore
