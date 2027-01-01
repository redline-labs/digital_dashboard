// The memory protection unit of the SC560002, in the core's own space. No manual of it is at hand: what is here was
// measured on a unit, unless it says otherwise.
//
//   +0x000  control: bit 0 enables it, bits 12:8 are the current protection domain, bit 7 is kept and its meaning not
//           known. Bit 3 written clears bit 16 of +0x008. The others read 0.
//   +0x004  status, read-only: the last access error, a transfer error too, and also while the unit is off. Bit 12
//           supervisor, 11 a read, 10 a write, 8 a fetch, 2:0 the cause (AccessCause). 0 after a reset.
//   +0x008  bits 5:0 the region that refused an access last, bit 16 set with it, and cleared by a user's access to the
//           core's space. Bits 13:8 count while the unit is on, which is not modelled, and 29:24 only store.
//   +0x00C  the address last refused, not by a transfer error; for a fetch, that of the word after.
//   +0x010, +0x014  only store
//   +0x018, +0x01C  one register: the page (1 KB) of the address last refused, but for the core's space
//   +0x020, +0x030  what the port last read or was given
//   +0x024  the port to the two words of the region in bits 5:0 of +0x008: it reads word 1 with bits 1:0 of word 0, and
//           leaves that in +0x020 and the rest of word 0 in +0x018. A write stores both, word 0 from +0x018.
//           +0x034 reads the same, +0x028 and +0x038 region 0's, +0x02C and +0x03C the region's while bit 16 of +0x008
//           is set, else region 0's.
//   +0x200  32 regions of two words, then 64 words that only store
//
// The registers below +0x200 repeat every 64 bytes, and all of them every 1 KB through the window. A write of a byte or
// halfword sets the whole register: what is written in its lanes, 0 in the others, but the low byte of what is written
// always in bits 7:0.
//
// A region's word 0 has its base, in bits 9:8 its size, in bits 6:2 its domain and in bit 0 that it is valid; word 1
// its permissions: bit 4 read, 3 write, 2 execute, and 6 that the core waits for its stores there. They are the same
// for users and supervisors. A region compares bits 31:20 of an address with its base, bits 19:12 too if bit 0 of the
// size is set, and bits 11:10 if bit 1 is: sizes 0, 1 and 3 are 1 MB, 4 KB and 1 KB, and size 2 is 256 pieces of 1 KB
// of the megabyte. Domain 0 applies always, another only while it is the current one (assumed).
//
// The bus has 29 bits. An address above them is in no region (assumed), but for the core's own space, which is for
// supervisors only and has no regions. An access that two regions have is refused whatever they permit.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "mcore/machine.h"

namespace sim::mcore {

class Mpu final : public Device {
   public:
    static constexpr uint32_t kBase = 0xFFF0'0000;
    static constexpr uint32_t kSize = 0x8'0000;
    static constexpr uint32_t kCoreSpace = 0xFFF0'0000;  // from here on
    static constexpr uint32_t kBusEnd = 0x2000'0000;
    static constexpr uint32_t kRegions = 32;

    static constexpr DeviceRegister kRegisters[] = {
        {"CONTROL", 0x000, 4},
        {"STATUS", 0x004, 4},
        {"REGION_W0", 0x200, 4, kRegions, 8},
        {"REGION_W1", 0x204, 4, kRegions, 8},
    };

    Mpu() : Device("mpu"), permissions_(MemoryMap::kProtectionPages) {
    }

    bool enabled() const {
        return (control_ & kEnable) != 0;
    }
    uint32_t status() const {
        return status_;
    }
    // Why an access (one of access::) is refused, or None.
    AccessCause check(uint32_t address, uint8_t kind, bool supervisor) const;
    // By protection page: the access:: bits that the regions of domain 0 permit there.
    std::span<const uint8_t> permissions() const {
        return permissions_;
    }
    bool stores_wait(uint32_t address) const;
    // Of the regions and, if it matters, the domain. Never 0.
    uint64_t fingerprint() const;
    // An access error is taken: what the status and the other registers have of it. `cause` None: a transfer error.
    void record(AccessCause cause, uint32_t address, uint8_t kind, bool supervisor);

    struct Region {
        uint32_t base;  // the bits that are compared
        uint32_t mask;  // which those are
        uint8_t permissions;
        uint8_t domain;
        bool stores_wait;
        uint32_t index;

        bool has(uint32_t address) const {
            return (address & mask) == base;
        }
    };
    std::vector<Region> regions() const;  // the valid ones

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    std::span<const DeviceRegister> registers() const override {
        return kRegisters;
    }

   private:
    static constexpr uint32_t kEnable = 1;

    uint32_t domain() const {
        return (control_ >> 8) & 0x1F;
    }
    uint32_t read_register(uint32_t offset);
    void write_register(uint32_t offset, uint32_t value);
    uint32_t read_port(uint32_t offset);
    void write_port(uint32_t value);
    // Two for each of the 32 regions, then the 64 that only store.
    static constexpr uint32_t kWords = 128;
    void set_word(uint32_t index, uint32_t value);
    void rebuild();
    void changed();

    uint32_t control_ = 0;
    uint32_t status_ = 0;
    uint32_t selected_ = 0;            // +0x008
    uint32_t refused_address_ = 0;     // +0x00C
    std::array<uint32_t, 2> spare_{};  // +0x010, +0x014
    uint32_t page_ = 0;                // +0x018
    uint32_t port_ = 0;                // +0x020
    std::array<uint32_t, kWords> words_{};
    std::vector<uint8_t> permissions_;
    std::vector<std::pair<uint32_t, uint32_t>> filled_;  // pages of permissions_ that are set
    bool has_domains_ = false;                           // a region has one other than 0
};

}  // namespace sim::mcore
