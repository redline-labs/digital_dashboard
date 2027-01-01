// The clock synthesizer: the status by the times of a unit, its losses, and the resets it asks for.

#include "mctest/test.h"
#include "system_bench.h"

using namespace sim;
using namespace sim::sc560002;
using sim::sc560002::test::SystemBench;
using Lock = PllCondition::Lock;

namespace {

constexpr uint32_t kSyncr = map::kPll;
constexpr uint32_t kSynsr = map::kPll + 4;
constexpr uint32_t kMfd1 = 1u << 23;
constexpr uint32_t kRfd1 = 1u << 19;
constexpr uint32_t kPrediv1 = 1u << 28;
constexpr uint32_t kDepth2 = 2u << 10;
constexpr uint32_t kDepth = Pll::kSyncrDepth;
constexpr uint32_t k80MHz = 0x0300'8860;  // modulated, depth 2, CLKOUT off: what the unit was measured with

// Instead of resets, the causes that they are asked for with: of faults, and of register writes.
struct PllBench : SystemBench {
    PllBench() {
        pll->on_reset = [this](uint8_t cause) { from_faults.push_back(cause); };
        machine.on_reset_request = [this](uint8_t cause) { from_writes.push_back(cause); };
    }

    uint32_t syncr() {
        return read(kSyncr);
    }
    void set_syncr(uint32_t value) {
        write(kSyncr, value);
    }
    uint32_t synsr() {
        return read(kSynsr);
    }
    // The cause that the last write asked for, 0 if it did not.
    uint8_t asked() {
        run_ticks(1);
        const uint8_t cause = from_writes.empty() ? uint8_t{0} : from_writes.back();
        from_writes.clear();
        return cause;
    }
    // Locked at 80 MHz, modulating.
    void start() {
        set_syncr(k80MHz);
        run_us(3000);
        CHECK_EQ(synsr(), 0xFBu);
    }
    // After `us` from now SYNSR reads `before`, and a microsecond or two later `after`.
    bool changes(double us, uint32_t before, uint32_t after) {
        run_us(us - 1);
        const bool as_before = synsr() == before;
        run_us(2);
        return as_before && synsr() == after;
    }

    std::vector<uint8_t> from_faults;
    std::vector<uint8_t> from_writes;
};

}  // namespace

