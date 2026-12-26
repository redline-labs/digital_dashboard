// How a run of a core ends, and the accesses that can end it: the same for every core, so that a debugger target, a
// test or an engine check reads one vocabulary.
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace sim::common {

// Why a core returned. A stop is a value, never an exception. No core gives all of them.
enum class StopKind : uint8_t {
    None,       // (internal: the instruction completed)
    Limit,      // the cycle limit was reached (the quantum ended)
    Sleep,      // it waits for an interrupt or an event: SLEEP, IDLE, WAIT, WFI, MSR[WE] (pc is past the instruction)
    StopMode,   // hc08 STOP: the clocks stop with it, until a stop-mode interrupt (pc is past it)
    Illegal,    // an instruction the core does not have or the model does not, or none at all (pc at it)
    Watch,      // a watched pc was reached (pc at it, not executed)
    Break,      // a data watch fired, a vector was caught or a break was requested: stopped after the instruction
    Exit,       // request_exit(): the run was asked to end
    Yield,      // the core lets the others run (armv7: a failed STREX, YIELD): the machine's interleave, not a stop
    Checkstop,  // e200: an interrupt it cannot take (a machine check with MSR[ME] clear): the part stops
};

struct Stop {
    StopKind kind = StopKind::None;
    uint32_t pc = 0;  // as the core counts it: an AVR's is in words
    uint32_t detail = 0;
};

struct DataWatch {
    uint64_t begin = 0;
    uint64_t end = 0;  // exclusive, and wide enough to be past any core's last address
    bool on_read = false;
    bool on_write = true;
    // For each byte accessed; true stops the run after the instruction.
    std::function<bool(uint64_t address, uint8_t value, bool write)> fn;

    constexpr bool covers(uint64_t address, bool write) const {
        return address >= begin && address < end && (write ? on_write : on_read);
    }
    constexpr bool overlaps(uint64_t first, uint64_t past) const {
        return begin < past && end > first;
    }
};

// A machine's data watches. Its engines ask empty() on every access, and the rest only when it is not.
class DataWatches {
   public:
    [[gnu::always_inline]] bool empty() const {
        return watches_.empty();
    }
    int add(DataWatch watch) {
        watches_.emplace_back(next_, std::move(watch));
        return next_++;
    }
    void remove(int id) {
        std::erase_if(watches_, [id](const auto& entry) { return entry.first == id; });
    }
    // Tells those that cover it. True: one asks for a stop.
    bool accessed(uint64_t address, uint8_t value, bool write) const {
        bool stop = false;
        for (const auto& [id, watch] : watches_) {
            if (watch.covers(address, write) && watch.fn && watch.fn(address, value, write)) {
                stop = true;
            }
        }
        return stop;
    }
    // Whether any reaches into [first, past), for an engine that keeps watched pages out of its fast path.
    bool overlap(uint64_t first, uint64_t past) const {
        return std::ranges::any_of(watches_, [&](const auto& entry) { return entry.second.overlaps(first, past); });
    }

   private:
    std::vector<std::pair<int, DataWatch>> watches_;
    int next_ = 1;
};

}  // namespace sim::common
