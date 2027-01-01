#include "mcore/mpu.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::mcore {

namespace {

// In permissions_ beside the access:: bits: a region has the page, more than one has.
constexpr uint8_t kCovered = 0x80;
constexpr uint8_t kMultiple = 0x40;

// Offsets below kRegionWords, within the 64 bytes that repeat there.
constexpr uint32_t kControl = 0x00;
constexpr uint32_t kStatus = 0x04;
constexpr uint32_t kSelected = 0x08;
constexpr uint32_t kAddress = 0x0C;
constexpr uint32_t kSpare = 0x10;
constexpr uint32_t kPage = 0x18;
constexpr uint32_t kPageAgain = 0x1C;
constexpr uint32_t kPortValue = 0x20;
constexpr uint32_t kPort = 0x24;
constexpr uint32_t kPortValueAgain = 0x30;
constexpr uint32_t kRegionWords = 0x200;
constexpr uint32_t kWindow = 0x400;  // that repeats

constexpr uint32_t kControlKept = 0x1F81;
constexpr uint32_t kControlUnknown = 1u << 7;
constexpr uint32_t kControlClearSelected = 1u << 3;
constexpr uint32_t kSelectedRegion = 0x3F;
constexpr uint32_t kSelectedValid = 1u << 16;
constexpr uint32_t kSelectedKept = 0x3F01'3F3F;
constexpr uint32_t kPageMask = 0xFFFF'FC00;
constexpr uint32_t kPageKept = 0xFFFF'FC7C;
constexpr uint32_t kPortKept = 0x1FFF'FFFF;
constexpr uint32_t kPortOfWord0 = 3;
constexpr uint32_t kWord0Kept = ~(1u << 7);

constexpr uint32_t kMegabyte = 0x10'0000;
constexpr uint32_t compared_bits(uint32_t size) {
    return 0xFFF0'0000 | ((size & 1) != 0 ? 0x000F'F000 : 0) | ((size & 2) != 0 ? 0x0000'0C00 : 0);
}
static_assert(~compared_bits(0) == kMegabyte - 1 && ~compared_bits(1) == 0xFFF && ~compared_bits(3) == 0x3FF);

constexpr uint8_t with_region(uint8_t page, uint8_t permissions) {
    return uint8_t(page | ((page & kCovered) != 0 ? kMultiple : 0) | kCovered | permissions);
}

sim::model_gap::Once<1> control_bit_7;
sim::model_gap::Once<16> port_written;

}  // namespace

std::vector<Mpu::Region> Mpu::regions() const {
    std::vector<Region> out;
    for (uint32_t n = 0; n < kRegions; n++) {
        const uint32_t w0 = words_[2 * n];
        const uint32_t w1 = words_[2 * n + 1];
        if ((w0 & 1) == 0) {
            continue;
        }
        const uint32_t mask = compared_bits((w0 >> 8) & 3);
        out.push_back({.base = w0 & (kBusEnd - 1) & mask,
                       .mask = mask,
                       .permissions = uint8_t(((w1 & 0x10) != 0 ? access::kRead : 0) |
                                              ((w1 & 0x08) != 0 ? access::kWrite : 0) |
                                              ((w1 & 0x04) != 0 ? access::kExecute : 0)),
                       .domain = uint8_t((w0 >> 2) & 0x1F),
                       .stores_wait = (w1 & 0x40) != 0,
                       .index = n});
    }
    return out;
}

void Mpu::rebuild() {
    constexpr unsigned kPageBits = MemoryMap::kProtectionPageBits;
    for (const auto& [first, end] : filled_) {
        std::fill(permissions_.begin() + first, permissions_.begin() + end, uint8_t{0});
    }
    filled_.clear();
    has_domains_ = false;
    for (const Region& region : regions()) {
        if (region.domain != 0) {
            has_domains_ = true;
            continue;
        }
        const uint32_t first = (region.base & compared_bits(0)) >> kPageBits;
        const uint32_t end = first + (kMegabyte >> kPageBits);
        for (uint32_t page = first; page < end; page++) {
            if (region.has(page << kPageBits)) {
                permissions_[page] = with_region(permissions_[page], region.permissions);
            }
        }
        filled_.emplace_back(first, end);
    }
    // What two regions have is open to nobody.
    for (const auto& [first, end] : filled_) {
        for (uint32_t page = first; page < end; page++) {
            if ((permissions_[page] & kMultiple) != 0) {
                permissions_[page] = kCovered | kMultiple;
            }
        }
    }
    changed();
}

