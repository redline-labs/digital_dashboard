#include "sc560002/pll.h"

#include <algorithm>

#include <spdlog/spdlog.h>

#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "sc560002/reset_controller.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;

namespace {

constexpr uint32_t kSynsr = 4;
constexpr uint32_t kRegistersEnd = 8;

// SYNCR's dividers
constexpr unsigned kPredivShift = 28;
constexpr unsigned kMfdShift = 23;
constexpr unsigned kRfdShift = 19;
constexpr uint32_t kPrediv = 7u << kPredivShift;
constexpr uint32_t kMfd = 0x1Fu << kMfdShift;
constexpr uint32_t kRfd = 7u << kRfdShift;
constexpr uint32_t kSyncrAfterReset = 2u << kMfdShift | 2u << kRfdShift;

constexpr uint32_t prediv_of(uint32_t syncr) {
    return (syncr & kPrediv) >> kPredivShift;
}
constexpr uint32_t mfd_of(uint32_t syncr) {
    return (syncr & kMfd) >> kMfdShift;
}
constexpr uint32_t rfd_of(uint32_t syncr) {
    return (syncr & kRfd) >> kRfdShift;
}

constexpr double kReferenceHz = 8e6;
constexpr double kSelfClockedHz = 20e6;  // within 10 %, from 80 MHz and with LOCEN set; taken to be the same otherwise

// Microseconds from the write of SYNCR, measured. Ranges are over the units' repeats and the sizes of the steps.
constexpr double kRelockModulationOffUs = 27;
constexpr double kRelockMfdUs = 200;         // 186 to 227
constexpr double kRelockPredivUpUs = 417;    // 410 to 423, to a slower reference
constexpr double kRelockPredivDownUs = 212;  // to a faster one
constexpr double kCalibrationPassUs = 7;
constexpr double kCalibrationDoneUs = 2180;
constexpr double kCalibrationLockUs = 2610;
// A change of RATE alone.
constexpr double kRateLossUs = 1.4;  // 1.1 to 1.7: until then LOCK holds
constexpr double kRateCaldoneClearUs = 8;
constexpr double kRateCaldoneUs = 2133;
constexpr double kRateLockUs = 2562;

constexpr uint64_t kLoggedErrors = 10;

}  // namespace

bool apply_effect(PllCondition& condition, const common::Effect& effect, const common::FaultContext&) {
    if (effect.kind != common::EffectKind::Named) {
        return false;
    }
    switch (effect.named_effect<PllEffect>()) {
        case PllEffect::NoLock:
        case PllEffect::Unlock:
        case PllEffect::Loc: condition.lock = effect.named_effect<PllCondition::Lock>(); return true;
        case PllEffect::CalibrationFails:
            condition.calibration_failures = effect.value < 0 ? -1 : int(effect.value);
            return true;
        case PllEffect::LockDelay: condition.lock_delay_us = effect.value; return effect.value >= 0;
    }
    return false;
}

Pll::Pll(const common::FaultSite& site)
    : Device("pll"),
      lock_fault_(site, "lock",
                  "the clock synthesizer: never locks (nolock), loses its lock (unlock) or its reference clock (loc); "
                  "the next calibrations fail (calfail, level: how many); every relock takes long (lockdelay, level: "
                  "microseconds)",
                  "nolock, unlock, loc, calfail, lockdelay", PllCondition{},
                  [this](int, const PllCondition& condition) { set_condition(condition); }),
      syncr_(kSyncrAfterReset),
      syncr_after_reset_(kSyncrAfterReset) {
    lock_fault_.name_effects(kPllEffects);
}

// The chip's reset waits for the lock, so the synthesizer is locked when the core starts, and a calibration that
// syncr_after_reset_ asks for has passed. A fault stays.
void Pll::reset() {
    syncr_ = syncr_after_reset_;
    sticky_flags_ = 0;
    reference_lost_ = reference_missing();
    calibration_ = (syncr_ & kSyncrDepth) != 0 ? Calibration::Passing : Calibration::Off;
    locks_at_ = now();
    lock_held_until_ = 0;
    calpass_at_ = locks_at_;
    caldone_at_ = locks_at_;
    caldone_held_until_ = 0;
    unexpected_loss_at_ = kNever;
    lolf_from_ = 0;
    drive_core_clock();
}

