// A RaceGrade TC8: its MC9S12P32, what is on the converter's inputs, and its CAN bus.
#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "common/can_bus.h"
#include "common/part.h"
#include "mc9s12p/soc.h"
#include "racegrade_tc8/board/wiring.h"
#include "racegrade_tc8/board/analog.h"

namespace sim::racegrade_tc8 {

// The outside world at the connector and on the board. A part of the machine, so that snapshots hold it.
class Inputs final : public common::Timed {
   public:
    Inputs() : common::Timed("board.inputs") {
    }

    std::array<double, kThermocouples> celsius = filled(20.0);
    std::array<bool, kThermocouples> open{};
    double supply = 13.8;      // V
    double board_celsius = 30;

    // The voltage on ANn.
    double pin_volts(size_t channel) const;

    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    // What the last conversion of each channel worked out: the firmware converts far more often than an input changes.
    struct Known {
        double celsius = 0;
        double volts = amplifier_volts(0);
    };
    mutable std::array<Known, kThermocouples> known_{};

    static constexpr std::array<double, kThermocouples> filled(double value) {
        std::array<double, kThermocouples> all{};
        all.fill(value);
        return all;
    }
};

struct Config {
    hcs12::CpuEngine engine = hcs12::kDefaultCpuEngine;
};

class Tc8 {
   public:
    explicit Tc8(const Config& config = {});

    mc9s12p::Mc9s12p soc;
    common::CanBus can_bus;
    common::Part<Inputs> inputs;

    hcs12::Machine& m() {
        return soc.m;
    }

    // Raw images of the flash ($8000-$FFFF) and the D-Flash. Throw std::invalid_argument if another size.
    void load_flash(std::span<const uint8_t> image);
    void load_dflash(std::span<const uint8_t> image);
    // The flash as it is now, with what the firmware programmed.
    std::span<const uint8_t> flash() const {
        return soc.flash->pflash();
    }
    void power_on();
};

// The part of the flash that is the program ($C000-$FFFF): in front of it the firmware keeps its settings, which CAN
// messages change.
std::span<const uint8_t> code_of(const Tc8& tc8);

}  // namespace sim::racegrade_tc8
