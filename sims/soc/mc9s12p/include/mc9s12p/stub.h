// A module nothing here uses yet (SCI, SPI, PWM, the debug module): its registers are storage, and the first write to
// each that asks for something is logged as a model gap.
#pragma once

#include <cstdint>
#include <vector>

#include "hcs12/periph.h"

namespace sim::mc9s12p {

class Stub final : public hcs12::Periph {
   public:
    Stub(std::string name, uint16_t base, std::vector<uint8_t> reset_values)
        : hcs12::Periph(std::move(name)), base_(base), regs_(reset_values), reset_(std::move(reset_values)) {
    }

    void reset() override {
        regs_ = reset_;
    }
    uint8_t read(uint16_t offset) override {
        return offset < regs_.size() ? regs_[offset] : uint8_t{0};
    }
    void write(uint16_t offset, uint8_t value) override;
    void save(std::vector<uint8_t>& out) const override {
        out.insert(out.end(), regs_.begin(), regs_.end());
    }
    void load(const uint8_t*& in) override {
        for (uint8_t& r : regs_) {
            r = *in++;
        }
    }

   private:
    uint16_t base_;
    std::vector<uint8_t> regs_;
    std::vector<uint8_t> reset_;
};

}  // namespace sim::mc9s12p
