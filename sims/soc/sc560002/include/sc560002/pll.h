// The clock synthesizer at 0xDC0000, and how it loses its lock or its reference. The registers are those of the
// MPC5554's FMPLL (RM 11.3.1). Bits are numbered from the lowest here; the manual numbers them from the highest.
//
//   +0  SYNCR  PREDIV 30:28, MFD 27:23, RFD 21:19, LOCEN 18, LOLRE 17, LOCRE 16, DISCLK 15, LOLIRQ 14, LOCIRQ 13,
//              RATE 12, DEPTH 11:10, EXP 9:0. 0x01100000, 12 MHz, after a reset.
//   +4  SYNSR  LOLF 9 and LOCF 2, which 1 clears; LOC 8, MODE 7, PLLSEL 6, PLLREF 5, LOCKS 4, LOCK 3, CALDONE 1 and
//              CALPASS 0, read only
//
// That LOLRE is bit 17 has been measured. The places of the other control bits are the MPC5554's.
//
// The core's clock is 8 MHz x (MFD + 4) / ((PREDIV + 1) x 2^RFD) from the write on, lock or no lock. The modulation
// that DEPTH, RATE and EXP set up, about 1 % of the clock, is left out, but not the calibration that starts it. DISCLK
// has no effect: there is no CLKOUT.
//
// The lock. Software loses it on purpose by a change of MFD or PREDIV, or of DEPTH, to 0 too: LOCK and LOCKS clear
// until the relock, and the calibration's bits with them. A change of RFD keeps it. All other losses are unexpected:
// they set LOLF, and LOCKS stays clear over the relock until the next loss on purpose. A change of RATE alone while
// modulating is one (measured). CALPASS stays set once a calibration has passed.
//
// The reference. Without it the synthesizer clocks itself: the core runs at 20 MHz and nothing but a reset brings the
// lock back (measured). LOCEN lets LOC and LOCF tell.
//
// A reset is asked for, through `on_reset`, by any loss of lock with LOLRE set or by setting LOLRE without a lock, and
// by a loss of the reference with LOCEN and LOCRE set or by setting LOCRE with LOCF set. After it the synthesizer is
// locked and the flags are clear. The interrupts that LOLIRQ and LOCIRQ should enable never came on a unit, at any
// level; they are counted.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common/faults.h"
#include "mcore/device.h"
#include "sc560002/map.h"

namespace sim::sc560002 {

// What the fault point SITE.lock makes of the synthesizer. Only Loc changes the core's clock.
struct PllCondition {
    enum class Lock : uint8_t {
        None,
        NoLock,  // it never locks
        Unlock,  // it has lost the lock
        Loc,     // it has lost its reference
    };

    Lock lock = Lock::None;
    int calibration_failures = 0;  // how many of the next calibrations fail; negative: all
    double lock_delay_us = -1;     // what each relock takes; negative: what it takes on a unit

    bool operator==(const PllCondition&) const = default;
};

class Pll final : public mcore::Device {
   public:
    static constexpr std::array<mcore::DeviceRegister, 2> kRegisters{{
        {"SYNCR", 0x0, 4},
        {"SYNSR", 0x4, 4},
    }};

    static constexpr uint32_t kSyncrLocen = 1u << 18;   // detects the loss of the reference
    static constexpr uint32_t kSyncrLolre = 1u << 17;   // a loss of lock resets
    static constexpr uint32_t kSyncrLocre = 1u << 16;   // a loss of the reference resets
    static constexpr uint32_t kSyncrDisclk = 1u << 15;  // CLKOUT off
    static constexpr uint32_t kSyncrLolirq = 1u << 14;
    static constexpr uint32_t kSyncrLocirq = 1u << 13;
    static constexpr uint32_t kSyncrRate = 1u << 12;
    static constexpr uint32_t kSyncrDepth = 3u << 10;

    static constexpr uint32_t kSynsrLolf = 1u << 9;
    static constexpr uint32_t kSynsrLoc = 1u << 8;
    static constexpr uint32_t kSynsrMode = 1u << 7;    // reads 1: the clock is the synthesizer's
    static constexpr uint32_t kSynsrPllsel = 1u << 6;  // reads 1
    static constexpr uint32_t kSynsrPllref = 1u << 5;  // reads 1: the reference is a crystal (measured)
    static constexpr uint32_t kSynsrLocks = 1u << 4;
    static constexpr uint32_t kSynsrLock = 1u << 3;
    static constexpr uint32_t kSynsrLocf = 1u << 2;
    static constexpr uint32_t kSynsrCaldone = 1u << 1;
    static constexpr uint32_t kSynsrCalpass = 1u << 0;

