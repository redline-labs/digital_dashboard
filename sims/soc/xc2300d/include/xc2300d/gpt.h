// The general purpose timer unit GPT1, in timer mode: T2, T3 and T4 count the prescaled system clock up or down and
// raise their node when they wrap. The other modes (counter, gated, incremental, reload, capture) and the timers of GPT2
// running are model gaps.
#pragma once

#include <array>

#include "c166/machine.h"

namespace sim::xc2300d {

class Gpt final : public c166::Device {
   public:
    Gpt();

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void attach(c166::Machine& machine) override;
    void reset() override;
    uint16_t read(uint32_t address) override;
    uint16_t peek(uint32_t address) override;
    void write(uint32_t address, uint16_t value, uint16_t mask) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Timer {
        uint64_t base = 0;  // when the count was `value`
        uint64_t wraps = kNever;
        uint32_t step = 0;  // cycles a count takes; 0: stopped
        uint16_t value = 0;
        bool down = false;
        uint8_t unused = 0;  // (common/snapshot_io.h)
    };
    static uint16_t count(const Timer& t, uint64_t now);
    static void schedule(Timer& t);
    void control(size_t index, uint64_t now);

    std::array<Timer, 3> timers_{};  // T2, T3, T4
};

}  // namespace sim::xc2300d
