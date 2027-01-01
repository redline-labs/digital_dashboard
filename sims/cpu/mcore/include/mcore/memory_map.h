// What is at each address of the core's bus: RAM, flash and devices, found through a two-level table of 4 KB pages.
//
// Memory is read and written through a host pointer in its page's entry. A page that holds decoded code has no pointer
// to write through, so that a store there is heard of and the code dropped. Big-endian.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mcore/bad_access.h"

namespace sim::mcore {

[[gnu::always_inline]] inline uint16_t load_be16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, sizeof v);
    return std::endian::native == std::endian::little ? std::byteswap(v) : v;
}
[[gnu::always_inline]] inline uint32_t load_be32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return std::endian::native == std::endian::little ? std::byteswap(v) : v;
}
[[gnu::always_inline]] inline void store_be16(uint8_t* p, uint16_t v) {
    v = std::endian::native == std::endian::little ? std::byteswap(v) : v;
    std::memcpy(p, &v, sizeof v);
}
[[gnu::always_inline]] inline void store_be32(uint8_t* p, uint32_t v) {
    v = std::endian::native == std::endian::little ? std::byteswap(v) : v;
    std::memcpy(p, &v, sizeof v);
}

// A device where it is mapped. Offsets are from the region's base; sizes are 1, 2 or 4.
class BusTarget {
   public:
    virtual ~BusTarget() = default;
    virtual std::string_view name() const = 0;
    virtual uint32_t read(uint32_t offset, unsigned size) = 0;
    virtual void write(uint32_t offset, unsigned size, uint32_t value) = 0;
};

// The side of a flash controller that takes stores into the flash while a program or erase sequence is open.
class FlashWritePort {
   public:
    virtual bool takes_writes() const = 0;
    virtual void array_write(uint32_t address, unsigned size, uint32_t value) = 0;

   protected:
    ~FlashWritePort() = default;
};

class MemoryMap {
   public:
    static constexpr uint32_t kPageBits = 12;
    static constexpr uint32_t kPageSize = 1u << kPageBits;
    // The pages that the access rights are kept for (Machine) are smaller.
    static constexpr uint32_t kProtectionPageBits = 10;
    static constexpr size_t kProtectionPages = size_t{1} << (32 - kProtectionPageBits);

    struct Region {
        enum class Kind : uint8_t { Ram, Rom, Device };
        Kind kind;
        uint32_t base;
        uint32_t size;
        std::string name;
        std::vector<uint8_t> bytes{};  // of a memory
        std::unique_ptr<BusTarget> device{};
    };

    MemoryMap();

    // Where regions overlap, the one added last has the address.
    void add_ram(uint32_t base, uint32_t size, std::string name);
    void add_rom(uint32_t base, std::vector<uint8_t> bytes, std::string name);
    void add_device(uint32_t base, uint32_t size, std::unique_ptr<BusTarget> device);

    const std::vector<std::unique_ptr<Region>>& regions() const {
        return regions_;
    }
    Region* rom_at(uint32_t base);
    Region* largest_ram();  // the first of them
    // Goes up with every region, for whoever keeps something worked out from the map.
    uint64_t generation() const {
        return generation_;
    }

    [[gnu::always_inline]] uint32_t read(uint32_t address, unsigned size) {
        const Entry& page = entry(address);
        const uint32_t offset = address & (kPageSize - 1);
        if (page.read != nullptr && offset + size <= kPageSize) [[likely]] {
            const uint8_t* const bytes = page.read + offset;
            return size == 4 ? load_be32(bytes) : size == 2 ? load_be16(bytes) : bytes[0];
        }
        if (page.device != nullptr && offset + size <= kPageSize) {
            return page.device->read(address - page.device_base, size);
        }
        return read_slow(address, size);
    }
    [[gnu::always_inline]] void write(uint32_t address, unsigned size, uint32_t value) {
        const Entry& page = entry(address);
        const uint32_t offset = address & (kPageSize - 1);
        if (page.write != nullptr && offset + size <= kPageSize) [[likely]] {
            uint8_t* const bytes = page.write + offset;
            if (size == 4) {
                store_be32(bytes, value);
            } else if (size == 2) {
                store_be16(bytes, uint16_t(value));
            } else {
                bytes[0] = uint8_t(value);
            }
            return;
        }
        if (page.device != nullptr && offset + size <= kPageSize) {
            page.device->write(address - page.device_base, size, value);
            return;
        }
        write_slow(address, size, value);
    }
    uint16_t fetch16(uint32_t address) {
        return uint16_t(read(address, 2));
    }

