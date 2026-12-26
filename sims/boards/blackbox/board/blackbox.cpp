#include "blackbox/board/blackbox.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <stdexcept>

#include "common/files.h"
#include "common/sha256.h"
#include "common/snapshot_io.h"

namespace sim::blackbox {

namespace {
using xc2300d::Port;

constexpr uint16_t kEepromSelect = 1u << 14;  // P10.14, low: selected
constexpr std::array<uint16_t, kFrequencyInputs> kFrequencyPins = {1u << 7, 1u << 8};  // P2.7, P2.8
constexpr uint16_t kReset = 1u << 2;  // P2.2, open drain
constexpr size_t kSerial = 0;     // U0C0
constexpr size_t kEepromSpi = 2;  // U1C0
}  // namespace

// ---------------------------------------------------------------------------------------------- frequency inputs

void FrequencyInputs::drive(size_t input) {
    const uint16_t pin = kFrequencyPins[input];
    ports_.set_input(Port::P2, pin, inputs_[input].level ? pin : uint16_t{0});
}

void FrequencyInputs::set(size_t input, double hz, double duty, uint64_t now) {
    Input& in = inputs_.at(input);
    in = Input{};
    if (hz > 0 && hz <= kMaxFrequency && duty > 0 && duty < 1) {
        in.hz = hz;
        in.duty = duty;
        in.high = std::max<uint64_t>(1, uint64_t(double(kClockHz) / hz * duty));
        in.low = std::max<uint64_t>(1, uint64_t(double(kClockHz) / hz * (1 - duty)));
        in.next = now + in.low;
    }
    drive(input);
}

uint64_t FrequencyInputs::next_event() const {
    return std::min(inputs_[0].next, inputs_[1].next);
}

void FrequencyInputs::sync(uint64_t now) {
    for (size_t k = 0; k < inputs_.size(); k++) {
        Input& in = inputs_[k];
        while (in.next <= now) {
            in.level = !in.level;
            in.next += in.level ? in.high : in.low;
            drive(k);
        }
    }
}

void FrequencyInputs::save(std::vector<uint8_t>& out) const {
    common::put_value(out, inputs_);
}

void FrequencyInputs::load(const uint8_t*& in) {
    common::get_value(in, inputs_);
}

// ---------------------------------------------------------------------------------------------- the board

Blackbox::Blackbox(const Config& config)
    : soc({.clock_hz = kClockHz, .engine = config.engine}), eeprom_(devices::SpiEepromConfig{}, eeprom_storage_) {
    eeprom_storage_.fill(0xFF);
    eeprom_.on_change = [this] { eeprom_writes_++; };
    soc.can->attach_bus(0, can_bus);
    soc.usic[kEepromSpi]->target = &eeprom_;
    soc.usic[kSerial]->on_word = [this](uint16_t word, uint64_t) {
        serial_out_.push_back(uint8_t(word));
        if (serial_out_.size() > kSerialLimit) {
            serial_out_.pop_front();
        }
    };
    // The SoC connects port 2 to CAPCOM2 with the same hook.
    soc.ports->on_pins = [this, inner = soc.ports->on_pins](Port port, uint16_t before, uint16_t after) {
        inner(port, before, after);
        if (port == Port::P10 && ((before ^ after) & kEepromSelect) != 0) {
            eeprom_.select((after & kEepromSelect) == 0);
        }
        // The firmware raises this pin before it makes it an output, and pulls it low where it wants to start again: after
        // a factory write and at the end of a trap. The reset lets go of the pin.
        if (port == Port::P2 && (before & ~after & kReset) != 0) {
            soc.m.request_reset();
        }
    };
    soc.ports->set_input(Port::P10, kEepromSelect, kEepromSelect);  // pulled up while the pin is an input
    soc.ports->set_input(Port::P2, kReset, kReset);
    for (const AnalogInput& input : kAnalogInputs) {
        set_analog(input, input.rest);
    }
    frequency.create("board.frequency", *soc.ports);
    soc.m.add_timed(frequency.shared());
    soc.m.add_timed(std::make_shared<EepromState>(eeprom_));
}

void Blackbox::load_flash(uint32_t address, std::span<const uint8_t> image) {
    soc.m.load_flash(address, image);
}

void Blackbox::load_eeprom(std::span<const uint8_t> image) {
    if (image.size() != eeprom_storage_.size()) {
        throw std::invalid_argument("an EEPROM image is 512 bytes");
    }
    std::ranges::copy(image, eeprom_storage_.begin());
}

void Blackbox::power_on() {
    c166::Core& core = soc.m.core();
    for (const c166::Range& ram : soc.m.cfg.ram) {
        std::fill(core.io.begin() + ram.begin, core.io.begin() + ram.end, uint8_t{0});
    }
    core.psram.fill(0);
    eeprom_.select(false);
    serial_out_.clear();
    soc.m.reset();
}

void Blackbox::set_analog(const AnalogInput& input, double value) {
    soc.adc->set_input(input.channel, uint16_t(std::clamp(value / input.per_count + 0.5, 0.0, 4095.0)));
}

double Blackbox::analog(const AnalogInput& input) const {
    return soc.adc->input(input.channel) * input.per_count;
}

std::string Blackbox::set_pwm(size_t input, double hz, double duty) {
    if (!(duty > 0 && duty < 1)) {
        return "between 0 and 1, neither included";
    }
    frequency->set(input, hz, duty, soc.m.now());
    soc.m.reschedule(frequency->next_event());
    return {};
}

std::vector<uint8_t> Blackbox::take_serial() {
    std::vector<uint8_t> out(serial_out_.begin(), serial_out_.end());
    serial_out_.clear();
    return out;
}

void Blackbox::serial_send(std::span<const uint8_t> bytes) {
    for (const uint8_t byte : bytes) {
        soc.usic[kSerial]->feed(byte);
    }
}

// ---------------------------------------------------------------------------------------------- images

std::string firmware_hash(const c166::Core& core) {
    common::Sha256 hash;
    hash.add(core.flash);
    return hash.hex();
}

void load_dump(Blackbox& box, const std::string& directory) {
    std::error_code error;
    size_t loaded = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        const std::string name = entry.path().filename().string();
        constexpr std::string_view kPrefix = "flash_";
        constexpr std::string_view kSuffix = ".bin";
        if (!name.starts_with(kPrefix) || !name.ends_with(kSuffix) || name.size() != kPrefix.size() + 6 + kSuffix.size()) {
            continue;
        }
        uint32_t address = 0;
        const char* const first = name.data() + kPrefix.size();
        const auto [end, code] = std::from_chars(first, first + 6, address, 16);
        if (code != std::errc{} || end != first + 6) {
            continue;
        }
        const std::string path = entry.path().string();
        try {
            box.load_flash(address, common::read_file(path));
        } catch (const std::invalid_argument& e) {
            throw std::runtime_error(path + ": " + e.what());
        }
        loaded++;
    }
    if (error) {
        throw std::runtime_error("cannot read " + directory + ": " + error.message());
    }
    if (loaded == 0) {
        throw std::runtime_error(directory + ": no flash_<address>.bin in it");
    }
}

}  // namespace sim::blackbox