    using Fault = PllCondition::Lock;

    static mcore::Placement placement() {
        return {.base = map::kPll, .size = map::kPage};
    }

    explicit Pll(const common::FaultSite& site = {});

    // Asked with the cause as an RSR bit, for a fault. A register write asks with Machine::request_reset().
    std::function<void(uint8_t cause)> on_reset;

    // What SYNCR is after a reset, for a run that starts behind a boot loader. Resets at once.
    void set_syncr_after_reset(uint32_t syncr) {
        syncr_after_reset_ = syncr;
        reset();
    }
    // Whether a reset now has to wait for the synthesizer, which goes back to other dividers or another depth; and how
    // long, in microseconds. (Measured: a software reset from 24 or 80 MHz took 0.18 ms more than from 12 MHz.)
    bool reset_relocks() const;
    double reset_relock_us() const;

    void set_condition(const PllCondition& condition);
    void set_fault(Fault lock);  // that part of the condition alone
    Fault fault() const {
        return condition_.lock;
    }
    common::FaultPointBase& lock_point() {
        return lock_fault_;
    }

    uint32_t synsr() const;
    uint8_t status() const {
        return uint8_t(synsr());
    }
    double programmed_clock_hz() const;  // what SYNCR says
    bool loss_reset_enabled() const {
        return (syncr_ & kSyncrLolre) != 0;
    }

    uint64_t reset_requests = 0;
    uint64_t interrupt_requests = 0;
    uint64_t calibrations = 0;  // started
    uint64_t failed_calibrations = 0;

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }

   private:
    enum class Calibration : uint8_t { Off, Passing, Failing };  // whether it runs or is over, by the times

    uint64_t now() const;
    uint64_t after_us(double us) const;
    uint64_t relock_time(double measured_us) const;
    void drive_core_clock();

    bool locked() const;
    bool reference_missing() const {
        return condition_.lock == Fault::Loc;
    }

    void write_syncr(uint32_t value);
    void enables_changed(uint32_t newly_set, bool was_locked);
    void synthesizer_changed(uint32_t before);
    void relock(const char* why, double measured_us);
    void start_calibration();
    void recalibrate_after_rate_change();
    Calibration next_calibration();

    void lose_lock();
    void lose_reference();
    void reset_if_lolre();
    void request_reset(uint8_t cause);
    void count_interrupt_request();

    common::FaultPoint<PllCondition> lock_fault_;

    uint32_t syncr_;
    uint32_t syncr_after_reset_;
    uint32_t sticky_flags_ = 0;  // LOLF, LOCF
    PllCondition condition_;
    bool reference_lost_ = false;  // clocks itself until a reset
    Calibration calibration_ = Calibration::Off;
    int failures_to_come_ = 0;

    // Ticks. The status follows from these.
    uint64_t locks_at_ = 0;
    uint64_t lock_held_until_ = 0;  // before that LOCK still reads 1, whatever locks_at_ says
    uint64_t calpass_at_ = 0;
    uint64_t caldone_at_ = 0;
    uint64_t caldone_held_until_ = 0;
    uint64_t unexpected_loss_at_ = kNever;  // from then on LOCKS reads 0
    uint64_t lolf_from_ = 0;                // from when a LOLF in sticky_flags_ reads 1

    bool in_register_write_ = false;
    uint64_t errors_logged_ = 0;
};

enum class PllEffect : uint8_t {
    NoLock = uint8_t(Pll::Fault::NoLock),
    Unlock = uint8_t(Pll::Fault::Unlock),
    Loc = uint8_t(Pll::Fault::Loc),
    CalibrationFails,
    LockDelay,
};
inline constexpr std::array kPllEffects = {
    common::named("nolock", PllEffect::NoLock), common::named("unlock", PllEffect::Unlock),
    common::named("loc", PllEffect::Loc), common::named("calfail", PllEffect::CalibrationFails),
    common::named("lockdelay", PllEffect::LockDelay)};

// Effect::value is the count of calfail and the microseconds of lockdelay. Of the first three the last one holds.
bool apply_effect(PllCondition& condition, const common::Effect& effect, const common::FaultContext&);

}  // namespace sim::sc560002