    BusTarget* device_at(uint32_t address);
    bool mapped(uint32_t address, uint32_t size = 2) const {
        return !first_unmapped(address, size);
    }
    std::optional<uint32_t> first_unmapped(uint32_t address, uint32_t size) const;

    // The host's byte that a read or a write there reaches with nobody hearing of it, or null.
    const uint8_t* direct_read_byte(uint32_t address) const {
        const Entry& page = entry(address);
        return page.read != nullptr ? page.read + (address & (kPageSize - 1)) : nullptr;
    }
    const uint8_t* direct_write_byte(uint32_t address) const {
        const Entry& page = entry(address);
        return page.write != nullptr ? page.write + (address & (kPageSize - 1)) : nullptr;
    }

    // Stores into this address's page call `on_code_write` from now on.
    void watch_code_page(uint32_t address);
    std::function<void(uint32_t address, unsigned size)> on_code_write;

    // Not owned; null: there is none.
    void set_flash_write_port(FlashWritePort* port) {
        flash_write_port_ = port;
    }

    enum class Reach : uint8_t {
        Plain,       // one region
        FlashWrite,  // a store that the flash's write port takes
        RomWrite,    // a store into the flash that nothing takes
        Straddle,    // more than one region
        Unmapped,    // a byte of it is nowhere
    };
    Reach reach(uint32_t address, unsigned size, bool write) const;

    // By protection page, 1 where it is not all in one region, and where it has flash.
    std::vector<uint8_t> unmapped_pages() const;
    std::vector<uint8_t> rom_pages() const;

    BadAccessLog bad_accesses;
    const uint32_t* access_pc = nullptr;  // where the pc of the access in progress is kept
    void report(BadAccessKind kind, BadAccessReaction reaction, uint32_t address, unsigned size, bool write,
                std::string_view where);

    // The RAM's contents.
    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    struct Entry {
        uint8_t* read = nullptr;
        uint8_t* write = nullptr;
        BusTarget* device = nullptr;  // that has the whole page
        uint32_t device_base = 0;
    };
    static constexpr uint32_t kBlockBits = 20;
    static constexpr uint32_t kBlockPages = 1u << (kBlockBits - kPageBits);
    using Block = std::array<Entry, kBlockPages>;

    [[gnu::always_inline]] const Entry& entry(uint32_t address) const {
        const std::unique_ptr<Block>& block = blocks_[address >> kBlockBits];
        return block ? (*block)[(address >> kPageBits) & (kBlockPages - 1)] : kNothing;
    }
    Entry& entry_for_map(uint32_t address);
    void add(std::unique_ptr<Region> region);
    Region* region_of(uint32_t address) const;
    uint32_t read_slow(uint32_t address, unsigned size);
    void write_slow(uint32_t address, unsigned size, uint32_t value);
    bool is_code_page(uint32_t address) const;

    static const Entry kNothing;
    std::vector<std::unique_ptr<Block>> blocks_;  // a megabyte each
    std::vector<std::unique_ptr<Region>> regions_;
    FlashWritePort* flash_write_port_ = nullptr;
    std::vector<uint32_t> code_pages_;  // by number, in order
    uint64_t generation_ = 0;
};

}  // namespace sim::mcore
