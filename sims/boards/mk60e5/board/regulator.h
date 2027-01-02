// The unit's supply: terminal 30 (KL30, the battery) and terminal 15 (KL15, the ignition), and the part of the valve
// ASIC that makes the microcontroller's supply of them: a regulator, the ignition input and a self-hold.
//
//   The regulator  starts at 5.85 V and stops below 5.5 V (measured), while KL15 is high or the self-hold is set.
//   The self-hold  is set at every power-up. Bit 5 of the ASIC's register 0x260 written 1 releases it, but not while
//                  KL15 is high (measured). That bit 5 is what releases it with KL15 low is inferred.
//
// The chips of the board are joined to it by the nets below. At a loss of the supply each loses its own state.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "common/faults.h"
#include "common/net.h"
#include "common/timed.h"
#include "sc560002/reset_controller.h"

namespace sim::mk60e5 {

class Regulator : public common::Timed {
   public:
    // `site`: where the fault point registers (.hold).
    explicit Regulator(const common::FaultSite& site = {});
    common::FaultPointBase& hold_point() {
        return hold_fault_;
    }
    // Without a clock the time is 0 and no cut comes.
    void connect_clock(common::Clock clock) {
        clock_ = std::move(clock);
    }

    // The regulator's output. Its listeners are told in the order they were added: the microcontroller's reset block
    // comes last, so that its power-on finds the other chips supplied.
    common::Net<bool>& power_good() {
        return good_;
    }
    // KL15 as the ASIC and the ports see it.
    common::Net<bool>& ignition() {
        return ignition_;
    }
    // The volts of KL30 at the unit, which a cut takes to 0: the ASIC's converter and the valves' supply.
    common::Net<double>& rail() {
        return rail_;
    }

    // KL30 and KL15 from the time `at` on, which is not after the present.
    void set_inputs(double kl30, bool kl15, uint64_t at);
    // After the wiring: tells the listeners of ignition() and rail() the levels to begin with.
    void init();

    // A write to the ASIC's register number `index`, its address / 8.
    void asic_write(uint32_t index, uint16_t value);
    static constexpr uint32_t kAsicRegHoldIndex = 0x260 >> 3;
    static constexpr uint16_t kAsicHoldRelease = 0x20;

    // A supply cut in an EEPROM write, for a test of what it leaves. At the first write cycle that starts at `after`
    // seconds or later, and with `block` at the first that writes into it, KL30 falls to 0 when `fraction` of the cycle
    // has passed, and comes back `off_for` seconds later.
    struct EepromRange {
        uint32_t address = 0;
        uint32_t size = 0;
    };
    void cut_on_write(double after, double fraction, double off_for, std::optional<EepromRange> block = {});
    // For Eeprom::on_cycle.
    void write_cycle_started(uint64_t start, uint64_t end, std::optional<uint32_t> address);

    // The thresholds, in volts.
    double v_on = 5.85;
    double v_off = 5.5;

    // A fault: the self-hold ignores its release.
    void set_hold_stuck(bool stuck) {
        hold_stuck_ = stuck;
    }

    // The inputs as they were set; a cut does not show in them.
    double kl30() const {
        return kl30_;
    }
    bool kl15() const {
        return kl15_;
    }
    bool hold() const {
        return hold_;
    }
    bool on() const {
        return on_;
    }
    uint64_t releases() const {
        return releases_;
    }
    uint64_t refused_count() const {
        return refused_;
    }

    // What happened, for a run's summary: the first 1000 events.
    enum class EventKind : uint8_t {
        PowerOff = 0,
        PowerOn = 1,
        Reset = 2,  // of the microcontroller; `cause` is its RSR
        HoldReleased = 3,
        ReleaseRefused = 4,  // the first time
        BootLoaderEntered = 5,
    };
    struct Event {
        double t;  // seconds
        EventKind kind;
        uint8_t cause;
    };
    const std::vector<Event>& log() const {
        return log_;
    }
    // Every event, those past the log's length too.
    uint64_t event_count() const {
        return events_;
    }
    void note(EventKind kind, uint8_t cause);
    // For ResetController::on_event.
    void note(sc560002::ResetEvent event, uint8_t cause);

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Cut {
        bool armed = false;
        double after = 0;
        double fraction = 0.5;
        double off_for = 1;
        std::optional<EepromRange> block;
        uint64_t at = kNever;    // once it is decided
        uint64_t back = kNever;  // once it has begun
    };

    uint64_t now() const;
    double volts() const {
        return cut_low_ ? 0.0 : kl30_;
    }
    void change_inputs_at(uint64_t at);
    void update();
    void refuse_release();

    common::Clock clock_;
    common::Net<bool> good_{true};
    common::Net<bool> ignition_{true};
    common::Net<double> rail_{13.5};
    double kl30_ = 13.5;
    bool kl15_ = true;
    bool hold_ = true;
    bool on_ = true;
    bool hold_stuck_ = false;
    common::FaultPoint<bool> hold_fault_;
    std::vector<Event> log_;  // the first 1000
    uint64_t events_ = 0;     // all of them: the salt of the next power-on's undefined RAM
    uint64_t releases_ = 0;
    uint64_t refused_ = 0;
    Cut cut_;
    bool cut_low_ = false;
    // The time of the change of an input while its listeners are told, kNever otherwise (so never in a snapshot).
    uint64_t input_time_ = kNever;
};

}  // namespace sim::mk60e5