bool Pll::reset_relocks() const {
    return ((syncr_ ^ syncr_after_reset_) & (kPrediv | kMfd | kRfd | kSyncrDepth)) != 0;
}

double Pll::reset_relock_us() const {
    return reset_relocks() ? kRelockMfdUs : 0;
}

// ---------------------------------------------------------------------- clock and time

double Pll::programmed_clock_hz() const {
    return kReferenceHz * (mfd_of(syncr_) + 4) / double((prediv_of(syncr_) + 1) << rfd_of(syncr_));
}

void Pll::drive_core_clock() {
    if (machine_ != nullptr) {
        machine_->set_core_clock(uint64_t(reference_lost_ ? kSelfClockedHz : programmed_clock_hz()));
    }
}

uint64_t Pll::now() const {
    return machine_ != nullptr ? machine_->now() : 0;
}

uint64_t Pll::after_us(double us) const {
    if (machine_ == nullptr || us <= 0) {
        return now();
    }
    return now() + uint64_t(us * double(machine_->cfg.tick_hz) / 1e6 + 0.5);
}

uint64_t Pll::relock_time(double measured_us) const {
    return after_us(condition_.lock_delay_us >= 0 ? condition_.lock_delay_us : measured_us);
}

// ---------------------------------------------------------------------- status

bool Pll::locked() const {
    if (reference_lost_ || condition_.lock != Fault::None) {
        return false;
    }
    const uint64_t t = now();
    return t < lock_held_until_ || t >= locks_at_;
}

uint32_t Pll::synsr() const {
    const uint64_t t = now();
    uint32_t status = kSynsrMode | kSynsrPllsel | kSynsrPllref | sticky_flags_;
    if (t < lolf_from_) {
        status &= ~kSynsrLolf;
    }
    if (reference_missing() && (syncr_ & kSyncrLocen) != 0) {
        status |= kSynsrLoc;
    }
    if (locked()) {
        status |= kSynsrLock | (t < unexpected_loss_at_ ? kSynsrLocks : 0);
    }
    if (calibration_ != Calibration::Off && !reference_lost_) {
        // While it runs, CALPASS reads 1 from a few microseconds on, whatever comes of it (RM table 11-6).
        const bool done = t >= caldone_at_ || t < caldone_held_until_;
        status |= done ? kSynsrCaldone : 0;
        status |= t >= calpass_at_ && (!done || calibration_ == Calibration::Passing) ? kSynsrCalpass : 0;
    }
    return status;
}

// ---------------------------------------------------------------------- losses

// A reset that a register write causes comes before the next instruction, one that a fault causes at once.
void Pll::request_reset(uint8_t cause) {
    reset_requests++;
    if (in_register_write_ && machine_ != nullptr) {
        machine_->request_reset(cause);
    } else if (on_reset) {
        on_reset(cause);
    }
}

void Pll::reset_if_lolre() {
    if (loss_reset_enabled()) {
        request_reset(ResetController::kLol);
    }
}

void Pll::count_interrupt_request() {
    const bool lock = (sticky_flags_ & kSynsrLolf) != 0 && (syncr_ & kSyncrLolirq) != 0;
    const bool reference = (sticky_flags_ & kSynsrLocf) != 0 && (syncr_ & kSyncrLocirq) != 0 &&
                           (syncr_ & kSyncrLocen) != 0;
    if (lock || reference) {
        interrupt_requests++;
    }
}

void Pll::lose_lock() {
    unexpected_loss_at_ = now();
    lock_held_until_ = 0;
    sticky_flags_ |= kSynsrLolf;
    lolf_from_ = 0;
    count_interrupt_request();
    reset_if_lolre();
}

void Pll::lose_reference() {
    if ((syncr_ & kSyncrLocen) == 0) {
        return;
    }
    sticky_flags_ |= kSynsrLocf;
    count_interrupt_request();
    if ((syncr_ & kSyncrLocre) != 0) {
        request_reset(ResetController::kLoc);
    }
}

