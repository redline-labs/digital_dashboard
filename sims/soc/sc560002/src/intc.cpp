#include "sc560002/intc.h"

#include <algorithm>
#include <bit>

#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;

namespace {

// The registers by the word that they are in.
constexpr uint32_t kIcrIsr = 0x00;
constexpr uint32_t kIfrh = 0x04;  // sources 32 to 59
constexpr uint32_t kIfrl = 0x08;  // sources 0 to 31
constexpr uint32_t kIpr = 0x0C;   // the levels that have a request
constexpr uint32_t kNier = 0x10;
constexpr uint32_t kNipnd = 0x14;
constexpr uint32_t kFier = 0x18;
constexpr uint32_t kFipnd = 0x1C;
constexpr uint32_t kPlsr = Intc::kPriorityLevels;
constexpr uint32_t kPlsrEnd = kPlsr + uint32_t(Intc::kSources);
static_assert(kPlsrEnd % 4 == 0);

constexpr uint32_t kIfrhSources = (1u << (Intc::kSources - 32)) - 1;
constexpr uint8_t kLevelMask = 31;

// ISR: the request and its vector.
constexpr uint32_t kIsrNormal = 0x200;
constexpr uint32_t kIsrFast = 0x100;
constexpr uint32_t kIsrVector = 0x7F;

constexpr uint32_t kAutovector = 10;
constexpr uint32_t kFastAutovector = 11;
constexpr uint32_t kVectors = 32;  // by level
constexpr uint32_t kFastVectors = 64;

constexpr bool is_level_register(uint32_t reg) {
    return reg >= kPlsr && reg < kPlsrEnd;
}

constexpr bool has_register(uint32_t reg) {
    return reg <= kFipnd || is_level_register(reg);
}

constexpr uint32_t levels_up_to(unsigned level) {
    return uint32_t((uint64_t{2} << level) - 1);
}
static_assert(levels_up_to(0) == 1 && levels_up_to(31) == 0xFFFF'FFFF);

constexpr uint32_t highest_level(uint32_t levels) {
    return 31 - uint32_t(std::countl_zero(levels));
}

bool same(const Intc::Request& a, const Intc::Request& b) {
    return a.vector == b.vector && a.fast == b.fast;
}

}  // namespace

mcore::Placement Intc::placement(uint32_t base) {
    return {.base = base, .size = 0x1'0000, .supervisor = {{kPlsr, kPlsrEnd}}};
}

void Intc::reset() {
    registers_ = {};
    seen_ = {};
    store_count_ = 0;
    lines_ = 0;
}

// ---------------------------------------------------------------------- requests

void Intc::set_line(int source, bool on) {
    const uint64_t bit = uint64_t{1} << source;
    const uint64_t lines = on ? lines_ | bit : lines_ & ~bit;
    if (lines == lines_) {
        return;
    }
    lines_ = lines;
    if (machine_ != nullptr) {
        machine_->irq_changed();
    }
}

uint32_t Intc::pending_levels(const Settings& settings) const {
    uint32_t levels = 0;
    for (uint64_t left = settings.forced | lines_; left != 0; left &= left - 1) {
        levels |= 1u << settings.levels[size_t(std::countr_zero(left))];
    }
    return levels;
}

Intc::Request Intc::request_of(const Settings& settings) const {
    const uint32_t pending = pending_levels(settings);
    uint32_t fast = pending & settings.fast_enable;
    uint32_t normal = pending & settings.normal_enable;
    const Icr icr = settings.icr;
    if (icr.mask_enable()) {
        const uint32_t unmasked = ~levels_up_to(icr.mask_level());
        fast &= icr.mask_fast() ? unmasked : ~0u;
        normal &= icr.mask_fast() ? 0 : unmasked;
    }
    if (fast != 0) {
        const uint32_t vectors = icr.separate_fast_vectors() ? kFastVectors : kVectors;
        return {.vector = icr.autovectored() ? kFastAutovector : vectors + highest_level(fast), .fast = true};
    }
    if (normal != 0) {
        return {.vector = icr.autovectored() ? kAutovector : kVectors + highest_level(normal), .fast = false};
    }
    return {};
}

Intc::Request Intc::request() const {
    return request_of(core_settings());
}

int Intc::masked_level() const {
    const Icr icr = core_settings().icr;
    return icr.mask_enable() && icr.mask_fast() ? int(icr.mask_level()) : -1;
}

// ---------------------------------------------------------------------- stores on their way to the core

const Intc::Settings& Intc::core_settings() const {
    if (store_count_ == 0) [[likely]] {
        return seen_;
    }
    const uint64_t now = machine_->now();
    const Settings* settings = &seen_;
    for (size_t i = 0; i < store_count_ && stores_[i].at <= now; ++i) {
        settings = &stores_[i].settings;
    }
    return *settings;
}

// The first `count` have.
void Intc::arrive(size_t count) {
    if (count == 0) {
        return;
    }
    seen_ = stores_[count - 1].settings;
    std::copy(stores_.begin() + std::ptrdiff_t(count), stores_.begin() + std::ptrdiff_t(store_count_), stores_.begin());
    store_count_ -= count;
}

void Intc::arrive_until(uint64_t now) {
    size_t count = 0;
    while (count < store_count_ && stores_[count].at <= now) {
        ++count;
    }
    arrive(count);
}

// Only the request: a store that moves nothing but the mask ends no quantum.
void Intc::tell_core_if_changed(const Request& before) {
    if (machine_ != nullptr && !same(request(), before)) {
        machine_->irq_changed();
    }
}

uint64_t Intc::next_event() const {
    if (store_count_ == 0) [[likely]] {
        return kNever;
    }
    // (with the lines as they are: one that changes makes the core look again)
    const Request now = request_of(seen_);
    for (size_t i = 0; i < store_count_; ++i) {
        if (!same(request_of(stores_[i].settings), now)) {
            return stores_[i].at;
        }
    }
    return kNever;
}

void Intc::sync(uint64_t now) {
    if (store_count_ == 0 || stores_[0].at > now) [[likely]] {
        return;
    }
    const Request before = request_of(seen_);
    arrive_until(now);
    if (!same(request_of(seen_), before)) {
        machine_->irq_changed();
    }
}

uint32_t Intc::store_behind_line() const {
    for (size_t i = 0; i < store_count_; ++i) {
        if (stores_[i].behind_line != kNoLine) {
            return stores_[i].behind_line;
        }
    }
    return kNoLine;
}

// (They are the last ones: a store made after one that waits does too.)
void Intc::line_fetched(uint64_t ticks) {
    for (size_t i = 0; i < store_count_; ++i) {
        if (stores_[i].behind_line != kNoLine) {
            stores_[i].behind_line = kNoLine;
            stores_[i].at += ticks;
        }
    }
    machine_->irq_changed();
}

// ---------------------------------------------------------------------- registers

uint32_t Intc::read_register(uint32_t reg) const {
    switch (reg) {
        case kIcrIsr: {
            const Request request = request_of(registers_);
            const uint32_t isr = request ? (request.fast ? kIsrFast : kIsrNormal) | (request.vector & kIsrVector) : 0;
            return uint32_t{registers_.icr.bits()} << 16 | isr;
        }
        case kIfrh: return uint32_t(registers_.forced >> 32);
        case kIfrl: return uint32_t(registers_.forced);
        case kIpr: return pending_levels(registers_);
        case kNier: return registers_.normal_enable;
        case kNipnd: return pending_levels(registers_) & registers_.normal_enable;
        case kFier: return registers_.fast_enable;
        case kFipnd: return pending_levels(registers_) & registers_.fast_enable;
        default: break;
    }
    uint32_t word = 0;
    if (is_level_register(reg)) {
        for (size_t i = 0; i < 4; ++i) {
            word = word << 8 | registers_.levels[reg - kPlsr + i];
        }
    }
    return word;
}

void Intc::write_register(uint32_t reg, uint32_t value) {
    switch (reg) {
        case kIcrIsr: registers_.icr = Icr(uint16_t(value >> 16)); return;
        case kIfrh: registers_.forced = uint64_t{value & kIfrhSources} << 32 | uint32_t(registers_.forced); return;
        case kIfrl: registers_.forced = registers_.forced >> 32 << 32 | value; return;
        case kNier: registers_.normal_enable = value; return;
        case kFier: registers_.fast_enable = value; return;
        default: break;
    }
    if (is_level_register(reg)) {
        for (size_t i = 0; i < 4; ++i) {
            registers_.levels[reg - kPlsr + i] = uint8_t(value >> (24 - 8 * i)) & kLevelMask;
        }
    }
}

uint32_t Intc::read(uint32_t offset, unsigned size) {
    const uint32_t reg = offset & ~3u;
    if (!has_register(reg)) {
        mcore::bus_note::beyond_registers();
    }
    if (store_count_ != 0) {
        const Request before = request();
        arrive(store_count_);
        tell_core_if_changed(before);
    }
    return lane_read(read_register(reg), 4, offset & 3, size);
}

void Intc::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t reg = offset & ~3u;
    if (!has_register(reg)) {
        mcore::bus_note::beyond_registers();
    }
    const Settings registers_before = registers_;
    write_register(reg, lane_write(read_register(reg), 4, offset & 3, size, value));
    if (registers_ == registers_before) {
        return;
    }
    if (machine_ == nullptr) {
        seen_ = registers_;
        return;
    }

    const Request before = request();
    // A request that is taken back is gone at once, for the stores on their way as well.
    seen_.forced &= registers_.forced;
    for (size_t i = 0; i < store_count_; ++i) {
        stores_[i].settings.forced &= registers_.forced;
    }

    arrive_until(machine_->now());
    if (store_count_ == kMaxStores) {
        arrive(1);
    }
    const uint32_t behind_line = machine_->line_fetched_before_a_store();
    stores_[store_count_++] = {
        .at = machine_->now() + machine_->controller_delay(), .settings = registers_, .behind_line = behind_line};
    if (behind_line != kNoLine) {
        machine_->irq_changed();  // (the machine goes by instructions until the line is there)
    }
    tell_core_if_changed(before);
}

// ---------------------------------------------------------------------- snapshots

void Intc::Settings::save(std::vector<uint8_t>& out) const {
    put_value(out, icr);
    put_value(out, forced);
    put_value(out, normal_enable);
    put_value(out, fast_enable);
    put_value(out, levels);
}

void Intc::Settings::load(const uint8_t*& in) {
    get_value(in, icr);
    get_value(in, forced);
    get_value(in, normal_enable);
    get_value(in, fast_enable);
    get_value(in, levels);
}

void Intc::save(std::vector<uint8_t>& out) const {
    registers_.save(out);
    seen_.save(out);
    put_value(out, uint32_t(store_count_));
    for (size_t i = 0; i < store_count_; ++i) {
        put_value(out, stores_[i].at);
        stores_[i].settings.save(out);
        put_value(out, stores_[i].behind_line);
    }
    put_value(out, lines_);
}

void Intc::load(const uint8_t*& in) {
    registers_.load(in);
    seen_.load(in);
    uint32_t count = 0;
    get_value(in, count);
    store_count_ = count;
    for (size_t i = 0; i < store_count_; ++i) {
        get_value(in, stores_[i].at);
        stores_[i].settings.load(in);
        get_value(in, stores_[i].behind_line);
    }
    get_value(in, lines_);
}

}  // namespace sim::sc560002
