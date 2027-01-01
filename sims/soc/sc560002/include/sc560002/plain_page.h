// Registers whose function is not known, or not modelled: bytes that keep what is written. The first write that
// changes one is logged as a model gap.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "mcore/device.h"

namespace sim::sc560002 {

class PlainPage : public mcore::Device {
   public:
    PlainPage(std::string name, uint32_t size, uint8_t fill = 0);

    // What is there when the chip is built. A reset puts back what the first reset found.
    void set_bytes(uint32_t offset, std::span<const uint8_t> bytes);
    // A read of the byte at `offset` has the bits of `set` as 1, and then those of `clear` as 0.
    void force_bits(uint32_t offset, uint8_t set, uint8_t clear = 0);

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   protected:
    mcore::RegisterBytes bytes_;

   private:
    struct ForcedBits {
        uint32_t offset;
        uint8_t set;
        uint8_t clear;
    };
    std::vector<ForcedBits> forced_;
    std::vector<uint8_t> after_reset_;  // empty until the first reset
};

}  // namespace sim::sc560002
