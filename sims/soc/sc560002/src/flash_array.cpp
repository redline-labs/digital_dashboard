// The array of the flash: its blocks, its code, and what programs and erases do to it.
#include <algorithm>
#include <bit>

#include <spdlog/fmt/fmt.h>

#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "sc560002/flash_controller.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;

namespace {

constexpr uint32_t kSmallBlock = 0x4000;
constexpr uint32_t kLargeBlock = 0x20000;
constexpr uint32_t kMidSpace = 0x40000;
constexpr uint32_t kHighSpace = 0x80000;
constexpr unsigned kLowBlocks = kMidSpace / kSmallBlock;
constexpr unsigned kMidBlocks = (kHighSpace - kMidSpace) / kLargeBlock;
constexpr unsigned kHighBlocks = (FlashController::kArraySize - kHighSpace) / kLargeBlock;
constexpr unsigned kMidShift = 16;  // of the mid blocks' bits in LMLR, SLMLR and LMSR

constexpr uint32_t kPeg = 1u << 9;              // MCR
constexpr uint32_t kAddressField = 0x003FFFF8;  // AR
constexpr uint8_t kErased = 0xFF;

// The code: the check bits that a programmed data bit flips, by data bit (bit 0 is the second word's lowest). A
// (72, 64) code that corrects one error and detects two, 32 columns of weight 3 and 32 of weight 5.
//
// Fitted to a unit: to the times of 3,299 programs and to how 1,344 doublewords read that were programmed twice. Before
// the last 512 of those it predicted 505 of them, each corrected bit included. It is not proven to be the only code
// that fits: the search for another was given up after 25 minutes.
constexpr std::array<uint8_t, 64> kCheckColumns = {
    0xEC, 0x2C, 0x34, 0xB0, 0xF4, 0x38, 0x7C, 0xF8, 0x07, 0x83, 0xC7, 0x0B, 0x4F, 0xCB, 0x13, 0xD3,
    0xCE, 0x0E, 0x16, 0x92, 0xD6, 0x1A, 0x5E, 0xDA, 0x25, 0xA1, 0xE5, 0x29, 0x6D, 0xE9, 0x31, 0xF1,
    0xAE, 0x6E, 0x76, 0xF2, 0xB6, 0x7A, 0x3E, 0xBA, 0x45, 0xC1, 0x85, 0x49, 0x0D, 0x89, 0x51, 0x91,
    0x8C, 0x4C, 0x54, 0xD0, 0x94, 0x58, 0x1C, 0x98, 0x67, 0xE3, 0xA7, 0x6B, 0x2F, 0xAB, 0x73, 0xB3,
};

// The cells that one pulse programs.
struct PulseGroup {
    uint64_t data;
    uint8_t check;
};
constexpr std::array<PulseGroup, FlashController::kDoublewordPulses> kPulseGroups = {{
    {0x0000'0000'0000'3FFF, 0x33},
    {0xFFFC'0000'0000'0000, 0xCC},
    {0x0000'0000'FFFF'C000, 0},
    {0x0003'FFFF'0000'0000, 0},
}};

consteval bool code_is_sound() {
    for (size_t i = 0; i < kCheckColumns.size(); i++) {
        const int weight = std::popcount(kCheckColumns[i]);
        if ((weight != 3 && weight != 5) || std::ranges::count(kCheckColumns, kCheckColumns[i]) != 1) {
            return false;
        }
    }
    uint64_t data = 0;
    unsigned check = 0;
    for (const PulseGroup& group : kPulseGroups) {
        if (std::popcount(group.data) + std::popcount(group.check) != 18) {
            return false;
        }
        data |= group.data;
        check |= group.check;
    }
    return data == ~uint64_t{0} && check == 0xFF;
}
static_assert(code_is_sound());

}  // namespace

// ---------------------------------------------------------------------- blocks

std::optional<FlashController::Block> FlashController::block_at(uint32_t address) {
    if (address >= kArraySize) {
        return std::nullopt;
    }
    if (address < kMidSpace) {
        const unsigned index = address / kSmallBlock;
        return Block{.space = Space::Low, .index = index, .base = index * kSmallBlock, .size = kSmallBlock};
    }
    const bool high = address >= kHighSpace;
    const uint32_t space = high ? kHighSpace : kMidSpace;
    const unsigned index = (address - space) / kLargeBlock;
    return Block{.space = high ? Space::High : Space::Mid,
                 .index = index,
                 .base = space + index * kLargeBlock,
                 .size = kLargeBlock};
}

std::vector<FlashController::Block> FlashController::blocks_of(uint32_t low_mid_bits, uint32_t high_bits) {
    std::vector<Block> blocks;
    const auto add = [&blocks](uint32_t bits, unsigned count, uint32_t space, uint32_t size) {
        for (unsigned index = 0; index < count; index++) {
            if (((bits >> index) & 1) != 0) {
                blocks.push_back(*block_at(space + index * size));
            }
        }
    };
    add(low_mid_bits, kLowBlocks, 0, kSmallBlock);
    add(low_mid_bits >> kMidShift, kMidBlocks, kMidSpace, kLargeBlock);
    add(high_bits, kHighBlocks, kHighSpace, kLargeBlock);
    return blocks;
}

bool FlashController::locked(const Block& block) const {
    const uint32_t low_mid = low_mid_lock_ | secondary_lock_;
    switch (block.space) {
        case Space::Low: return ((low_mid >> block.index) & 1) != 0;
        case Space::Mid: return ((low_mid >> (kMidShift + block.index)) & 1) != 0;
        case Space::High: return ((high_lock_ >> block.index) & 1) != 0;
    }
    return true;
}

// ---------------------------------------------------------------------- the code

uint8_t FlashController::check_bits(uint64_t value) {
    uint8_t check = 0xFF;
    for (uint64_t programmed = ~value; programmed != 0; programmed &= programmed - 1) {
        check ^= kCheckColumns[size_t(std::countr_zero(programmed))];
    }
    return check;
}

unsigned FlashController::program_pulses(uint64_t old, uint64_t value) {
    return program_pulses(old, check_bits(old), value);
}

unsigned FlashController::program_pulses(uint64_t old, uint8_t old_check, uint64_t value) {
    const uint64_t data = old & ~value;
    const unsigned check = old_check & ~unsigned{check_bits(value)};
    return unsigned(std::ranges::count_if(kPulseGroups, [data, check](const PulseGroup& group) {
        return (data & group.data) != 0 || (check & group.check) != 0;
    }));
}

FlashController::EccRead FlashController::ecc_read(uint32_t offset, uint64_t& value) const {
    offset -= offset % kDoublewordBytes;
    value = array_doubleword(offset);
    const auto syndrome = uint8_t(stored_check(offset, value) ^ check_bits(value));
    if (syndrome == 0) {
        return EccRead::Clean;
    }
    if (std::has_single_bit(syndrome)) {  // a check bit
        return EccRead::Corrected;
    }
    const auto* const column = std::ranges::find(kCheckColumns, syndrome);
    if (column == kCheckColumns.end()) {
        return EccRead::Uncorrectable;
    }
    value ^= uint64_t{1} << (column - kCheckColumns.begin());
    return EccRead::Corrected;
}

// ---------------------------------------------------------------------- the array's bytes

std::span<const uint8_t> FlashController::array() const {
    const mcore::MemoryMap::Region* const flash = machine_ != nullptr ? machine_->mem.rom_at(0) : nullptr;
    if (flash == nullptr) {
        return {};
    }
    return std::span<const uint8_t>(flash->bytes).first(std::min<size_t>(flash->bytes.size(), kArraySize));
}

uint64_t FlashController::array_doubleword(uint32_t offset) const {
    const std::span<const uint8_t> bytes = array();
    uint64_t value = 0;
    for (uint32_t i = 0; i < kDoublewordBytes; i++) {
        value = (value << 8) | (offset + i < bytes.size() ? bytes[offset + i] : kErased);
    }
    return value;
}

uint8_t FlashController::stored_check(uint32_t offset, uint64_t data) const {
    const auto stale = stale_check_.find(offset);
    return stale != stale_check_.end() ? stale->second : check_bits(data);
}

void FlashController::store(uint32_t address, const std::vector<uint8_t>& bytes) {
    keep_original();
    machine_->store_flash(address, bytes);
}

void FlashController::keep_original() {
    if (!array_changed_) {
        const std::span<const uint8_t> bytes = array();
        original_.assign(bytes.begin(), bytes.end());
        array_changed_ = true;
    }
}

// ---------------------------------------------------------------------- program

bool FlashController::Write::fails() const {
    return (value & ~old) != 0 || (check_bits(value) & ~unsigned{old_check}) != 0;
}

std::vector<FlashController::Write> FlashController::page_writes() const {
    const auto word = [this](unsigned index) {
        return ((page_words_written_ >> index) & 1) != 0 ? page_words_[index] : ~0u;
    };
    std::vector<Write> writes;
    for (unsigned i = 0; i < kPageDoublewords; i++) {
        if (((page_words_written_ >> (2 * i)) & 3) == 0) {
            continue;
        }
        const uint32_t offset = page_address_ + i * kDoublewordBytes;
        const uint64_t old = array_doubleword(offset);
        writes.push_back({.offset = offset,
                          .old = old,
                          .old_check = stored_check(offset, old),
                          .value = uint64_t{word(2 * i)} << 32 | word(2 * i + 1)});
    }
    return writes;
}

double FlashController::program_duration() const {
    const std::optional<Block> block = block_at(page_address_);
    if (block && locked(*block)) {
        return 0;
    }
    const std::vector<Write> writes = page_writes();
    if (std::ranges::any_of(writes, &Write::fails)) {
        return kFailedProgramSeconds;
    }
    unsigned pulses = 0;
    for (const Write& write : writes) {
        pulses += program_pulses(write.old, write.old_check, write.value);
    }
    return program_seconds(pulses, block && block->space == Space::High);
}

void FlashController::complete_program() {
    const std::span<const uint8_t> bytes = array();
    const bool in_array = page_address_ + kPageBytes <= bytes.size();
    const std::optional<Block> block = in_array ? block_at(page_address_) : std::nullopt;
    if (!block) {
        status_ &= ~kPeg;
        failed_address_ = page_address_ & kAddressField;
        problem(fmt::format("program of the page 0x{:06X} outside the array: nothing programmed, PEG clear (ambiguous: "
                            "the manual says only that it cannot be programmed)",
                            page_address_));
        return;
    }
    if (locked(*block)) {
        counts_.locked++;
        problem(fmt::format("program of the page 0x{:06X} in a locked block: nothing programmed, PEG set (as measured: "
                            "only a read-back shows it)",
                            page_address_));
        return;
    }

    const auto begin = bytes.begin() + page_address_;
    std::vector<uint8_t> page(begin, begin + kPageBytes);
    bool fails = false;
    for (const Write& write : page_writes()) {
        fails = fails || write.fails();
        const uint64_t data = write.old & write.value;
        const auto check = uint8_t(write.old_check & check_bits(write.value));
        if (check == check_bits(data)) {
            stale_check_.erase(write.offset);
        } else {
            stale_check_[write.offset] = check;
        }
        for (unsigned i = 0; i < kDoublewordBytes; i++) {
            page[write.offset - page_address_ + i] = uint8_t(data >> (8 * (kDoublewordBytes - 1 - i)));
        }
    }
    store(page_address_, page);
    counts_.programs++;
    if (fails) {
        status_ &= ~kPeg;
        failed_address_ = page_address_ & kAddressField;
    }
}

// ---------------------------------------------------------------------- erase

double FlashController::erase_duration() const {
    double seconds = 0;
    for (const Block& block : blocks_of(low_mid_select_, high_select_)) {
        if (!locked(block)) {
            seconds += block.size == kSmallBlock ? kSmallBlockEraseSeconds : kLargeBlockEraseSeconds;
        }
    }
    return seconds;
}

void FlashController::complete_erase() {
    const std::vector<Block> selected = blocks_of(low_mid_select_, high_select_);
    if (selected.empty()) {
        problem("erase with no block selected: nothing erased, PEG set (ambiguous)");
    }
    for (const Block& block : selected) {
        if (locked(block)) {
            counts_.locked++;
            problem(fmt::format("erase of the locked block 0x{:06X}: not erased (manual), PEG set (as measured for a "
                                "program: only a read-back shows it)",
                                block.base));
            continue;
        }
        store(block.base, std::vector<uint8_t>(block.size, kErased));
        stale_check_.erase(stale_check_.lower_bound(block.base), stale_check_.lower_bound(block.base + block.size));
        counts_.blocks_erased++;
        if (on_erased) {
            on_erased(block.base, block.size);
        }
    }
    counts_.erases++;
}

// ---------------------------------------------------------------------- snapshots

void FlashController::save(std::vector<uint8_t>& out) const {
    put_value(out, std::array{status_, low_mid_lock_, high_lock_, secondary_lock_, low_mid_select_, high_select_,
                              failed_address_, bus_control_, bus_protection_});
    put_value(out, interlocked_);
    put_value(out, page_address_);
    put_value(out, page_words_);
    put_value(out, page_words_written_);
    put_value(out, running_);
    put_value(out, done_at_);
    put_value(out, running_seconds_);
    put_value(out, counts_);
    put_value(out, uint32_t(stale_check_.size()));
    for (const auto& [offset, check] : stale_check_) {
        put_value(out, offset);
        put_value(out, check);
    }
    // The array goes along only if it has changed: most runs never program, and their snapshots stay small.
    put_value(out, array_changed_);
    if (array_changed_) {
        const std::span<const uint8_t> bytes = array();
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
}

void FlashController::load(const uint8_t*& in) {
    for (uint32_t* const reg : {&status_, &low_mid_lock_, &high_lock_, &secondary_lock_, &low_mid_select_,
                                &high_select_, &failed_address_, &bus_control_, &bus_protection_}) {
        get_value(in, *reg);
    }
    get_value(in, interlocked_);
    get_value(in, page_address_);
    get_value(in, page_words_);
    get_value(in, page_words_written_);
    get_value(in, running_);
    get_value(in, done_at_);
    get_value(in, running_seconds_);
    get_value(in, counts_);
    uint32_t stale = 0;
    get_value(in, stale);
    stale_check_.clear();
    for (uint32_t i = 0; i < stale; i++) {
        uint32_t offset = 0;
        uint8_t check = 0;
        get_value(in, offset);
        get_value(in, check);
        stale_check_[offset] = check;
    }

    bool changed = false;
    get_value(in, changed);
    if (changed) {
        keep_original();
        const size_t size = array().size();
        machine_->store_flash(0, std::span<const uint8_t>(in, size));
        in += size;
    } else if (array_changed_) {
        machine_->store_flash(0, original_);
        array_changed_ = false;
    }
}

}  // namespace sim::sc560002
