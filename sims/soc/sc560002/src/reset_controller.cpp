#include "sc560002/reset_controller.h"

#include <algorithm>
#include <utility>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mcore/cache.h"
#include "mcore/machine.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;

namespace {

constexpr uint32_t kRcr = 0;
constexpr uint32_t kRsr = 1;
constexpr uint32_t kStorage = 4;
constexpr uint8_t kSoftReset = 0x80;  // RCR
constexpr uint8_t kForceResetOut = 0x40;

model_gap::Once<1> storage_written;

uint8_t cause_of(ResetPulse pulse) {
    switch (pulse) {
        case ResetPulse::External: return ResetController::kExt;
        case ResetPulse::LossOfClock: return ResetController::kLoc;
        case ResetPulse::LossOfLock: return ResetController::kLol;
        case ResetPulse::Watchdog: return ResetController::kWdr;
        case ResetPulse::Software: return ResetController::kSoft;
    }
    return ResetController::kExt;
}

}  // namespace

ResetController::ResetController(const common::FaultSite& site)
    : Device("reset", common::Timing::Timed),
      pulse_fault_(
          site, "pulse",
          "a reset of the MCU from outside the core, once: an external /RESET pulse (ext), the clock "
          "monitor's loss of clock or lock (loc, lol), a watchdog (wdr), or the boot loader's soft reset (soft)",
          "ext, loc, lol, wdr, soft", common::FaultPhase::Resets, [this](const common::Effect& effect, double) {
              pulse_reset(cause_of(effect.named_effect<ResetPulse>()));
          }) {
    pulse_fault_.name_effects(kResetPulseEffects);
    regs_.put(kRsr, 1, kPor);
}

// ---------------------------------------------------------------------- the supply and the pin

void ResetController::connect_power_good(common::Net<bool>& good, std::function<uint32_t()> ram_salt) {
    good_ = &good;
    good.listen([this, ram_salt = std::move(ram_salt)](bool up, uint64_t) {
        if (up) {
            power_up(ram_salt ? ram_salt() : 0);
        } else {
            power_lost();
        }
    });
}

void ResetController::connect_external_reset(std::function<uint64_t()> due, std::function<void()> taken) {
    external_due_ = std::move(due);
    external_taken_ = std::move(taken);
}

void ResetController::power_up(uint32_t salt) {
    if (machine_ == nullptr) {
        return;
    }
    fill_undefined_ram(salt);
    mcu_reset(kPor);
}

void ResetController::power_lost() {
    cancel_pending();
    if (machine_ != nullptr) {
        machine_->hold_reset();
    }
}

// The cache's arrays are RAM too. They get the complement, as bytes of their own: what a hit would read if a tag
// happens to be valid, until software invalidates the cache.
void ResetController::fill_undefined_ram(uint32_t salt) {
    if (machine_ == nullptr) {
        return;
    }
    constexpr uint32_t kTags = mcore::CacheController::kTags;
    constexpr uint32_t kData = mcore::CacheController::kData;
    mcore::CostState& cache = machine_->cost.state;
    uint32_t pattern = 0x9E3779B9 ^ salt;  // xorshift32
    for (uint32_t offset = 0; offset < map::kRamSize; offset += 4) {
        pattern ^= pattern << 13;
        pattern ^= pattern >> 17;
        pattern ^= pattern << 5;
        machine_->mem.write(map::kRam + offset, 4, pattern);
        if (offset >= kTags && offset < kTags + mcore::cache::kTagCount * 4) {
            cache.tags[(offset - kTags) / 4] = ~pattern;
        } else if (offset >= kData && offset < kData + mcore::cache::kDataBytes) {
            for (uint32_t i = 0; i < 4; i++) {
                cache.data[offset - kData + i] = uint8_t(~pattern >> (24 - 8 * i));
            }
        }
    }
    cache.planted.fill(1);
    machine_->cost.rebuild_presence();
    machine_->cache_lines_changed();
}