void Mpu::changed() {
    if (machine_ != nullptr) {
        machine_->mpu_changed(this);
    }
}

AccessCause Mpu::check(uint32_t address, uint8_t kind, bool supervisor) const {
    if (!enabled()) {
        return AccessCause::None;
    }
    if (address >= kCoreSpace) {
        return supervisor ? AccessCause::None : AccessCause::CoreSpace;
    }
    if (address >= kBusEnd) {
        return AccessCause::NoRegion;
    }
    uint8_t page = permissions_[address >> MemoryMap::kProtectionPageBits];
    if (has_domains_) {
        for (const Region& region : regions()) {
            if (region.domain != 0 && region.domain == domain() && region.has(address)) {
                page = with_region(page, region.permissions);
            }
        }
    }
    if ((page & kMultiple) != 0) {
        return AccessCause::MultipleHit;
    }
    if ((page & kind) != 0) {
        return AccessCause::None;
    }
    return (page & kCovered) != 0 ? AccessCause::Denied : AccessCause::NoRegion;
}

bool Mpu::stores_wait(uint32_t address) const {
    return std::ranges::any_of(
        regions(), [=](const Region& r) { return r.domain == 0 && r.stores_wait && r.has(address); });
}

uint64_t Mpu::fingerprint() const {
    uint64_t hash = 0xCBF2'9CE4'8422'2325;  // FNV-1a
    const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100'0000'01B3; };
    for (uint32_t i = 0; i < 2 * kRegions; i++) {
        mix(words_[i]);
    }
    if (has_domains_) {
        mix(domain());
    }
    return hash | 1;
}

void Mpu::record(AccessCause cause, uint32_t address, uint8_t kind, bool supervisor) {
    status_ = (supervisor ? 1u << 12 : 0) | ((kind & access::kRead) != 0 ? 1u << 11 : 0) |
              ((kind & access::kWrite) != 0 ? 1u << 10 : 0) | ((kind & access::kExecute) != 0 ? 1u << 8 : 0) |
              uint32_t(cause);
    if (cause == AccessCause::None) {
        return;
    }
    refused_address_ = kind == access::kExecute ? (address & ~3u) + 4 : address;
    if (cause == AccessCause::CoreSpace) {
        selected_ &= ~kSelectedValid;
        return;
    }
    page_ = refused_address_ & kPageMask;
    if (cause == AccessCause::Denied) {
        for (const Region& region : regions()) {
            if ((region.domain == 0 || region.domain == domain()) && region.has(address)) {
                selected_ = (selected_ & ~kSelectedRegion) | kSelectedValid | region.index;
                return;
            }
        }
    }
}

// ---------------------------------------------------------------------- registers

uint32_t Mpu::read_port(uint32_t offset) {
    const uint32_t which = offset & 0xC;
    const bool selected = which == 0x4 || (which == 0xC && (selected_ & kSelectedValid) != 0);
    const uint32_t region = selected ? selected_ & kSelectedRegion : 0;
    const uint32_t w0 = words_[2 * region];
    page_ = w0 & kPageKept;
    port_ = (words_[2 * region + 1] | (w0 & kPortOfWord0)) & kPortKept;
    return port_;
}

void Mpu::write_port(uint32_t value) {
    const uint32_t region = selected_ & kSelectedRegion;
    port_ = value & kPortKept;
    set_word(2 * region + 1, port_ & ~kPortOfWord0);
    set_word(2 * region, page_ | (port_ & kPortOfWord0));
}

