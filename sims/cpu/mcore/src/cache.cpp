#include "mcore/cache.h"

#include "last_bus_word.h"
#include "mcore/bad_access.h"
#include "mcore/cost.h"
#include "mcore/machine.h"

namespace sim::mcore {

namespace {

// Byte `offset` % 4 of a word, in big-endian order.
constexpr uint32_t lane(uint32_t offset) {
    return 24 - 8 * (offset % 4);
}

uint8_t byte_of(uint32_t word, uint32_t offset) {
    return uint8_t(word >> lane(offset));
}

uint32_t with_byte(uint32_t word, uint32_t offset, uint8_t value) {
    return (word & ~(0xFFu << lane(offset))) | uint32_t(value) << lane(offset);
}

// Byte `i` of `size`, the most significant first.
uint8_t written_byte(uint32_t value, unsigned size, unsigned i) {
    return uint8_t(value >> (8 * (size - 1 - i)));
}

uint8_t last_bus_byte(const Machine& machine, uint32_t offset) {
    return byte_of(last_bus_word(machine, machine.access_pc(), CacheController::kNoWord), offset);
}

struct Line {
    uint32_t set;
    uint32_t index;  // in the tags
};

Line line_of_data(uint32_t offset) {
    const uint32_t set = offset % cache::kWayBytes / cache::kLineBytes;
    return {set, cache::tag_index(set, offset / cache::kWayBytes)};
}

uint32_t tag_at(uint32_t offset) {
    return (offset - CacheController::kTags) % 0x1000 / 4;
}

}  // namespace

void CacheController::reset() {
    if (machine_ != nullptr && machine_->cost.write_control(cache::kControlReset)) {
        machine_->cache_mode_changed();
    }
}

uint8_t CacheController::data_byte(uint32_t offset) const {
    const CostState& state = machine_->cost.state;
    const Line line = line_of_data(offset);
    const uint32_t address = cache::line_address(state.tags[line.index], line.set);
    if (address == cache::kNoAddress || state.planted[line.index] != 0) {
        return state.data[offset];
    }
    const uint8_t* byte = machine_->mem.direct_read_byte(address + offset % cache::kLineBytes);
    return byte != nullptr ? *byte : 0;
}

uint8_t CacheController::read_byte(uint32_t offset) const {
    if (offset < kLineState) {
        return byte_of(machine_->cost.read_control(), offset);
    }
    if (offset >= kTags && offset < kData) {
        return byte_of(machine_->cost.state.tags[tag_at(offset)], offset);
    }
    if (offset >= kData && offset < kDataEnd) {
        return data_byte(offset - kData);
    }
    if (offset >= kDataEnd) {
        bus_note::beyond_registers();
    }
    return last_bus_byte(*machine_, offset);
}

bool CacheController::write_byte(uint32_t offset, uint8_t value) {
    CostModel& cost = machine_->cost;
    CostState& state = cost.state;
    if (offset >= kTags && offset < kData) {
        const uint32_t index = tag_at(offset);
        cost.set_tag(index, with_byte(state.tags[index], offset, value));
        return state.planted[index] != 0;
    }
    if (offset >= kData && offset < kDataEnd) {
        offset -= kData;
        const Line line = line_of_data(offset);
        if (state.planted[line.index] == 0) {
            // The rest of the line stays what the cache held.
            const uint32_t first = offset & ~(cache::kLineBytes - 1);
            for (uint32_t i = first; i < first + cache::kLineBytes; i++) {
                state.data[i] = data_byte(i);
            }
            state.planted[line.index] = 1;
        }
        state.data[offset] = value;
        return cache::line_address(state.tags[line.index], line.set) != cache::kNoAddress;
    }
    if (offset >= kDataEnd) {
        bus_note::beyond_registers();
    }
    return false;
}

uint32_t CacheController::read(uint32_t offset, unsigned size) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        value = value << 8 | read_byte(offset + i);
    }
    return value;
}

void CacheController::write(uint32_t offset, unsigned size, uint32_t value) {
    if (offset >= kLineState) {
        bool lines_changed = false;
        for (unsigned i = 0; i < size; i++) {
            lines_changed |= write_byte(offset + i, written_byte(value, size, i));
        }
        if (lines_changed) {
            machine_->cache_lines_changed();
        }
        return;
    }
    uint32_t word = machine_->cost.read_control();
    for (unsigned i = 0; i < size; i++) {
        word = with_byte(word, offset + i, written_byte(value, size, i));
    }
    const bool mode_changed = machine_->cost.write_control(word);
    if ((word & cache::kControlInvalidate) != 0) {
        machine_->cache_lines_changed();
    }
    if (mode_changed) {
        machine_->cache_mode_changed();
    }
}

uint32_t CoreSpaceTail::read(uint32_t offset, unsigned size) {
    bus_note::beyond_registers();
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        value = value << 8 | last_bus_byte(*machine_, offset + i);
    }
    return value;
}

void CoreSpaceTail::write(uint32_t, unsigned, uint32_t) {
    bus_note::beyond_registers();
}

}  // namespace sim::mcore