TEST(registers) {
    PllBench b;
    CHECK_EQ(b.syncr(), 0x0110'0000u);
    CHECK_EQ(b.synsr(), 0xF8u);
    CHECK_EQ(b.read(kSynsr, 2), 0u);
    CHECK_EQ(b.read(kSynsr + 2, 2), 0xF8u);
    CHECK_EQ(b.read(kSyncr + 2, 4), 0u);  // the end of one and the beginning of the other
    b.write(kSyncr + 2, 0x80, 1);
    CHECK_EQ(b.syncr(), 0x0110'8000u);
    b.write(kSyncr + 3, 0x01FF'FFFF, 4);  // EXP's low byte, and flags to clear
    CHECK_EQ(b.syncr(), 0x0110'8001u);
    b.write(kSynsr, 0xFFFF, 2);
    b.read(kSynsr + 1, 1);
    CHECK_EQ(b.bad(), 0u);

    CHECK_EQ(b.read(kSynsr + 4), 0u);
    b.write(kSynsr + 4, 0xFF, 1);
    CHECK_EQ(b.read(kSynsr + 2, 4), 0xF8'0000u);  // once for the access
    CHECK_EQ(b.bad(mcore::BadAccessKind::BeyondRegisters), 3u);
    CHECK_EQ(b.bad(), 3u);
}

TEST(core_runs_at_the_clock_of_the_dividers) {
    PllBench b;
    b.machine.reset(0);
    CHECK_EQ(b.machine.core_hz(), 12'000'000u);
    b.set_syncr(k80MHz);
    CHECK_EQ(b.machine.core_hz(), 80'000'000u);
    b.set_syncr(k80MHz + kRfd1);
    CHECK_EQ(b.machine.core_hz(), 40'000'000u);
    b.set_syncr(k80MHz + kPrediv1);
    CHECK_EQ(b.machine.core_hz(), 40'000'000u);
    b.pll->set_syncr_after_reset(k80MHz);
    CHECK_EQ(b.machine.core_hz(), 80'000'000u);
    CHECK_EQ(b.synsr(), 0xFBu);  // its calibration has passed
}

TEST(reset_relocks) {
    PllBench b;
    CHECK(!b.pll->reset_relocks());
    CHECK_EQ(b.pll->reset_relock_us(), 0.0);
    b.set_syncr(b.syncr() | Pll::kSyncrDisclk | 0x3FF | Pll::kSyncrRate);
    CHECK(!b.pll->reset_relocks());
    for (const uint32_t change : {kMfd1, kRfd1, kPrediv1, kDepth2}) {
        b.pll->reset();
        b.set_syncr(b.syncr() ^ change);
        CHECK(b.pll->reset_relocks());
        CHECK_EQ(b.pll->reset_relock_us(), 200.0);
    }
}

// ---------------------------------------------------------------------- the times of a unit

TEST(relock_times) {
    PllBench b;
    b.start();
    b.set_syncr(k80MHz & ~kDepth);
    CHECK_EQ(b.synsr(), 0xE0u);
    CHECK(b.changes(27, 0xE0, 0xF8));

    b.set_syncr(k80MHz);
    CHECK_EQ(b.synsr(), 0xE0u);
    CHECK(b.changes(7, 0xE0, 0xE1));
    CHECK(b.changes(2180 - 8, 0xE1, 0xE3));
    CHECK(b.changes(2610 - 2181, 0xE3, 0xFB));

    b.set_syncr(k80MHz + kRfd1);  // keeps the lock
    CHECK_EQ(b.synsr(), 0xFBu);

    const uint32_t unmodulated = (k80MHz + kRfd1) & ~kDepth;
    b.set_syncr(unmodulated);
    b.run_us(30);
    CHECK_EQ(b.synsr(), 0xF8u);
    for (const uint32_t mfd : {5 * kMfd1, 2 * kMfd1}) {
        b.set_syncr(unmodulated - 6 * kMfd1 + mfd);
        CHECK(b.changes(200, 0xE0, 0xF8));
    }
    b.set_syncr(unmodulated);
    b.run_us(250);
    b.set_syncr(unmodulated | kPrediv1);
    CHECK(b.changes(417, 0xE0, 0xF8));
    b.set_syncr(unmodulated);
    CHECK(b.changes(212, 0xE0, 0xF8));
    CHECK(b.from_faults.empty());
    CHECK(b.from_writes.empty());
}

// An unexpected loss, which the synthesizer recalibrates from.
TEST(rate_change_alone) {
    PllBench b;
    b.start();
    for (const uint32_t syncr : {k80MHz | Pll::kSyncrRate, k80MHz}) {
        b.set_syncr(syncr);
        b.run_us(1);
        CHECK_EQ(b.synsr() & Pll::kSynsrLock, Pll::kSynsrLock);
        b.run_us(1);
        CHECK_EQ(b.synsr(), 0x2E3u);
        CHECK(b.changes(8 - 2, 0x2E3, 0x2E1));
        CHECK(b.changes(2133 - 9, 0x2E1, 0x2E3));
        CHECK(b.changes(2562 - 2134, 0x2E3, 0x2EB));  // LOCKS stays clear
    }
    CHECK_EQ(b.pll->calibrations, 3u);
    b.set_syncr(k80MHz & ~kDepth);  // on purpose: LOCKS comes back
    CHECK(b.changes(27, 0x2E0, 0x2F8));
    b.write(kSynsr + 2, Pll::kSynsrLolf, 2);
    CHECK_EQ(b.synsr(), 0xF8u);
    b.set_syncr((k80MHz & ~kDepth) | Pll::kSyncrRate);  // not modulating: nothing
    CHECK_EQ(b.synsr(), 0xF8u);
    CHECK_EQ(b.asked(), 0u);

    b.start();
    b.set_syncr(k80MHz | Pll::kSyncrLolre | Pll::kSyncrRate);
    CHECK_EQ(b.asked(), ResetController::kLol);
}

// The crystal shorted, with the enables of LOC and of both interrupts.
TEST(loss_of_the_reference) {
    PllBench b;
    const uint32_t enabled = k80MHz | Pll::kSyncrLocen | Pll::kSyncrLolirq | Pll::kSyncrLocirq;
    b.start();
    b.set_syncr(enabled);
    CHECK_EQ(b.synsr(), 0xFBu);

    b.pll->set_fault(Lock::Loc);
    CHECK_EQ(b.synsr(), 0x3E4u);
    CHECK_EQ(b.machine.core_hz(), 20'000'000u);
    b.pll->set_fault(Lock::None);
    CHECK_EQ(b.synsr(), 0x2E4u);
    b.run_us(5000);
    CHECK_EQ(b.synsr(), 0x2E4u);
    b.pll->set_fault(Lock::Loc);
    CHECK_EQ(b.synsr(), 0x3E4u);
    b.pll->set_fault(Lock::None);

    for (const uint32_t syncr : {enabled - kMfd1, enabled}) {
        b.set_syncr(syncr);
        b.run_us(5000);
        CHECK_EQ(b.synsr(), 0x2E4u);
        CHECK_EQ(b.machine.core_hz(), 20'000'000u);
    }
    CHECK(b.from_faults.empty());
    CHECK_EQ(b.asked(), 0u);
    CHECK(b.pll->interrupt_requests > 0);

    b.pll->reset();
    CHECK_EQ(b.synsr(), 0xF8u);
    CHECK_EQ(b.machine.core_hz(), 12'000'000u);

    // A reset while the reference is away does not help.
    b.pll->set_fault(Lock::Loc);
    b.pll->reset();
    CHECK_EQ(b.synsr(), 0xE0u);
    CHECK_EQ(b.machine.core_hz(), 20'000'000u);
}

// ---------------------------------------------------------------------- flags

TEST(losses_set_flags_that_ones_clear) {
    PllBench b;
    b.pll->set_fault(Lock::Unlock);
    CHECK_EQ(b.synsr(), Pll::kSynsrLolf | 0xE0u);
    b.pll->set_fault(Lock::None);
    CHECK_EQ(b.synsr(), Pll::kSynsrLolf | 0xE8u);  // LOCKS waits for a relock on purpose
    b.write(kSynsr, ~Pll::kSynsrLolf);
    CHECK_EQ(b.synsr(), Pll::kSynsrLolf | 0xE8u);
    b.write(kSynsr + 2, 0x0200, 2);
    CHECK_EQ(b.synsr(), 0xE8u);
    b.set_syncr(b.syncr() + kMfd1);
    b.run_us(250);
    CHECK_EQ(b.synsr(), 0xF8u);

    b.pll->set_fault(Lock::Loc);
    CHECK_EQ(b.synsr() & (Pll::kSynsrLoc | Pll::kSynsrLocf), 0u);  // LOCEN is clear
    b.set_syncr(b.syncr() | Pll::kSyncrLocen);
    CHECK_EQ(b.synsr() & (Pll::kSynsrLoc | Pll::kSynsrLocf), Pll::kSynsrLoc | Pll::kSynsrLocf);
    b.pll->set_fault(Lock::None);
    CHECK_EQ(b.synsr() & (Pll::kSynsrLoc | Pll::kSynsrLocf), Pll::kSynsrLocf);
    b.write(kSynsr + 3, Pll::kSynsrLocf, 1);
    CHECK_EQ(b.synsr() & Pll::kSynsrLocf, 0u);

    b.pll->set_fault(Lock::NoLock);
    b.pll->set_fault(Lock::None);
    b.pll->reset();
    CHECK_EQ(b.synsr(), 0xF8u);
    CHECK(b.from_faults.empty());
}

// Counted: a unit raises none.
TEST(interrupt_requests) {
    PllBench b;
    b.pll->set_fault(Lock::Unlock);
    CHECK_EQ(b.pll->interrupt_requests, 0u);
    b.set_syncr(b.syncr() | Pll::kSyncrLolirq);
    CHECK_EQ(b.pll->interrupt_requests, 1u);

    // With LOLIRQ set a loss on purpose sets LOLF too.
    PllBench on_purpose;
    on_purpose.set_syncr(on_purpose.syncr() | Pll::kSyncrLolirq);
    on_purpose.set_syncr(on_purpose.syncr() + kMfd1);
    CHECK_EQ(on_purpose.synsr(), Pll::kSynsrLolf | 0xE0u);
    CHECK_EQ(on_purpose.pll->interrupt_requests, 1u);

    for (const uint32_t enables : {Pll::kSyncrLocen, Pll::kSyncrLocen | Pll::kSyncrLocirq}) {
        PllBench reference;
        reference.set_syncr(reference.syncr() | enables);
        reference.pll->set_fault(Lock::Loc);
        CHECK_EQ(reference.pll->interrupt_requests, enables == Pll::kSyncrLocen ? 0u : 1u);
    }
}

// ---------------------------------------------------------------------- resets

TEST(resets_that_faults_ask_for) {
    PllBench b;
    const auto lose_both = [&b] {
        for (const Lock lock : {Lock::Unlock, Lock::None, Lock::Loc, Lock::None}) {
            b.pll->set_fault(lock);
        }
    };
    b.set_syncr(b.syncr() | Pll::kSyncrDisclk);  // not the enable
    lose_both();
    CHECK(b.from_faults.empty());
    b.pll->reset();

    b.set_syncr(b.syncr() | Pll::kSyncrLolre);
    lose_both();
    CHECK(b.from_faults == (std::vector{ResetController::kLol, ResetController::kLol}));
    b.pll->reset();

    b.from_faults.clear();
    b.set_syncr(b.syncr() | Pll::kSyncrLocen | Pll::kSyncrLocre);
    b.pll->set_fault(Lock::Loc);
    CHECK(b.from_faults == (std::vector{ResetController::kLoc}));
    CHECK_EQ(b.pll->reset_requests, 3u);
    CHECK_EQ(b.asked(), 0u);
}

TEST(resets_that_writes_ask_for) {
    PllBench mfd;
    mfd.set_syncr(mfd.syncr() | Pll::kSyncrLolre);
    CHECK_EQ(mfd.asked(), 0u);
    mfd.set_syncr(mfd.syncr() + kMfd1);
    CHECK_EQ(mfd.asked(), ResetController::kLol);
    CHECK(mfd.from_faults.empty());

    PllBench depth;
    depth.start();
    depth.set_syncr(k80MHz | Pll::kSyncrLolre);
    CHECK_EQ(depth.asked(), 0u);
    depth.set_syncr((k80MHz | Pll::kSyncrLolre) & ~kDepth);
    CHECK_EQ(depth.asked(), ResetController::kLol);

    PllBench without_the_enable;
    without_the_enable.start();
    for (const uint32_t syncr : {k80MHz - kMfd1, k80MHz, k80MHz & ~kDepth}) {
        without_the_enable.set_syncr(syncr);
        CHECK_EQ(without_the_enable.asked(), 0u);
    }

    PllBench unlocked;
    unlocked.pll->set_fault(Lock::NoLock);
    unlocked.set_syncr(unlocked.syncr() | Pll::kSyncrLolre);
    CHECK_EQ(unlocked.asked(), ResetController::kLol);
    unlocked.set_syncr(unlocked.syncr() & ~Pll::kSyncrLolre);
    CHECK_EQ(unlocked.asked(), 0u);

    PllBench lost;
    lost.set_syncr(lost.syncr() | Pll::kSyncrLocen);
    lost.pll->set_fault(Lock::Loc);
    lost.pll->set_fault(Lock::None);
    CHECK_EQ(lost.asked(), 0u);
    lost.set_syncr(lost.syncr() | Pll::kSyncrLocre);
    CHECK_EQ(lost.asked(), ResetController::kLoc);
}

// As the chip is wired.
TEST(loss_resets_the_chip) {
    SystemBench b;
    b.write(kSyncr, k80MHz);
    b.run_us(3000);
    b.write(kSyncr, k80MHz | Pll::kSyncrLolre);
    b.pll->set_fault(Lock::Unlock);
    CHECK_EQ(b.read(map::kReset + 1, 1), uint32_t{ResetController::kLol});
    CHECK_EQ(b.read(kSyncr), 0x0110'0000u);
    b.pll->set_fault(Lock::None);
    b.machine.reset(0);
    b.write(kSyncr, (0x0110'0000 + kMfd1) | Pll::kSyncrLolre);
    CHECK_EQ(b.read(kSyncr), (0x0110'0000 + kMfd1) | Pll::kSyncrLolre);
    b.run_ticks(1);
    CHECK_EQ(b.read(kSyncr), 0x0110'0000u);
}

// ---------------------------------------------------------------------- faults

TEST(calibrations_that_fail) {
    PllBench b;
    const uint32_t off = b.syncr();
    const auto calibrate = [&b, off] {
        b.set_syncr(off);
        b.set_syncr(off | kDepth2);
        return b.synsr() & (Pll::kSynsrLock | Pll::kSynsrCaldone | Pll::kSynsrCalpass);
    };
    PllCondition condition{.lock_delay_us = 0};
    b.pll->set_condition(condition);
    CHECK_EQ(calibrate(), 0xBu);
    b.set_syncr(off);
    CHECK_EQ(b.synsr() & 0xB, 0x8u);

    condition.calibration_failures = 2;
    b.pll->set_condition(condition);
    for (const uint32_t expected : {0xAu, 0xAu, 0xBu, 0xBu}) {
        CHECK_EQ(calibrate(), expected);
    }
    CHECK_EQ(b.pll->calibrations, 5u);
    CHECK_EQ(b.pll->failed_calibrations, 2u);

    condition.calibration_failures = -1;
    b.pll->set_condition(condition);
    for (int i = 0; i < 20; i++) {
        CHECK_EQ(calibrate(), 0xAu);
    }
    condition.calibration_failures = 0;
    b.pll->set_condition(condition);
    CHECK_EQ(calibrate(), 0xBu);
}

TEST(lock_delay) {
    PllBench b;
    const PllCondition slow{.lock_delay_us = 200};
    b.pll->set_condition(slow);
    b.set_syncr(b.syncr() | 1u << 10);  // 2.6 ms on a unit
    CHECK_EQ(b.synsr(), 0xE0u);
    b.run_us(10);
    CHECK_EQ(b.synsr(), 0xE1u);
    CHECK(b.changes(190, 0xE1, 0xFB));  // CALDONE no later than the lock

    b.pll->set_condition({.lock = Lock::Unlock, .lock_delay_us = 200});
    b.pll->set_condition(slow);
    CHECK_EQ(b.synsr() & Pll::kSynsrLock, 0u);
    b.run_us(201);
    CHECK_EQ(b.synsr() & (Pll::kSynsrLock | Pll::kSynsrLocks), Pll::kSynsrLock);
}

TEST(fault_point) {
    PllBench b;
    const auto attach = [&b](const std::string& effect, double value) {
        common::FaultRecord fault = test::fault("soc.pll.lock", effect, test::window(1, 2));
        fault.effect.value = value;
        b.faults.attach(fault);
    };
    attach("nolock", 0);
    attach("loc", 0);
    attach("calfail", -3);
    attach("lockdelay", 50);
    b.faults.commit();
    b.faults.tick(1, b.pll->lock_point().phase());
    CHECK(b.pll->fault() == Lock::Loc);
    CHECK_EQ(b.machine.core_hz(), 20'000'000u);
    b.faults.tick(2, b.pll->lock_point().phase());
    CHECK(b.pll->fault() == Lock::None);

    PllCondition condition;
    common::Effect effect;
    effect.code = uint8_t(PllEffect::CalibrationFails);
    effect.value = -3;
    CHECK(apply_effect(condition, effect, {}));
    effect.code = uint8_t(PllEffect::LockDelay);
    effect.value = 50;
    CHECK(apply_effect(condition, effect, {}));
    CHECK(condition == (PllCondition{.calibration_failures = -1, .lock_delay_us = 50}));
    effect.value = -1;
    CHECK(!apply_effect(condition, effect, {}));
}

// ---------------------------------------------------------------------- snapshots

TEST(snapshot_in_a_calibration) {
    PllBench b;
    b.start();
    b.set_syncr(k80MHz | Pll::kSyncrRate);
    b.run_us(5);
    const auto during = b.machine.snapshot();
    const auto rest = [&b] {
        std::vector<uint32_t> statuses;
        for (const double us : {1.0, 10.0, 2200.0, 400.0}) {
            b.run_us(us);
            statuses.push_back(b.synsr());
        }
        return statuses;
    };
    const auto statuses = rest();
    b.pll->set_fault(Lock::Loc);
    b.set_syncr(0);
    b.machine.restore(during);
    CHECK(b.pll->fault() == Lock::None);
    CHECK_EQ(b.syncr(), k80MHz | Pll::kSyncrRate);
    CHECK(rest() == statuses);
}
