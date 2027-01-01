// What the cost model asks about the code around an instruction: which of the words in a cache line access data, where
// the first change of flow is and where it leads. The answers for a line's fill are worked out once for each address of
// the code view and kept until the code there changes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "mcore/cost.h"
#include "mcore/memory_map.h"

namespace sim::mcore {

class CodeScan {
   public:
    // `code` is the code view, from address 0; elsewhere the code is in `memory`. `cost` asks from now on.
    CodeScan(const std::vector<uint8_t>& code, const MemoryMap& memory, CostModel& cost);
    CodeScan(const CodeScan&) = delete;
    CodeScan& operator=(const CodeScan&) = delete;

    // There is a new code view.
    void reset();
    // [address, end) of it has changed.
    void forget(uint32_t address, uint32_t end);

   private:
    static constexpr uint32_t kLineBytes = cache::kLineBytes;  // what is asked reaches no further than the line
    static constexpr size_t kMaxPlans = CostModel::kPlanUnread;
    static constexpr uint32_t kUnkept = 1u << 31;  // in a plan: its busy waits do not fit their bits

    static uint32_t fill_busy(const void* context, uint32_t pc, uint32_t window);
    static bool accesses_data(const void* context, uint32_t from, uint32_t to);
    static uint32_t read_neighbours(const void* context, uint32_t first, uint32_t second);
    static uint32_t alu_dest(const void* context, uint32_t pc);
    static bool reads(const void* context, uint32_t pc, uint32_t reg);
    static bool loops_back(const void* context, uint32_t pc, uint32_t line_bytes);
    static uint32_t first_flow(const void* context, uint32_t pc);

    const uint8_t* bytes_at(uint32_t address) const {
        return uint64_t{address} + 2 <= code_.size() ? &code_[address] : memory_.direct_read_byte(address);
    }
    uint32_t plan_of(uint32_t pc) const;
    uint32_t kept_plan(uint32_t pc);

    const std::vector<uint8_t>& code_;
    const MemoryMap& memory_;
    CostModel& cost_;
    std::vector<uint16_t> plan_at_;  // by halfword: an index into plans_, or CostModel::kPlanUnread
    std::vector<uint32_t> plans_;    // the different ones
    std::unordered_map<uint32_t, uint16_t> index_of_;
};

}  // namespace sim::mcore
