// The MK60E5 in its car to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to
// make one.
#pragma once

#include <array>
#include <memory>
#include <string>

#include "host/board.h"
#include "mk60e5/top/signals.h"
#include "mk60e5/top/target.h"
#include "mk60e5/top/unit.h"

namespace sim::mk60e5 {

// Throws common::SettingsError or std::runtime_error saying what is wrong.
std::unique_ptr<Unit> make_unit(const common::BoardSettings& settings);

class Mk60e5Board final : public common::Board {
   public:
    explicit Mk60e5Board(const common::BoardSettings& settings);

    Unit& unit() {
        return *unit_;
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
    std::string eeprom_out_;
    std::unique_ptr<Unit> unit_;
    UnitTarget target_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"image", "Its flash: a programming file (.0pa), an ELF, or a raw image of all 1.5 MiB", true},
    {"eeprom", "A raw image of its EEPROM, 2048 bytes; default that of a unit that was taught in a car"},
    {"eeprom-out", "Write the EEPROM here at the end, with what the unit stored in it"},
    {"speed", "The car's speed at the start, in km/h (default 0)", false, "0"},
    {"without",
     "ECUs of the car whose frames something else sends, comma-separated: dme, gearbox, cas, steer_sensor, "
     "sensor_cluster, others, or all"},
});
inline constexpr auto kCanPorts = std::to_array<common::BoardCanPort>({{"PTCAN", "can0"}, {"FCAN", ""}});
static_assert(kCanPorts.size() == kBuses);
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = "mk60e5",
    .summary = "A Continental MK60E5 brake controller (ABS, DSC) in a simulated car",
    .options = kOptions,
    .can = kCanPorts,
    .serial = {},
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<Mk60e5Board>(settings);
    },
    .notes =
        "The car drives itself: set driver.*, road.* and supply.* and it answers, brakes and all. driver.cruise holds a "
        "speed. The frames of the car's other ECUs come from here until --without or send.* switches an ECU's off, "
        "which it must be where a real one or another simulation sends them. A reset is of the unit alone: the car goes "
        "on. An image without a boot loader starts as one would have left it.",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::mk60e5