void Pll::set_condition(const PllCondition& condition) {
    if (condition.calibration_failures != condition_.calibration_failures) {
        failures_to_come_ = condition.calibration_failures;
    }
    const bool was_locked = locked();
    const Fault before = condition_.lock;
    condition_ = condition;
    if (condition.lock == before) {
        return;
    }
    if (before != Fault::None) {
        locks_at_ = after_us(condition_.lock_delay_us);
    }
    if (was_locked) {
        lose_lock();
    }
    if (!reference_missing()) {
        return;
    }
    if (!reference_lost_) {
        reference_lost_ = true;
        SPDLOG_INFO("pll: the reference lost at {:.6f} s: self-clocked at {:.0f} MHz until a reset",
                    machine_ != nullptr ? machine_->seconds() : 0.0, kSelfClockedHz / 1e6);
        drive_core_clock();
    }
    lose_reference();
}

void Pll::set_fault(Fault lock) {
    PllCondition condition = condition_;
    condition.lock = lock;
    set_condition(condition);
}

// ---------------------------------------------------------------------- SYNCR

void Pll::write_syncr(uint32_t value) {
    const uint32_t before = syncr_;
    const uint32_t changed = before ^ value;
    const bool was_locked = locked();
    syncr_ = value;
    if ((changed & (kPrediv | kMfd | kRfd)) != 0) {
        SPDLOG_INFO("pll: SYNCR {:08X} (MFD {}, RFD {}, PREDIV {}): f_sys {:.3f} MHz from the 8 MHz reference{}, at "
                    "{:.6f} s",
                    syncr_, mfd_of(syncr_), rfd_of(syncr_), prediv_of(syncr_), programmed_clock_hz() / 1e6,
                    reference_lost_ ? " (self-clocked: not applied)" : "",
                    machine_ != nullptr ? machine_->seconds() : 0.0);
        drive_core_clock();
    }
    enables_changed(changed & value, was_locked);
    synthesizer_changed(before);
}

// An enable acts at once on what is already there (RM table 11-5).
void Pll::enables_changed(uint32_t newly_set, bool was_locked) {
    if ((newly_set & kSyncrLocen) != 0 && reference_missing()) {
        lose_reference();
    } else {
        if ((newly_set & (kSyncrLolirq | kSyncrLocirq | kSyncrLocen)) != 0) {
            count_interrupt_request();
        }
        if ((newly_set & kSyncrLocre) != 0 && (syncr_ & kSyncrLocen) != 0 && (sticky_flags_ & kSynsrLocf) != 0) {
            request_reset(ResetController::kLoc);
        }
    }
    if ((newly_set & kSyncrLolre) != 0 && !was_locked) {
        request_reset(ResetController::kLol);
    }
}

void Pll::synthesizer_changed(uint32_t before) {
    const uint32_t changed = before ^ syncr_;
    const bool modulating = (syncr_ & kSyncrDepth) != 0;
    if (!modulating) {
        calibration_ = Calibration::Off;
    }
    const bool depth = (changed & kSyncrDepth) != 0;
    const bool rate = (changed & kSyncrRate) != 0;
    const bool mfd = (changed & kMfd) != 0;
    const bool prediv = (changed & kPrediv) != 0;

    if (modulating && rate && !depth && !mfd && !prediv) {
        recalibrate_after_rate_change();
    } else if (modulating && (depth || rate || mfd)) {
        start_calibration();
    } else if (prediv) {
        relock("an MFD or PREDIV change",
               prediv_of(syncr_) > prediv_of(before) ? kRelockPredivUpUs : kRelockPredivDownUs);
    } else if (mfd) {
        relock("an MFD or PREDIV change", kRelockMfdUs);
    } else if (depth) {
        relock("the modulation switched off", kRelockModulationOffUs);
    }
}

// A loss of lock on purpose.
void Pll::relock(const char* why, double measured_us) {
    locks_at_ = relock_time(measured_us);
    lock_held_until_ = 0;
    caldone_held_until_ = 0;
    unexpected_loss_at_ = kNever;
    // It sets LOLF only if LOLIRQ is set (RM, the note to table 11-6).
    if ((syncr_ & kSyncrLolirq) != 0) {
        sticky_flags_ |= kSynsrLolf;
        if (errors_logged_++ < kLoggedErrors) {
            SPDLOG_ERROR("pll: {} with LOLIRQ set: LOLF set (the manual: clear LOLIRQ first to avoid the interrupt)",
                         why);
        }
        count_interrupt_request();
    }
    reset_if_lolre();
}

