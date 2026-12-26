// A Grayhill 3K keypad: its ATmega32C1, the keys and the indicators on it, and its CAN bus.
//
// Which variant it is -- how many keys, and what is wired where (board/wiring.h) -- is given once, when it is built. The
// firmware reads its own variant from the EEPROM; the two have to agree, and a keypad whose firmware shifts out another
// number of indicators than its board has says so.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "atmega32c1/soc.h"
#include "common/can_bus.h"
#include "grayhill3k/board/wiring.h"

namespace sim::grayhill3k {

inline constexpr uint64_t kClockHz = 8'000'000;

// The keys and the indicators: what the pins mean. A part of the machine, so that snapshots hold it.
class Panel final : public common::Timed {
   public:
    Panel(atmega32c1::Atmega32c1& soc, const Wiring& wiring);

    const Wiring& wiring() const {
        return wiring_;
    }

    // Keys from 0.
    void set_key(size_t key, bool pressed);
    bool key(size_t key) const {
        return ((pressed_ >> key) & 1) != 0;
    }

    // What an eye sees: the indicator's row was on with its line low within the last few refreshes. Whatever its
    // brightness, which is the PWM's.
    bool lit(size_t key, size_t indicator) const;
    // 0 to 1: the part of the time the PWM outputs have the indicators and the backlight on.
    double indicator_brightness() const;
    double backlight() const;

    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void on_output(Port port, uint8_t before, uint8_t after, uint64_t now);
    void drive_input(size_t input);
    void drive_register();
    uint32_t inputs_low() const;  // by input: its key is pressed

    atmega32c1::Atmega32c1& soc_;
    const Wiring& wiring_;
    uint32_t pressed_ = 0;  // by key

    // the indicators' shift register: what is in it and, a clock behind, at its outputs
    uint32_t shift_ = 0xFFFF'FFFF;
    uint32_t outputs_ = 0xFFFF'FFFF;
    uint32_t clocks_ = 0;  // since a row went off
    uint8_t rows_on_ = 0;
    struct Shown {
        uint64_t until = 0;  // when the row went off
        uint32_t outputs = 0xFFFF'FFFF;
        bool ever = false;
        std::array<uint8_t, 3> unused{};  // (common/snapshot_io.h)
    };
    std::array<Shown, kIndicatorsPerKey> shown_{};
    bool mismatch_reported_ = false;
    uint32_t refreshes_ = 0;

    uint8_t key_shift_ = 0xFF;  // the parallel-in register, next bit in bit 7
};

struct KeypadConfig {
    const Wiring* wiring = find_variant("15");
    avr::Engine engine = avr::kDefaultEngine;
};

class Keypad {
   public:
    explicit Keypad(const KeypadConfig& config = {});

    atmega32c1::Atmega32c1 soc;
    common::CanBus can_bus;
    common::Part<Panel> panel;

    avr::Machine& m() {
        return soc.m;
    }

    // Raw images of the flash and the EEPROM. Throw std::invalid_argument if larger than the memory.
    void load_flash(std::span<const uint8_t> image);
    void load_eeprom(std::span<const uint8_t> image);
    // The SRAM cleared, then the reset a supply that comes up gives.
    void power_on();
};

// A whole file. Throws std::runtime_error naming it.
std::vector<uint8_t> read_file(const std::string& path);

}  // namespace sim::grayhill3k
