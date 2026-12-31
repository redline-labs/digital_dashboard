// The timer (TIM16B8CV2, $0040-$006F): a 16-bit counter on the prescaled bus clock, eight channels that compare or
// capture, the counter's reset by channel 7, and the overflow.
//
// The counter is not stepped: its value at any time follows from when it was last set. Only a match whose interrupt is
// enabled is an event; the other flags are worked out when somebody looks. The compare outputs, the pulse accumulator
// and toggle-on-overflow are storage.
#pragma once

#include <array>
#include <cstdint>

#include "common/irq_line.h"
#include "hcs12/periph.h"

namespace sim::mc9s12p {

class Tim final : public hcs12::Periph {
   public:
    static constexpr size_t kChannels = 8;

    Tim() : hcs12::Periph("tim", common::Timing::Timed) {
    }

    std::array<common::IrqLine, kChannels> channel_irq;
    common::IrqLine overflow_irq;

    // The level on a channel's pin, for a channel that captures.
    void set_input(size_t channel, bool level);

    uint64_t next_event() const override {
        return event_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t offset) override;
    uint8_t peek(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    void bus_clock_changed(uint64_t now) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    bool running() const;
    bool compares(size_t channel) const;
    uint32_t top() const;  // the counter's last value before 0
    // Counts from now until the counter is 0 again, and until a channel matches; kNever if it cannot.
    uint64_t counts_to_wrap() const;
    uint64_t counts_to_match(size_t channel) const;
    uint64_t ticks_per_count() const;
    uint64_t find_event() const;
    // After every change: the interrupt lines, and event_.
    void update(uint64_t now);

    std::array<uint8_t, 0x30> regs_{};
    std::array<uint16_t, kChannels> compare_{};
    uint16_t count_ = 0;     // the counter at base_
    uint64_t base_ = 0;
    uint64_t event_ = kNever;  // (kept, because the machine asks between any two events of the whole part)
    uint8_t inputs_ = 0;
};

}  // namespace sim::mc9s12p