Pll::Calibration Pll::next_calibration() {
    calibrations++;
    if (failures_to_come_ == 0) {
        return Calibration::Passing;
    }
    if (failures_to_come_ > 0) {
        failures_to_come_--;
    }
    failed_calibrations++;
    return Calibration::Failing;
}

void Pll::start_calibration() {
    calibration_ = next_calibration();
    relock("a calibration of the frequency modulation", kCalibrationLockUs);
    calpass_at_ = std::min(after_us(kCalibrationPassUs), locks_at_);
    caldone_at_ = std::min(after_us(kCalibrationDoneUs), locks_at_);
}

void Pll::recalibrate_after_rate_change() {
    calibration_ = next_calibration();
    locks_at_ = relock_time(kRateLockUs);
    const uint64_t loss = std::min(after_us(kRateLossUs), locks_at_);
    lock_held_until_ = loss;
    unexpected_loss_at_ = loss;
    calpass_at_ = now();
    caldone_at_ = std::min(after_us(kRateCaldoneUs), locks_at_);
    caldone_held_until_ = std::min(after_us(kRateCaldoneClearUs), caldone_at_);
    sticky_flags_ |= kSynsrLolf;
    lolf_from_ = loss;
    count_interrupt_request();
    reset_if_lolre();
}

// ---------------------------------------------------------------------- registers

uint32_t Pll::read(uint32_t offset, unsigned size) {
    if (offset + size > kRegistersEnd) {
        mcore::bus_note::beyond_registers();
    }
    const uint64_t both = uint64_t{syncr_} << 32 | synsr();
    uint32_t value = 0;
    for (uint32_t at = offset; at < offset + size; at++) {
        value = (value << 8) | (at < kRegistersEnd ? uint8_t(both >> (8 * (kRegistersEnd - 1 - at))) : 0);
    }
    return value;
}

void Pll::write(uint32_t offset, unsigned size, uint32_t value) {
    if (offset + size > kRegistersEnd) {
        mcore::bus_note::beyond_registers();
    }
    // The bytes written, where they are in both registers.
    uint64_t lanes = 0;
    uint64_t written = 0;
    for (unsigned i = 0; i < size && offset + i < kRegistersEnd; i++) {
        const unsigned shift = 8 * (kRegistersEnd - 1 - (offset + i));
        lanes |= uint64_t{0xFF} << shift;
        written |= uint64_t{uint8_t(value >> (8 * (size - 1 - i)))} << shift;
    }
    sticky_flags_ &= ~uint32_t(written);
    if (offset < kSynsr) {
        in_register_write_ = true;
        write_syncr((syncr_ & ~uint32_t(lanes >> 32)) | uint32_t(written >> 32));
        in_register_write_ = false;
    }
}

void Pll::save(std::vector<uint8_t>& out) const {
    put_value(out, syncr_);
    put_value(out, sticky_flags_);
    put_value(out, condition_.lock);
    put_value(out, condition_.calibration_failures);
    put_value(out, condition_.lock_delay_us);
    put_value(out, reference_lost_);
    put_value(out, calibration_);
    put_value(out, failures_to_come_);
    put_value(out, locks_at_);
    put_value(out, lock_held_until_);
    put_value(out, calpass_at_);
    put_value(out, caldone_at_);
    put_value(out, caldone_held_until_);
    put_value(out, unexpected_loss_at_);
    put_value(out, lolf_from_);
    put_value(out, reset_requests);
    put_value(out, interrupt_requests);
    put_value(out, calibrations);
    put_value(out, failed_calibrations);
}

void Pll::load(const uint8_t*& in) {
    get_value(in, syncr_);
    get_value(in, sticky_flags_);
    get_value(in, condition_.lock);
    get_value(in, condition_.calibration_failures);
    get_value(in, condition_.lock_delay_us);
    get_value(in, reference_lost_);
    get_value(in, calibration_);
    get_value(in, failures_to_come_);
    get_value(in, locks_at_);
    get_value(in, lock_held_until_);
    get_value(in, calpass_at_);
    get_value(in, caldone_at_);
    get_value(in, caldone_held_until_);
    get_value(in, unexpected_loss_at_);
    get_value(in, lolf_from_);
    get_value(in, reset_requests);
    get_value(in, interrupt_requests);
    get_value(in, calibrations);
    get_value(in, failed_calibrations);
}

}  // namespace sim::sc560002
