// The TC8 to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to make one.
#pragma once

#include <array>
#include <memory>
#include <string>

#include "host/board.h"
#include "racegrade_tc8/board/signals.h"
#include "racegrade_tc8/board/tc8.h"
#include "racegrade_tc8/top/target.h"

namespace sim::racegrade_tc8 {

struct Tc8Options {
    std::string flash{};   // a raw image of $8000-$FFFF
    std::string dflash{};  // of the D-Flash; empty: erased
    hcs12::CpuEngine engine = hcs12::kDefaultCpuEngine;
};

// The board with its images in, powered on. Throws std::runtime_error saying what is wrong.
std::unique_ptr<Tc8> make_tc8(const Tc8Options& options);

class Tc8Board final : public common::Board {
   public:
    explicit Tc8Board(const common::BoardSettings& settings);

    Tc8& tc8() {
        return *tc8_;
    }

    common::DebugTarget& target() override {
        return target_;
    }
    common::Engine engine() const override;
    void add_timed(std::shared_ptr<common::Timed> device) override;
    common::CanBus& can_bus(size_t port) override;
    common::CanStatus can_status(size_t port) const override;
    nlohmann::json status() const override;
    void finish() override;

   private:
    std::string flash_out_;
    std::unique_ptr<Tc8> tc8_;
    Tc8Target target_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"flash", "A raw image of its flash, 32768 bytes from $8000", true},
    {"dflash", "A raw image of its D-Flash, 4096 bytes; default erased"},
    {"flash-out", "Write the flash here at the end, with the settings the box stored in it"},
});
inline constexpr auto kCanPorts = std::to_array<common::BoardCanPort>({{"CAN", "can0"}});
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = "racegrade_tc8",
    .summary = "A RaceGrade TC8 thermocouple amplifier running a real one's firmware",
    .options = kOptions,
    .can = kCanPorts,
    .serial = {},
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<Tc8Board>(settings);
    },
    .notes =
        "tc[1].c .. tc[8].c are the thermocouples' temperatures, tc[1].open disconnects one, supply and board.c are the rest "
        "of what it measures. It sends MoTeC E888 frames (0x0F0, 0x0F1) unless its settings say otherwise; the maker's three "
        "programming messages on id 0x08 change them, and --flash-out keeps that.",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::racegrade_tc8
