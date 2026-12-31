// The 64 KB the CPU sees: which bytes are RAM, flash, a device register or nothing, and the storage of the plain ones.
//
// Flash that is behind a page window is copied in when the page is turned (soc: the MMC), so an access is one look at a
// tag and one at a byte. The JIT's code does the same from one base register, which is why both arrays are in one struct.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace sim::hcs12 {

// A register window's owner. The offset is the device's own.
class Device {
   public:
    virtual ~Device() = default;
    virtual uint8_t read(uint16_t offset) = 0;
    virtual void write(uint16_t offset, uint8_t value) = 0;
};

// In this order: the JIT tests a tag for "RAM" by 0 and for "reads as storage" by the bits above the lowest.
enum class Region : uint8_t {
    Ram = 0,
    Flash = 1,     // reads as storage; a write is the machine's to refuse
    Device = 2,
    Unmapped = 4,  // no memory: the machine resets
};

struct FlatMemory {
    static constexpr size_t kSize = 65536;
    // The JIT's code looks a tag up by index register plus offset without wrapping the sum to 16 bits: a sum outside the
    // 64 KB finds a tag of nothing there, and the access goes the slow way round.
    static constexpr size_t kBelow = 4096;
    static constexpr size_t kAbove = kSize + 64;

    alignas(64) std::array<uint8_t, kSize> bytes{};
    // The JIT's, while its code runs
    uint8_t half_carry = 0;   // H in bit 4
    uint8_t attention = 0;    // an access to a device wants the engine's loop to look, once the instruction is done
    uint16_t passed = 0;      // what such an access is to write

    FlatMemory() {
        padded_.fill(Region::Unmapped);
    }
    Region tag(uint32_t address) const {
        return padded_[kBelow + address];
    }
    bool is_ram(uint32_t address, unsigned size) const {
        static_assert(uint8_t(Region::Ram) == 0);
        uint8_t all = 0;
        for (unsigned k = 0; k < size; k++) {
            all |= uint8_t(tag(address + k));
        }
        return all == 0;
    }
    void set_tags(uint32_t base, uint32_t size, Region region) {
        if (base + size > kSize) {
            throw std::logic_error("hcs12: a region past $FFFF");
        }
        for (uint32_t k = 0; k < size; k++) {
            padded_[kBelow + base + k] = region;
        }
    }
    // from `bytes`
    static size_t tags_offset() {
        return offsetof(FlatMemory, padded_) + kBelow;
    }

    std::array<Region, kBelow + kSize + kAbove> padded_;  // (public only for offsetof)
};

class MemoryMap {
   public:
    struct Slot {
        Device* device = nullptr;
        uint16_t base = 0;    // the window's first address
        uint16_t offset = 0;  // the device offset of that address
    };

    FlatMemory flat;

    void add_ram(uint16_t base, uint32_t size) {
        flat.set_tags(base, size, Region::Ram);
    }
    // Flash reads as erased until it is filled.
    void add_flash(uint16_t base, uint32_t size) {
        flat.set_tags(base, size, Region::Flash);
        for (uint32_t k = 0; k < size; k++) {
            flat.bytes[base + k] = 0xFF;
        }
    }
    // `device` (not owned) answers [base, base + size) at offsets offset.. upward.
    void add_device(uint16_t base, uint32_t size, Device& device, uint16_t offset = 0) {
        flat.set_tags(base, size, Region::Device);
        if (slots_.size() < size_t{base} + size) {
            slots_.resize(size_t{base} + size);
        }
        for (uint32_t k = 0; k < size; k++) {
            slots_[base + k] = {&device, base, offset};
        }
    }

    [[gnu::always_inline]] Region region(uint16_t addr) const {
        return flat.tag(addr);
    }
    // (of a Device region)
    const Slot& slot(uint16_t addr) const {
        return slots_[addr];
    }
    static uint16_t device_offset(const Slot& s, uint16_t addr) {
        return uint16_t(addr - s.base + s.offset);
    }

   private:
    std::vector<Slot> slots_;  // by address, as far as the devices reach
};

}  // namespace sim::hcs12
