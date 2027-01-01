#include "mcore/memory_map.h"

#include <algorithm>
#include <utility>

namespace sim::mcore {

constinit const MemoryMap::Entry MemoryMap::kNothing{};

namespace {

// Byte `i` of a value, from its most significant one.
constexpr uint8_t byte_of(uint32_t value, unsigned size, unsigned i) {
    return uint8_t(value >> (8 * (size - 1 - i)));
}

constexpr uint64_t end_of(const MemoryMap::Region& region) {
    return uint64_t{region.base} + region.size;
}

// A misaligned access can run out of the region it starts in, and is then made byte by byte.
bool runs_past(const MemoryMap::Region& region, uint32_t address, unsigned size) {
    return address - region.base + size > region.size;
}

}  // namespace

MemoryMap::MemoryMap() : blocks_(1u << (32 - kBlockBits)) {
}

MemoryMap::Entry& MemoryMap::entry_for_map(uint32_t address) {
    std::unique_ptr<Block>& block = blocks_[address >> kBlockBits];
    if (!block) {
        block = std::make_unique<Block>();
    }
    return (*block)[(address >> kPageBits) & (kBlockPages - 1)];
}

void MemoryMap::add(std::unique_ptr<Region> region) {
    generation_++;
    Region& r = *region;
    for (uint64_t at = r.base & ~uint64_t{kPageSize - 1}; at < end_of(r); at += kPageSize) {
        Entry& page = entry_for_map(uint32_t(at));
        page = {};
        // A page that is not all its own goes the slow way, which looks for the region by address.
        if (at < r.base || at + kPageSize > end_of(r)) {
            continue;
        }
        if (r.kind == Region::Kind::Device) {
            page.device = r.device.get();
            page.device_base = r.base;
        } else {
            page.read = r.bytes.data() + (at - r.base);
            page.write = r.kind == Region::Kind::Ram ? page.read : nullptr;
        }
    }
    regions_.push_back(std::move(region));
}

void MemoryMap::add_ram(uint32_t base, uint32_t size, std::string name) {
    add(std::make_unique<Region>(Region{.kind = Region::Kind::Ram,
                                        .base = base,
                                        .size = size,
                                        .name = std::move(name),
                                        .bytes = std::vector<uint8_t>(size)}));
}

void MemoryMap::add_rom(uint32_t base, std::vector<uint8_t> bytes, std::string name) {
    const uint32_t size = uint32_t(bytes.size());
    add(std::make_unique<Region>(Region{
        .kind = Region::Kind::Rom, .base = base, .size = size, .name = std::move(name), .bytes = std::move(bytes)}));
}

void MemoryMap::add_device(uint32_t base, uint32_t size, std::unique_ptr<BusTarget> device) {
    std::string name(device->name());
    add(std::make_unique<Region>(Region{.kind = Region::Kind::Device,
                                        .base = base,
                                        .size = size,
                                        .name = std::move(name),
                                        .device = std::move(device)}));
}

MemoryMap::Region* MemoryMap::region_of(uint32_t address) const {
    const auto found = std::find_if(regions_.rbegin(), regions_.rend(),
                                    [=](const auto& region) { return address - region->base < region->size; });
    return found == regions_.rend() ? nullptr : found->get();
}

BusTarget* MemoryMap::device_at(uint32_t address) {
    const Region* const region = region_of(address);
    return region != nullptr ? region->device.get() : nullptr;
}

uint32_t MemoryMap::read_slow(uint32_t address, unsigned size) {
    const Region* const region = region_of(address);
    if (region == nullptr) {
        return ~0u >> (32 - 8 * size);
    }
    uint32_t value = 0;
    if (runs_past(*region, address, size)) {
        for (unsigned i = 0; i < size; i++) {
            value = (value << 8) | read(address + i, 1);
        }
        return value;
    }
    if (region->kind == Region::Kind::Device) {
        return region->device->read(address - region->base, size);
    }
    for (unsigned i = 0; i < size; i++) {
        value = (value << 8) | region->bytes[address - region->base + i];
    }
    return value;
}

void MemoryMap::write_slow(uint32_t address, unsigned size, uint32_t value) {
    Region* const region = region_of(address);
    if (region == nullptr) {
        return;
    }
    if (runs_past(*region, address, size)) {
        for (unsigned i = 0; i < size; i++) {
            write(address + i, 1, byte_of(value, size, i));
        }
        return;
    }
    switch (region->kind) {
        case Region::Kind::Device:
            region->device->write(address - region->base, size, value);
            return;
        case Region::Kind::Ram:
            for (unsigned i = 0; i < size; i++) {
                region->bytes[address - region->base + i] = byte_of(value, size, i);
            }
            // (it can cross into the next page)
            if (on_code_write && (is_code_page(address) || is_code_page(address + size - 1))) {
                on_code_write(address, size);
            }
            return;
        case Region::Kind::Rom:
            if (flash_write_port_ != nullptr && flash_write_port_->takes_writes()) {
                flash_write_port_->array_write(address, size, value);
            }
            return;
    }
}

MemoryMap::Reach MemoryMap::reach(uint32_t address, unsigned size, bool write) const {
    const Region* const first = region_of(address);
    bool straddles = false;
    bool into_flash = false;
    for (unsigned i = 0; i < size; i++) {
        const Region* const region = region_of(address + i);
        if (region == nullptr) {
            return Reach::Unmapped;
        }
        straddles = straddles || region != first;
        into_flash = into_flash || region->kind == Region::Kind::Rom;
    }
    // (one that only ends in the flash is refused as a whole too)
    const bool taken = flash_write_port_ != nullptr && flash_write_port_->takes_writes();
    if (write && into_flash && !taken) {
        return Reach::RomWrite;
    }
    if (straddles) {
        return Reach::Straddle;
    }
    return write && into_flash ? Reach::FlashWrite : Reach::Plain;
}

std::vector<uint8_t> MemoryMap::unmapped_pages() const {
    std::vector<uint8_t> pages(kProtectionPages, 1);
    for (const auto& region : regions_) {
        const uint64_t first = (uint64_t{region->base} + (1u << kProtectionPageBits) - 1) >> kProtectionPageBits;
        const uint64_t end = end_of(*region) >> kProtectionPageBits;
        for (uint64_t page = first; page < end; page++) {
            pages[page] = 0;
        }
    }
    return pages;
}

std::vector<uint8_t> MemoryMap::rom_pages() const {
    std::vector<uint8_t> pages(kProtectionPages, 0);
    for (const auto& region : regions_) {
        if (region->kind == Region::Kind::Rom) {
            const uint64_t end = (end_of(*region) + (1u << kProtectionPageBits) - 1) >> kProtectionPageBits;
            for (uint64_t page = region->base >> kProtectionPageBits; page < end; page++) {
                pages[page] = 1;
            }
        }
    }
    return pages;
}

std::optional<uint32_t> MemoryMap::first_unmapped(uint32_t address, uint32_t size) const {
    for (uint32_t i = 0; i < size; i++) {
        if (region_of(address + i) == nullptr) {
            return address + i;
        }
    }
    return std::nullopt;
}

MemoryMap::Region* MemoryMap::rom_at(uint32_t base) {
    for (const auto& region : regions_) {
        if (region->kind == Region::Kind::Rom && region->base == base) {
            return region.get();
        }
    }
    return nullptr;
}

MemoryMap::Region* MemoryMap::largest_ram() {
    Region* largest = nullptr;
    for (const auto& region : regions_) {
        if (region->kind == Region::Kind::Ram && (largest == nullptr || region->size > largest->size)) {
            largest = region.get();
        }
    }
    return largest;
}

bool MemoryMap::is_code_page(uint32_t address) const {
    return std::ranges::binary_search(code_pages_, address >> kPageBits);
}

void MemoryMap::watch_code_page(uint32_t address) {
    const uint32_t page = address >> kPageBits;
    const auto at = std::ranges::lower_bound(code_pages_, page);
    if (at != code_pages_.end() && *at == page) {
        return;
    }
    code_pages_.insert(at, page);
    entry_for_map(address).write = nullptr;
}

void MemoryMap::report(BadAccessKind kind, BadAccessReaction reaction, uint32_t address, unsigned size, bool write,
                       std::string_view where) {
    bad_accesses.report({.kind = kind,
                         .reaction = reaction,
                         .write = write,
                         .size = uint8_t(size),
                         .pc = access_pc != nullptr ? *access_pc : 0,
                         .address = address,
                         .where = where});
}

void MemoryMap::save(std::vector<uint8_t>& out) const {
    for (const auto& region : regions_) {
        if (region->kind == Region::Kind::Ram) {
            out.insert(out.end(), region->bytes.begin(), region->bytes.end());
        }
    }
}

void MemoryMap::load(const uint8_t*& in) {
    for (const auto& region : regions_) {
        if (region->kind == Region::Kind::Ram) {
            std::copy_n(in, region->size, region->bytes.begin());
            in += region->size;
        }
    }
}

}  // namespace sim::mcore
