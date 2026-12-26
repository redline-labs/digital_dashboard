// The Black Box to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to make one.
#pragma once

#include <array>
#include <memory>
#include <string>
#include <string_view>

#include "blackbox/board/blackbox.h"
#include "blackbox/board/signals.h"
#include "blackbox/top/target.h"
#include "host/board.h"

namespace sim::blackbox {

struct BlackboxOptions {
    std::string dump{};    // the directory with flash_C00000.bin and the others
    std::string eeprom{};  // a raw image; empty: erased
    c166::Engine engine = c166::kDefaultEngine;
};

// The board with its images in, powered on. Throws std::runtime_error saying what is wrong.
std::unique_ptr<Blackbox> make_blackbox(const BlackboxOptions& options);

class BlackboxBoard final : public common::Board {
   public:
    explicit BlackboxBoard(const common::BoardSettings& settings);

    Blackbox& blackbox() {
        return *box_;
    }

    common::DebugTarget& target() override {
        return target_;
    }
    common::Engine engine() const override;
    void add_timed(std::shared_ptr<common::Timed> device) override;
    common::CanBus& can_bus(size_t port) override;
    common::CanStatus can_status(size_t port) const override;
    std::vector<uint8_t> take_serial(size_t port) override;
    void send_serial(size_t port, std::span<const uint8_t> bytes) override;
    nlohmann::json status() const override;
    void add_methods(common::ControlMethods& methods) override;
    void finish() override;

   private:
    std::string eeprom_out_;
    std::unique_ptr<Blackbox> box_;
    BlackboxTarget target_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"dump", "The directory of a unit's flash dump (flash_C00000.bin and the others)", true},
    {"eeprom", "A raw image of its EEPROM, 512 bytes; default erased"},
    {"eeprom-out", "Write the EEPROM here at the end, with what the box stored in it"},
});
inline constexpr auto kCanPorts = std::to_array<common::BoardCanPort>({{"CAN", "can0"}});
inline constexpr auto kSerialPorts = std::to_array<std::string_view>({"USB"});
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = kBoard,
    .summary = "A Turbosmart Black Box wastegate controller running a real one's firmware",
    .options = kOptions,
    .can = kCanPorts,
    .serial = kSerialPorts,
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<BlackboxBoard>(settings);
    },
    .notes =
        "inputs lists its analog and PWM inputs, input.set changes one, as writing its name does. The serial port is the "
        "one behind its USB connector. `sim study blackbox` has its code as C.",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::blackbox
