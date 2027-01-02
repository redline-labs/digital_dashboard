#include "sc560002/test_words.h"

#include <utility>

#include "common/snapshot_io.h"
#include "mcore/machine.h"

namespace sim::sc560002 {

using test_words::kLineBytes;

FlashTestWords::FlashTestWords(std::shared_ptr<ErrState> errors) : Device("probe2800"), errors_(std::move(errors)) {
}

uint32_t FlashTestWords::read(uint32_t offset, unsigned size) {
    // a read over a line's end is one of each line, and each raises its own flag
    if (const uint32_t in_line = kLineBytes - offset % kLineBytes; size > in_line) {
        const unsigned rest = size - in_line;
        const uint32_t high = read(offset, in_line);
        return high << (8 * rest) | read(offset + in_line, rest);
    }
    if (!present_ && !uncorrectable_) {
        return flash_bytes(offset, size);
    }
    bool flagged = present_;
    const Line line = decoded_line(offset, flagged);
    if (flagged) {
        raise(offset);
    }
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        const uint32_t byte = (offset + i) % kLineBytes;
        value = (value << 8) | uint8_t(line[byte / 8] >> (8 * (7 - byte % 8)));
    }
    return value;
}

FlashTestWords::Line FlashTestWords::decoded_line(uint32_t offset, bool& flagged) const {
    const uint32_t number = offset / kLineBytes;
    Line line{};
    for (uint32_t i = 0; i < line.size(); i++) {
        if (present_) {
            line[i] = test_words::factory(number, i);
        } else if (uncorrectable_(map::kTestWords + number * kLineBytes + 8 * i, line[i])) {
            flagged = true;
        }
    }
    return line;
}

uint32_t FlashTestWords::flash_bytes(uint32_t offset, unsigned size) const {
    const mcore::MemoryMap::Region* const flash = machine_ != nullptr ? machine_->mem.rom_at(0) : nullptr;
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        const size_t at = size_t{map::kTestWords} + offset + i;
        value = (value << 8) | (flash != nullptr && at < flash->bytes.size() ? flash->bytes[at] : 0xFF);
    }
    return value;
}

// The cost model has had the access before the device gets it, and so knows whether it filled the line.
void FlashTestWords::raise(uint32_t offset) {
    const bool cached = machine_ != nullptr && machine_->cost.state.data_ways != 0;
    if (cached && !machine_->cost.take_fill(map::kTestWords + offset)) {
        counts_[size_t(Read::Hit)]++;
        return;
    }
    errors_->raise_in(ErrState::kModuleF5, ErrState::kUncorrectable);
    if (cached) {
        errors_->raise_in(ErrState::kModuleD5, ErrState::kUncorrectable);
    }
    errors_->provoked++;
    counts_[size_t(cached ? Read::Fill : Read::Uncached)]++;
    if (on_error) {
        on_error();
    }
}

void FlashTestWords::write(uint32_t offset, unsigned size, uint32_t value) {
    if (store_) {
        store_(map::kTestWords + offset, size, value);
    }
}

void FlashTestWords::save(std::vector<uint8_t>& out) const {
    common::put_value(out, present_);
    common::put_value(out, counts_);
}

void FlashTestWords::load(const uint8_t*& in) {
    common::get_value(in, present_);
    common::get_value(in, counts_);
}

}  // namespace sim::sc560002
