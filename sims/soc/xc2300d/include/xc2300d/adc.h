// The A/D converter, as a channel scan reads it: a load event starts the scan, channels convert from the highest to the
// lowest, each result goes to its result register (or waits until the one there was read), and result and scan-end
// events raise their service request line. What a channel measures is a 12-bit count the board sets.
//
// The queued sources, limit checking, data reduction, FIFOs, triggers and channel events are model gaps.
#pragma once

#include <array>

#include "c166/machine.h"

namespace sim::xc2300d {

inline constexpr size_t kAdcChannels = 22;

class Adc final : public c166::Device {
   public:
    Adc();

    // 0 to 4095 of the reference.
    void set_input(size_t channel, uint16_t counts) {
        inputs_.at(channel) = counts > 0xFFF ? uint16_t{0xFFF} : counts;
    }
    uint16_t input(size_t channel) const {
        return inputs_.at(channel);
    }
    uint64_t conversions() const {
        return conversions_;
    }

    uint64_t next_event() const override {
        return done_;
    }
    void sync(uint64_t now) override;
    void attach(c166::Machine& machine) override;
    void reset() override;
    uint16_t read(uint32_t address) override;
    uint16_t peek(uint32_t address) override;
    void write(uint32_t address, uint16_t value, uint16_t mask) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint16_t channel_control(size_t channel) const;
    void load_scan();
    void start(uint64_t now);  // the next channel, if one waits and its result has somewhere to go
    void event(unsigned flag);
    uint64_t conversion_cycles() const;

    std::array<uint16_t, kAdcChannels> inputs_{};
    std::array<uint16_t, 8> results_{};  // with the channel number
    uint8_t valid_ = 0;
    uint32_t pending_ = 0;
    int32_t converting_ = -1;
    uint64_t done_ = kNever;
    uint64_t conversions_ = 0;
};

}  // namespace sim::xc2300d
