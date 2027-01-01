#include "sc560002/plain_page.h"

#include <functional>
#include <utility>

#include "common/model_gap.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

namespace {

// By the page's name and the halfword. Two that share a flag are one warning.
constexpr size_t kGapFlags = 4096;
sim::model_gap::Once<kGapFlags> register_written;

}  // namespace

PlainPage::PlainPage(std::string name, uint32_t size, uint8_t fill) : Device(std::move(name)), bytes_(size, fill) {
}

void PlainPage::set_bytes(uint32_t offset, std::span<const uint8_t> bytes) {
    for (const uint8_t byte : bytes) {
        if (offset >= bytes_.size()) {
            return;
        }
        bytes_.put(offset++, 1, byte);
    }
}

void PlainPage::force_bits(uint32_t offset, uint8_t set, uint8_t clear) {
    forced_.push_back({.offset = offset, .set = set, .clear = clear});
}

uint32_t PlainPage::read(uint32_t offset, unsigned size) {
    uint32_t value = bytes_.get(offset, size);
    for (const ForcedBits& forced : forced_) {
        const uint32_t byte = forced.offset - offset;  // in the access; a byte before it wraps
        if (byte < size) {
            const unsigned shift = 8 * (size - 1 - byte);
            value = (value | (uint32_t{forced.set} << shift)) & ~(uint32_t{forced.clear} << shift);
        }
    }
    return value;
}

void PlainPage::write(uint32_t offset, unsigned size, uint32_t value) {
    value &= lane_mask(size);
    if (bytes_.get(offset, size) != value) {
        sim::model_gap::warn(register_written, (std::hash<std::string>{}(name()) + (offset >> 1)) % kGapFlags,
                             "{}: register +0x{:03x} written 0x{:x} ({} bytes), stored only: its function is not known",
                             name(), offset, value, size);
    }
    bytes_.put(offset, size, value);
}

void PlainPage::reset() {
    if (after_reset_.empty()) {
        bytes_.save(after_reset_);
        return;
    }
    const uint8_t* in = after_reset_.data();
    bytes_.load(in);
}

void PlainPage::save(std::vector<uint8_t>& out) const {
    bytes_.save(out);
}

void PlainPage::load(const uint8_t*& in) {
    bytes_.load(in);
}

}  // namespace sim::sc560002