// ---------------------------------------------------------------------- resets

void ResetController::cancel_pending() {
    boot_at_ = kNever;
    boot_stay_ = false;
    release_at_ = kNever;
}

void ResetController::mcu_reset(uint8_t cause) {
    if (machine_ == nullptr || !has_supply()) {
        return;
    }
    cancel_pending();
    if (on_event) {
        on_event(ResetEvent::Reset, cause);
    }
    // The devices are reset now and again when the hold ends, so that they start together with the core.
    const uint64_t hold = cause == kSoft && soft_reset_hold ? soft_reset_hold() : 0;
    if (hold == 0) {
        end_reset(cause);
        return;
    }
    machine_->hold_reset();
    held_cause_ = cause;
    release_at_ = machine_->now() + hold;
}

void ResetController::end_reset(uint8_t cause) {
    machine_->powered = true;
    regs_.put(kRsr, 1, cause);
    machine_->reset(reset_vbr);
    reset_out_.set(true, machine_->now());
    reset_out_.set(false, machine_->now());
}

void ResetController::enter_bootloader() {
    if (machine_ == nullptr || !has_supply()) {
        return;
    }
    if (on_event) {
        on_event(ResetEvent::BootLoaderEntered, 0);
    }
    machine_->powered = false;
    if (boot_return_ >= 0) {
        boot_at_ = machine_->now() + uint64_t(boot_return_ * double(machine_->cfg.tick_hz));
    } else {
        boot_stay_ = true;
    }
}

uint64_t ResetController::next_event() const {
    const uint64_t external = external_due_ && has_supply() ? external_due_() : kNever;
    return std::min({boot_at_, release_at_, external});
}

void ResetController::sync(uint64_t now) {
    if (now >= release_at_) {
        release_at_ = kNever;
        if (has_supply()) {
            end_reset(held_cause_);
        }
    }
    if (external_due_ && has_supply() && now >= external_due_()) {
        external_taken_();  // first: the reset syncs this device again
        pulse_reset(kExt);
    }
    if (now >= boot_at_) {  // (never without a supply: its loss cancels it)
        mcu_reset(kSoft);
    }
}

// ---------------------------------------------------------------------- registers

void ResetController::reset() {
    regs_.put(kRcr, 1, 0);
}

uint32_t ResetController::read(uint32_t offset, unsigned size) {
    if (offset >= kBlockSize) {
        mcore::bus_note::beyond_registers();
    }
    return regs_.get(offset % kBlockSize, size);
}

void ResetController::write(uint32_t offset, unsigned size, uint32_t value) {
    if (offset >= kBlockSize) {
        mcore::bus_note::beyond_registers();
    }
    offset %= kBlockSize;
    for (unsigned i = 0; i < size; i++) {
        const uint32_t at = offset + i;
        const auto byte = uint8_t(value >> (8 * (size - 1 - i)));
        if (at == kRcr) {
            regs_.put(kRcr, 1, byte & kForceResetOut);
            if ((byte & kSoftReset) != 0 && machine_ != nullptr) {
                machine_->request_reset(kSoft);
            }
        } else if (at >= kStorage) {
            if (at < kBlockSize && byte != regs_.get(at, 1)) {
                model_gap::warn(storage_written, "reset: write of 0x{:02x} to +0x{:x}, past RCR and RSR; stored only",
                                byte, at);
            }
            regs_.put(at, 1, byte);
        }
    }
}

void ResetController::save(std::vector<uint8_t>& out) const {
    put_value(out, boot_at_);
    put_value(out, boot_stay_);
    put_value(out, release_at_);
    put_value(out, held_cause_);
    regs_.save(out);
}

void ResetController::load(const uint8_t*& in) {
    get_value(in, boot_at_);
    get_value(in, boot_stay_);
    get_value(in, release_at_);
    get_value(in, held_cause_);
    regs_.load(in);
}

}  // namespace sim::sc560002
