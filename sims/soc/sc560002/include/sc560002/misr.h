// The MISR, a signature register on the bus, with which software checks its flash.
//
//   +0  CTL        bit 0: runs. Stopped, it keeps the signature.
//   +4  SIGNATURE  any write clears it
//   +8             reads 0
//   +C             from here on a transfer error
//
// While it runs, it takes every word that the core reads as data from the flash or the RAM, in order. Reads of bytes
// and halfwords, of registers and of instructions do not count. All measured, but for the reset, which is taken to
// clear both registers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "mcore/device.h"
#include "mcore/memory_map.h"
#include "sc560002/map.h"

namespace sim::sc560002 {

class Misr final : public mcore::Device {
   public:
    static constexpr uint32_t kPolynomial = 0x0040'0007;
    static constexpr uint32_t kSize = 0xC;  // what answers
    static constexpr uint32_t kEnd = map::kRam + map::kRamSize;  // the reads below it count

    static constexpr mcore::DeviceRegister kRegisters[] = {
        {"CTL", 0x0, 4},
        {"SIGNATURE", 0x4, 4},
    };

    static mcore::Placement placement() {
        return {.base = map::kMisr, .size = kSize};
    }

    Misr() : Device("misr") {
    }

    // The signature with one more word.
    static constexpr uint32_t step(uint32_t signature, uint32_t word) {
        return (signature << 1) ^ ((signature >> 31) != 0 ? kPolynomial : 0) ^ word;
    }
    // That of whole big-endian words, as software would have it from reading them.
    static uint32_t over(std::span<const uint8_t> bytes, uint32_t seed = 0) {
        uint32_t signature = seed;
        for (size_t at = 0; at + 4 <= bytes.size(); at += 4) {
            signature = step(signature, mcore::load_be32(&bytes[at]));
        }
        return signature;
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }

    uint32_t sig = 0;
    bool on = false;

   private:
    void listen();  // to the bus while it runs
};

}  // namespace sim::sc560002