void Mpu::set_word(uint32_t index, uint32_t value) {
    const bool of_region = index < 2 * kRegions;
    if (of_region && index % 2 == 0) {
        value &= kWord0Kept;
    }
    if (words_[index] != value) {
        words_[index] = value;
        if (of_region) {
            rebuild();
        }
    }
}

uint32_t Mpu::read_register(uint32_t offset) {
    if (offset >= kRegionWords) {
        return words_[(offset - kRegionWords) / 4];
    }
    switch (offset) {
        case kControl: return control_;
        case kStatus: return status_;
        case kSelected: return selected_;
        case kAddress: return refused_address_;
        case kSpare:
        case kSpare + 4: return spare_[(offset - kSpare) / 4];
        case kPage:
        case kPageAgain: return page_;
        case kPortValue:
        case kPortValueAgain: return port_;
        default: return read_port(offset);
    }
}

void Mpu::write_register(uint32_t offset, uint32_t value) {
    if (offset >= kRegionWords) {
        set_word((offset - kRegionWords) / 4, value);
        return;
    }
    switch (offset) {
        case kControl: {
            const bool was_enabled = enabled();
            const uint32_t old_domain = domain();
            control_ = value & kControlKept;
            if ((value & kControlClearSelected) != 0) {
                selected_ &= ~kSelectedValid;
            }
            if ((value & kControlUnknown) != 0) {
                sim::model_gap::warn(control_bit_7, "mpu: control written 0x{:x}, what bit 7 does is not known", value);
            }
            if (enabled() != was_enabled || (has_domains_ && domain() != old_domain)) {
                changed();
            }
            return;
        }
        case kStatus: return;
        case kSelected: selected_ = value & kSelectedKept; return;
        case kAddress: refused_address_ = value; return;
        case kSpare:
        case kSpare + 4: spare_[(offset - kSpare) / 4] = value; return;
        case kPage: page_ = value & kPageKept; return;
        case kPageAgain: page_ = value & kPageMask; return;
        case kPortValue: port_ = value & kPortKept; return;
        case kPort: write_port(value); return;
        default:
            sim::model_gap::warn(port_written, offset / 4, "mpu: 0x{:x} written to 0x{:02x}, which is not modelled", value,
                                 offset);
            return;
    }
}

namespace {

// The register that an offset in the window is of.
constexpr uint32_t register_at(uint32_t offset) {
    offset = offset % kWindow & ~3u;
    return offset < kRegionWords ? offset % 0x40 : offset;
}

}  // namespace

uint32_t Mpu::read(uint32_t offset, unsigned size) {
    const uint32_t word = read_register(register_at(offset));
    return size == 4 ? word : (word >> (8 * (4 - size - (offset & 3)))) & ((1u << (8 * size)) - 1);
}

void Mpu::write(uint32_t offset, unsigned size, uint32_t value) {
    if (size != 4) {
        const uint32_t lanes = ((1u << (8 * size)) - 1) << (8 * (4 - size - (offset & 3)));
        const uint32_t low = value & 0xFF;
        value = (value << (8 * (4 - size - (offset & 3)))) & lanes;
        value |= (lanes & 0xFF) != 0 ? 0 : low;
    }
    write_register(register_at(offset), value);
}

void Mpu::reset() {
    control_ = 0;
    status_ = 0;
    selected_ = 0;
    refused_address_ = 0;
    spare_.fill(0);
    page_ = 0;
    port_ = 0;
    words_.fill(0);
    rebuild();
}

void Mpu::save(std::vector<uint8_t>& out) const {
    for (const uint32_t v : {control_, status_, selected_, refused_address_, spare_[0], spare_[1], page_, port_}) {
        common::put_value(out, v);
    }
    common::put_value(out, words_);
}

void Mpu::load(const uint8_t*& in) {
    for (uint32_t* const v :
         {&control_, &status_, &selected_, &refused_address_, &spare_[0], &spare_[1], &page_, &port_}) {
        common::get_value(in, *v);
    }
    const auto before = words_;
    common::get_value(in, words_);
    if (words_ != before) {
        rebuild();
    } else {
        changed();
    }
}

}  // namespace sim::mcore
