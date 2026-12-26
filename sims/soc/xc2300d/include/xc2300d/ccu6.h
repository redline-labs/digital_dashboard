// A CCU6 unit: timer T12 with its three compare channels and T13 with one, in edge-aligned timer mode, with shadow
// registers, single shot, and the compare and period interrupts. PWM is not made as edges: a board asks for the duty.
//
// Capture, centre-aligned counting, Hall and multi-channel modes, the trap input and the dead time are not modelled; the
// ones that would change what the firmware sees are model gaps.
#pragma once

#include <array>
#include <optional>

#include "c166/machine.h"

namespace sim::xc2300d {

class Ccu6 final : public c166::Device {
   public:
    Ccu6(std::string name, uint32_t base, unsigned first_node);

    // The part of the time T12 is at or past the channel's (0 to 2) compare value: how long its state bit is 1.
    double duty(size_t channel) const;
    // The same for T13's channel.
    double duty13() const;
    // T12 periods a second; 0 while it is stopped.
    double frequency() const;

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
        uint64_t base = 0;  // when the count became `value`
        uint32_t prescaler = 0;  // a count is 2^this cycles
        uint16_t value = 0;
        uint16_t period = 0;  // the values in use; the registers written are their shadows
        std::array<uint16_t, 3> compare{};
        uint16_t period_shadow = 0;
        bool running = false;
        bool transfer = false;  // STE: take the shadows at the end of the period
        bool single_shot = false;
        std::array<uint8_t, 5> unused{};  // (common/snapshot_io.h)

        uint32_t length() const {
            return uint32_t(value > period ? 0xFFFF : period) + 1;
        }
    };
    uint16_t at(uint32_t offset) const {
        return reg(base_ + offset);
    }
    size_t channels(size_t timer) const {
        return timer == 0 ? 3 : 1;
    }
    unsigned compare_flag(size_t timer, size_t channel) const;
    unsigned period_flag(size_t timer) const {
        return timer == 0 ? 7 : 9;
    }
    bool compares(size_t timer, size_t channel) const;
    void take_shadows(size_t timer);
    void advance(size_t timer, uint64_t now);
    void raise(unsigned flag);
    void schedule();
    uint64_t next_of(size_t timer) const;
    void publish();  // the registers that show the timers' state
    void write_run(uint16_t value);

    uint32_t base_;
    unsigned first_node_;
    std::array<Timer, 2> timers_{};  // T12, T13
    std::array<uint64_t, 2> next_{kNever, kNever};  // by timer
};

}  // namespace sim::xc2300d
