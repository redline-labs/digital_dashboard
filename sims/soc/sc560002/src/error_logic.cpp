#include "sc560002/error_logic.h"

#include <algorithm>
#include <bit>
#include <utility>

#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;

namespace {

constexpr unsigned kWordWidth = 4;
constexpr uint32_t kFlags = 0x000;
constexpr uint32_t kMaskLow = 0x104;   // F5
constexpr uint32_t kMaskHigh = 0x108;  // D5
constexpr uint32_t kControl = 0x200;   // F5
constexpr uint32_t kControlEnd = 0x214;
constexpr uint32_t kControlAfterReset = 0x1000;

constexpr uint32_t kCodeBytes = 8;  // that the code covers

using Defect = MemDefects::Defect;

void add_defect(std::vector<Defect>& defects, uint32_t address, uint64_t flip) {
    const uint32_t word = address & ~(kCodeBytes - 1);
    const auto same = std::ranges::find(defects, word, &Defect::addr);
    if (same == defects.end()) {
        defects.push_back({.addr = word, .flip = flip});
    } else {
        same->flip ^= flip;
    }
}

// The bits of a read that a defect of the word at `word` inverts. The read can begin before that word or end after it.
uint32_t inverted_bits(const Defect& defect, uint32_t address, unsigned size) {
    uint32_t inverted = 0;
    for (unsigned i = 0; i < size; i++) {
        const uint32_t byte = address + i - defect.addr;  // (one before the word wraps)
        const uint64_t flipped = byte < kCodeBytes ? (defect.flip >> (8 * (kCodeBytes - 1 - byte))) & 0xFF : 0;
        inverted = (inverted << 8) | uint32_t(flipped);
    }
    return inverted;
}

}  // namespace

// ---------------------------------------------------------------------- the modules

bool ErrState::raise(uint32_t flag) {
    const bool f5 = raise_in(kModuleF5, flag);
    const bool d5 = raise_in(kModuleD5, flag);
    return f5 || d5;
}

bool ErrState::raise_in(size_t module, uint32_t flag) {
    const uint32_t before = flags[module];
    flags[module] |= flag;
    return flags[module] != before;
}

void ErrState::save(std::vector<uint8_t>& out) const {
    put_value(out, flags);
    put_value(out, inj_lo);
    put_value(out, inj_hi);
    put_value(out, provoked);
    put_value(out, carried);
}

void ErrState::load(const uint8_t*& in) {
    get_value(in, flags);
    get_value(in, inj_lo);
    get_value(in, inj_hi);
    get_value(in, provoked);
    get_value(in, carried);
}

mcore::Placement ErrFlags::placement(size_t module) {
    if (module == ErrState::kModuleF5) {
        return {.base = map::kErrorFlagsF5,
                .size = map::kPage,
                .answered = {{kFlags, kFlags + 4}, {kMaskLow, kMaskLow + 4}, {kControl, kControlEnd}}};
    }
    return {.base = map::kErrorFlagsD5,
            .size = map::kPage,
            .answered = {{kFlags, kFlags + 4}, {kMaskHigh, kMaskHigh + 4}}};
}

ErrFlags::ErrFlags(size_t module, std::shared_ptr<ErrState> state)
    : PlainPage(module == ErrState::kModuleF5 ? "errF5" : "errD5", map::kPage),
      module_(module),
      state_(std::move(state)) {
    if (module_ == ErrState::kModuleF5) {
        bytes_.put32(kControl, kControlAfterReset);
    }
}

void ErrFlags::changed() const {
    if (on_change) {
        on_change();
    }
}

uint32_t ErrFlags::read(uint32_t offset, unsigned size) {
    if (within(offset, kFlags, kWordWidth)) {
        return lane_read(flags(), kWordWidth, offset - kFlags, size);
    }
    return PlainPage::read(offset, size);
}

void ErrFlags::write(uint32_t offset, unsigned size, uint32_t value) {
    if (within(offset, kFlags, kWordWidth)) {
        const uint32_t before = flags();
        flags() = lane_clear(before, kWordWidth, offset - kFlags, size, value);
        if (flags() != before) {
            changed();
        }
        return;
    }
    // (a narrow write of a mask is stored and masks nothing: not measured)
    if (size == kWordWidth && offset == (module_ == ErrState::kModuleF5 ? kMaskLow : kMaskHigh)) {
        write_mask(offset, value);
        return;
    }
    PlainPage::write(offset, size, value);
}

void ErrFlags::write_mask(uint32_t offset, uint32_t value) {
    if (module_ == ErrState::kModuleD5) {
        state_->inj_hi = value;
        bytes_.put32(offset, value);
        return;
    }
    if (std::exchange(state_->carried, false)) {
        state_->provoked++;
        if (state_->raise(ErrState::kCorrected)) {
            changed();
        }
        return;
    }
    state_->inj_lo = value;
    bytes_.put32(offset, value);
}

