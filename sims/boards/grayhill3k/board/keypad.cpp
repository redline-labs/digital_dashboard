#include "grayhill3k/board/keypad.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "common/snapshot_io.h"

namespace sim::grayhill3k {

namespace {

// A row is refreshed every few milliseconds; one that has not been for this long is dark.
constexpr uint64_t kPersistence = kClockHz / 50;

// ATmega32C1 fuses: a 4 KB boot section, and reset goes to it.
constexpr atmega32c1::Fuses kFuses{.boot_start = 0x3800, .reset_to_boot = true};

constexpr uint8_t mask(Pin pin) {
    return uint8_t(1u << pin.bit);
}

constexpr bool rises(Pin pin, uint8_t before, uint8_t after) {
    return (~before & after & mask(pin)) != 0;
}

}  // namespace

Panel::Panel(atmega32c1::Atmega32c1& soc, const Wiring& wiring) : Timed("panel"), soc_(soc), wiring_(wiring) {
    soc_.ports->on_output = [this](Port port, uint8_t before, uint8_t after, uint64_t now) {
        on_output(port, before, after, now);
    };
    uint8_t rows = 0;
    for (const Pin& row : kIndicatorRows) {
        rows |= mask(row);
    }
    std::array<uint8_t, 4> rising{};
    std::array<uint8_t, 4> falling{};
    rising[size_t(kIndicatorClock.port)] |= mask(kIndicatorClock);
    rising[size_t(kIndicatorRows[0].port)] |= rows;
    falling[size_t(kIndicatorRows[0].port)] |= rows;
    if (wiring_.key_register) {
        const KeyRegister& r = *wiring_.key_register;
        rising[size_t(r.clock.port)] |= mask(r.clock);
        rising[size_t(r.shift.port)] |= mask(r.shift);
        falling[size_t(r.shift.port)] |= mask(r.shift);
    }
    for (size_t port = 0; port < rising.size(); port++) {
        soc_.ports->listen(Port(port), rising[port], falling[port]);
    }
}

uint32_t Panel::inputs_low() const {
    uint32_t low = 0;
    for (size_t input = 0; input < wiring_.keys; input++) {
        low |= ((pressed_ >> wiring_.key_of_input[input]) & 1u) << input;
    }
    return low;
}

void Panel::drive_input(size_t input) {
    const bool low = ((inputs_low() >> input) & 1) != 0;
    // an open key leaves the pin to its pull-up
    soc_.ports->drive(kKeyInputs[input], low ? std::optional<bool>(false) : std::nullopt);
}

void Panel::drive_register() {
    const KeyRegister& r = *wiring_.key_register;
    if (!soc_.ports->level(r.shift)) {
        key_shift_ = uint8_t(~(inputs_low() >> r.first_input));  // transparent while it loads
    }
    soc_.ports->drive(r.data, (key_shift_ & 0x80) != 0);
}

void Panel::set_key(size_t key, bool pressed) {
    if (key >= wiring_.keys) {
        throw std::out_of_range("grayhill3k: no such key");
    }
    pressed_ = pressed ? pressed_ | (1u << key) : pressed_ & ~(1u << key);
    for (size_t input = 0; input < wiring_.direct_inputs; input++) {
        if (wiring_.key_of_input[input] == key) {
            drive_input(input);
        }
    }
    if (wiring_.key_register) {
        drive_register();
    }
}

void Panel::on_output(Port port, uint8_t before, uint8_t after, uint64_t now) {
    if (port == kIndicatorClock.port && rises(kIndicatorClock, before, after)) {
        outputs_ = shift_;
        shift_ = (shift_ << 1) | ((after & mask(kIndicatorData)) ? 1u : 0u);
        clocks_++;
    }
    if (port != Port::D) {
        return;
    }
    static_assert(kIndicatorRows[0].port == Port::D && kIndicatorRows[1].port == Port::D &&
                  kIndicatorRows[2].port == Port::D && KeyRegister{}.shift.port == Port::D &&
                  KeyRegister{}.clock.port == Port::D);
    const auto pulled_low = uint8_t(soc_.ports->outputs(Port::D) & ~after);
    for (size_t row = 0; row < kIndicatorsPerKey; row++) {
        const auto bit = uint8_t(1u << row);
        const bool was_on = (rows_on_ & bit) != 0;
        const bool on = (pulled_low & mask(kIndicatorRows[row])) != 0;
        if (on == was_on) {
            continue;
        }
        rows_on_ = uint8_t(rows_on_ ^ bit);
        if (on) {
            // the register holds one row's worth, and one clock more brought it to the outputs
            if (clocks_ != 0 && clocks_ != wiring_.positions + 1 && ++refreshes_ > 3 && !mismatch_reported_) {
                mismatch_reported_ = true;
                SPDLOG_WARN("grayhill3k: the firmware shifts {} indicators a row and this board (variant {}) has {}: "
                            "is the EEPROM another variant's, or erased?",
                            clocks_ - 1, wiring_.name, wiring_.positions);
            }
            clocks_ = 0;
        } else {
            shown_[row] = {.until = now, .outputs = outputs_, .ever = true};
        }
    }
    if (wiring_.key_register) {
        const KeyRegister& r = *wiring_.key_register;
        if (rises(r.clock, before, after) && (after & mask(r.shift))) {
            key_shift_ = uint8_t(uint32_t{key_shift_} << 1 | 1u);
        }
        if ((before ^ after) & (mask(r.clock) | mask(r.shift))) {
            drive_register();
        }
    }
}

bool Panel::lit(size_t key, size_t indicator) const {
    if (key >= wiring_.keys || indicator >= kIndicatorsPerKey) {
        throw std::out_of_range("grayhill3k: no such indicator");
    }
    const size_t position = wiring_.position(key, indicator);
    if ((rows_on_ >> indicator) & 1) {
        return ((outputs_ >> position) & 1) == 0;
    }
    const Shown& s = shown_[indicator];
    return s.ever && soc_.m.now() - s.until < kPersistence && ((s.outputs >> position) & 1) == 0;
}

double Panel::indicator_brightness() const {
    const auto high = soc_.timer1->high_fraction(atmega32c1::Timer::Output::A);
    return high ? 1.0 - *high : (soc_.ports->is_output(kIndicatorPwm) && !soc_.ports->level(kIndicatorPwm) ? 1.0 : 0.0);
}

double Panel::backlight() const {
    const auto high = soc_.timer1->high_fraction(atmega32c1::Timer::Output::B);
    return high ? *high : (soc_.ports->is_output(kBacklightPwm) && soc_.ports->level(kBacklightPwm) ? 1.0 : 0.0);
}

void Panel::reset() {
    // the registers have no reset; the MCU's pins let go of everything
    rows_on_ = 0;
    clocks_ = 0;
    for (size_t input = 0; input < wiring_.direct_inputs; input++) {
        drive_input(input);
    }
    if (wiring_.key_register) {
        drive_register();
    }
}

void Panel::save(std::vector<uint8_t>& out) const {
    common::put_value(out, pressed_);
    common::put_value(out, shift_);
    common::put_value(out, outputs_);
    common::put_value(out, clocks_);
    common::put_value(out, rows_on_);
    common::put_value(out, shown_);
    common::put_value(out, key_shift_);
}

void Panel::load(const uint8_t*& in) {
    common::get_value(in, pressed_);
    common::get_value(in, shift_);
    common::get_value(in, outputs_);
    common::get_value(in, clocks_);
    common::get_value(in, rows_on_);
    common::get_value(in, shown_);
    common::get_value(in, key_shift_);
}

Keypad::Keypad(const KeypadConfig& config)
    : soc({.fuses = kFuses, .clock_hz = kClockHz, .engine = config.engine}) {
    if (config.wiring == nullptr) {
        throw std::invalid_argument("grayhill3k: no such variant");
    }
    soc.can->attach_bus(can_bus);
    panel.create("board.panel", soc, *config.wiring);
    soc.m.add_timed(panel.shared());
}

void Keypad::load_flash(std::span<const uint8_t> image) {
    soc.m.load_flash(image);
}

void Keypad::load_eeprom(std::span<const uint8_t> image) {
    soc.eeprom->load_image(image);
}

void Keypad::power_on() {
    auto& data = soc.m.cpu().data;
    std::fill(data.begin(), data.end(), uint8_t{0});
    soc.system->set_cause(atmega32c1::System::Cause::PowerOn);
    soc.m.reset();
}

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + path);
    }
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace sim::grayhill3k
