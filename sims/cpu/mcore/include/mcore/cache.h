// The cache's registers in the core's own space, and the rest of that space. The cache's state and what it costs are
// the cost model's (mcore/cost.h). All of this was measured on a unit.
//
//   +0x0000  control, one word repeated over 4 KB. Bit 0 enables the cache; bit 1 written invalidates every line, and
//            reads 0; with bit 2 clear a cached data access takes a cycle more. Bits 11:8 are the ways that fetches may
//            use, 15:12 those of data. Bit 30 reads 1. The others are kept.
//   +0x1000  the state of the lines. A write has no effect, and a read gives the word that the bus had last.
//   +0x2000  the tags, a word at set * 4 + way: bits 31:10 of the address, in bit 0 that the line is valid. Again at
//            +0x3000.
//   +0x4000  the data: way * 0x1000 + set * 16 + the byte in the line
//   +0x8000  nothing: reads as the lines' state does
//
// Tags and data read and write as memory, whatever the cache is doing. A line with data written here is "planted":
// while its tag is valid, a cached read of its address gives those bytes. The cache writes through, so any other valid
// line is what the memory has.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "mcore/device.h"

namespace sim::mcore {

class CacheController final : public Device {
   public:
    static constexpr uint32_t kBase = 0xFFF8'0000;
    static constexpr uint32_t kSize = 0x1'0000;
    static constexpr uint32_t kLineState = 0x1000;
    static constexpr uint32_t kTags = 0x2000;
    static constexpr uint32_t kData = 0x4000;
    static constexpr uint32_t kDataEnd = 0x8000;
    // What reads where there is no register, if the bus's last word was not memory.
    static constexpr uint32_t kNoWord = 0x0F56'E00D;

    static constexpr DeviceRegister kRegisters[] = {
        {"CONTROL", 0, 4},
        {"TAG", kTags, 4, 1024, 4},
    };

    CacheController() : Device("cache") {
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    // The cache is off; what it holds stays.
    void reset() override;
    // The machine saves it, with the cost model.
    void save(std::vector<uint8_t>&) const override {
    }
    void load(const uint8_t*&) override {
    }
    std::span<const DeviceRegister> registers() const override {
        return kRegisters;
    }

   private:
    uint8_t read_byte(uint32_t offset) const;
    bool write_byte(uint32_t offset, uint8_t value);  // whether it can change what a cached read gives
    uint8_t data_byte(uint32_t offset) const;
};

// The core's space above the cache. It has no registers and yet no transfer error: a read gives the word that the bus
// had last, and a write has no effect.
class CoreSpaceTail final : public Device {
   public:
    static constexpr uint32_t kBase = CacheController::kBase + CacheController::kSize;
    static constexpr uint32_t kSize = 0u - kBase;

    CoreSpaceTail() : Device("corespace") {
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
};

}  // namespace sim::mcore
