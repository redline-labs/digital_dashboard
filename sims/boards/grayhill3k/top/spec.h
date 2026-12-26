// The keypad to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to make one; and
// the agent methods for what a hand and an eye do with a keypad.
#pragma once

#include <array>
#include <memory>
#include <string>
#include <string_view>

#include "grayhill3k/board/keypad.h"
#include "grayhill3k/board/signals.h"
#include "grayhill3k/top/target.h"
#include "host/board.h"

namespace sim::grayhill3k {

inline constexpr std::string_view kDefaultVariant = "15";

struct KeypadOptions {
    std::string flash{};   // a raw image
    std::string eeprom{};  // likewise; empty: erased
    std::string variant{kDefaultVariant};
    avr::Engine engine = avr::kDefaultEngine;
};

// The board with its images in, powered on. Throws std::runtime_error saying what is wrong.
std::unique_ptr<Keypad> make_keypad(const KeypadOptions& options);

class KeypadBoard final : public common::Board {
   public:
    explicit KeypadBoard(const common::BoardSettings& settings);

    Keypad& keypad() {
        return *keypad_;
    }

    common::DebugTarget& target() override {
        return target_;
    }
    common::Engine engine() const override;
    void add_timed(std::shared_ptr<common::Timed> device) override;
    common::CanBus& can_bus(size_t port) override;
    common::CanStatus can_status(size_t port) const override;
    nlohmann::json status() const override;
    void add_methods(common::ControlMethods& methods) override;
    void finish() override;

   private:
    // Lets go of the keys that were pressed for a while; in the machine, so that snapshots hold it.
    class Release;

    nlohmann::json keys() const;
    nlohmann::json leds() const;
    size_t key_param(const nlohmann::json& params) const;

    std::string eeprom_out_;
    std::unique_ptr<Keypad> keypad_;
    KeypadTarget target_;
    std::shared_ptr<Release> release_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"flash", "A raw image of the keypad's flash", true},
    {"eeprom", "A raw image of its EEPROM; default erased"},
    {"eeprom-out", "Write the EEPROM here at the end, with what the keypad stored in it"},
    {"variant", "The board: 8, 8b, 12, 15 or 20 keys (default 15); the EEPROM must be of the same", false,
     kDefaultVariant},
});
inline constexpr auto kCanPorts = std::to_array<common::BoardCanPort>({{"CAN", "can0"}});
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = "grayhill3k",
    .summary = "A Grayhill 3K CANopen keypad running a real one's firmware",
    .options = kOptions,
    .can = kCanPorts,
    .serial = {},
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<KeypadBoard>(settings);
    },
    .notes =
        "key.press and key.set work its keys, leds reads its indicators and brightnesses. The CANopen master is yours to be: "
        "it says nothing but its boot-up until it is started (NMT).",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::grayhill3k
