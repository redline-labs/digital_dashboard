// CAPCOM2: timers T7 and T8 count the prescaled system clock up from their reload value, and channels 16 to 31 capture
// one of them at an edge of their pin. Compare modes, counter mode and staggered mode are model gaps.
#pragma once

#include <array>

#include "c166/machine.h"

namespace sim::xc2300d {

class Capcom2 final : public c166::Device {
   public:
    Capcom2();

    // An edge at the pin of a channel (16 to 31).
    void edge(unsigned channel, bool rising);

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
        uint64_t base = 0;
        uint64_t wraps = kNever;
        uint32_t step = 0;
        uint16_t value = 0;
        uint16_t unused = 0;  // (common/snapshot_io.h)
    };
    static uint16_t count(const Timer& t, uint64_t now);
    static void schedule(Timer& t);
    std::array<Timer, 2> timers_{};  // T7, T8
};

}  // namespace sim::xc2300d