void ErrFlags::reset() {
    PlainPage::reset();
    if (module_ == ErrState::kModuleF5) {
        state_->inj_lo = 0;
        state_->carried = false;
    } else {
        state_->inj_hi = 0;
    }
    if (std::exchange(flags(), 0) != 0) {
        changed();
    }
}

void ErrFlags::save(std::vector<uint8_t>& out) const {
    PlainPage::save(out);
    if (module_ == ErrState::kModuleF5) {
        state_->save(out);
    }
}

void ErrFlags::load(const uint8_t*& in) {
    PlainPage::load(in);
    if (module_ == ErrState::kModuleF5) {
        state_->load(in);
        if (error_line) {
            error_line->restore(state_->error_out());
        }
    }
}

// ---------------------------------------------------------------------- the injection

InjectionProbe::InjectionProbe(std::shared_ptr<ErrState> errors)
    : PlainPage("pE00000", map::kPage, 0xFF), errors_(std::move(errors)) {
}

uint32_t InjectionProbe::read(uint32_t offset, unsigned size) {
    if (offset == kProbeOffset) {
        errors_->carried = errors_->inj_lo != errors_->inj_hi;
    }
    uint32_t value = PlainPage::read(offset, size);
    for (unsigned i = 0; i < size; i++) {
        if (within(offset + i, kProbeOffset, kWordWidth)) {
            const unsigned shift = 8 * (size - 1 - i);
            value = (value & ~(0xFFu << shift)) |
                    (lane_read(errors_->inj_hi, kWordWidth, offset + i - kProbeOffset, 1) << shift);
        }
    }
    return value;
}

// ---------------------------------------------------------------------- defects

bool apply_effect(std::vector<MemDefects::Defect>& defects, const common::Effect& effect, const common::FaultContext&) {
    if (effect.name != "flip") {
        return false;
    }
    const auto address = uint32_t(effect.arg("addr", 0));
    add_defect(defects, address, uint64_t{effect.bits} << ((address & 4) != 0 ? 0 : 32));
    return true;
}

MemDefects::MemDefects(std::shared_ptr<ErrState> errors, const common::FaultSite& site)
    : Device("memdefects"),
      errors_(std::move(errors)),
      defect_fault_(site, "defect",
                    "memory cells that read inverted: a 64-bit word's odd count of flipped bits is corrected, an even "
                    "count is not (select by args addr, bits in value)",
                    "flip", std::vector<Defect>{}, [this](int, const std::vector<Defect>& defects) { set(defects); }) {
}

void MemDefects::set(const std::vector<Defect>& defects) {
    std::vector<Defect> by_word;
    for (const Defect& defect : defects) {
        add_defect(by_word, defect.addr, defect.flip);
    }
    std::erase_if(by_word, [](const Defect& defect) { return defect.flip == 0; });
    if (by_word != defects_) {
        defects_ = std::move(by_word);
        hook_reads();
    }
}

void MemDefects::hook_reads() {
    if (machine_ == nullptr) {
        return;
    }
    std::vector<uint32_t> pages;
    for (const Defect& defect : defects_) {
        pages.push_back(defect.addr >> mcore::MemoryMap::kProtectionPageBits);
    }
    std::ranges::sort(pages);
    const auto repeated = std::ranges::unique(pages);
    pages.erase(repeated.begin(), repeated.end());
    if (pages.empty()) {
        machine_->set_read_hook({}, nullptr);
        return;
    }
    machine_->set_read_hook(std::move(pages), [this](uint32_t address, unsigned size, uint32_t& value) {
        on_read(address, size, value);
    });
}

void MemDefects::on_read(uint32_t address, unsigned size, uint32_t& value) {
    // A misaligned read, with PSR.MM set, can be of two words, and each is decoded by itself.
    const uint32_t first = address & ~(kCodeBytes - 1);
    const uint32_t last = (address + size - 1) & ~(kCodeBytes - 1);
    for (const Defect& defect : defects_) {
        if (defect.addr != first && defect.addr != last) {
            continue;
        }
        const bool correctable = std::popcount(defect.flip) % 2 == 1;
        if (correctable) {
            corrected++;
        } else {
            uncorrectable++;
            value ^= inverted_bits(defect, address, size);
        }
        if (errors_->raise(correctable ? ErrState::kCorrected : ErrState::kUncorrectable) && on_change) {
            on_change();
        }
    }
}

void MemDefects::save(std::vector<uint8_t>& out) const {
    put_value(out, uint32_t(defects_.size()));
    for (const Defect& defect : defects_) {
        put_value(out, defect.addr);
        put_value(out, defect.flip);
    }
}

void MemDefects::load(const uint8_t*& in) {
    uint32_t count = 0;
    get_value(in, count);
    defects_.resize(count);
    for (Defect& defect : defects_) {
        get_value(in, defect.addr);
        get_value(in, defect.flip);
    }
    hook_reads();
}

}  // namespace sim::sc560002
