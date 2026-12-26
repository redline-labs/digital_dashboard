// A Turbosmart Black Box (TS-0305-1001, an electronic wastegate controller): its XC2331D, the settings EEPROM, the analog
// and frequency inputs, the serial port behind its USB connector and its CAN bus.
//
// What is wired where was read out of the firmware, not off a schematic: the EEPROM is on U1C0 with P10.14 as its chip
// select, CAN on node 0, the serial port on U0C0, the two frequency inputs on P2.7 and P2.8, the chip's own
// reset on P2.2. No motor and no wastegate are modelled: the outputs can be read, and the inputs stay where they are put.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "blackbox/board/wiring.h"
#include "common/can_bus.h"
#include "common/part.h"
#include "spi_eeprom/spi_eeprom.h"
#include "xc2300d/soc.h"

namespace sim::blackbox {

inline constexpr const char* kBoard = "blackbox";  // to `sim`, and to what is kept about a firmware
inline constexpr uint64_t kClockHz = 64'000'000;  // 8 MHz crystal, N = 16, K2 = 2
inline constexpr size_t kEepromSize = 512;
inline constexpr size_t kFrequencyInputs = 2;
inline constexpr double kMaxFrequency = 100'000;

struct Config {
    c166::Engine engine = c166::kDefaultEngine;
};

// The square wave at each frequency input.
class FrequencyInputs final : public common::Timed {
   public:
    explicit FrequencyInputs(xc2300d::Ports& ports) : Timed("board.frequency", common::Timing::Input), ports_(ports) {
    }
    // 0: the input rests low.
    void set(size_t input, double hz, double duty, uint64_t now);
    double hz(size_t input) const {
        return inputs_.at(input).hz;
    }
    double duty(size_t input) const {
        return inputs_.at(input).duty;
    }

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Input {
        double hz = 0;
        double duty = 0.5;
        uint64_t high = 0;  // cycles
        uint64_t low = 0;
        uint64_t next = kNever;
        bool level = false;
        std::array<uint8_t, 7> unused{};  // (common/snapshot_io.h)
    };
    void drive(size_t input);
    xc2300d::Ports& ports_;
    std::array<Input, kFrequencyInputs> inputs_{};
};

class Blackbox {
   public:
    explicit Blackbox(const Config& config = {});

    xc2300d::Xc2300d soc;
    common::CanBus can_bus;
    common::Part<FrequencyInputs> frequency;

    c166::Machine& m() {
        return soc.m;
    }

    // The flash as read off a unit: one image per segment (C0'0000, C1'0000, C2'0000, C4'0000), or any other span. Throws
    // std::invalid_argument if it does not fit.
    void load_flash(uint32_t address, std::span<const uint8_t> image);
    void load_eeprom(std::span<const uint8_t> image);
    std::span<const uint8_t> eeprom() const {
        return eeprom_storage_;
    }
    uint64_t eeprom_writes() const {
        return eeprom_writes_;
    }
    // RAM cleared, then a reset.
    void power_on();

    // An analog input in its own unit (wiring.h), held to what the converter can tell; it keeps it across power_on().
    void set_analog(const AnalogInput& input, double value);
    double analog(const AnalogInput& input) const;

    // A frequency input, from now on. Returns "" or why it cannot be so.
    std::string set_pwm(size_t input, double hz, double duty);

    // The serial port: what the unit sent since the last call, and bytes sent to it.
    std::vector<uint8_t> take_serial();
    void serial_send(std::span<const uint8_t> bytes);

   private:
    static constexpr size_t kSerialLimit = 1 << 16;
    std::array<uint8_t, kEepromSize> eeprom_storage_{};
    devices::SpiEeprom eeprom_;
    uint64_t eeprom_writes_ = 0;
    std::deque<uint8_t> serial_out_;

    // The EEPROM's state in the machine's snapshots.
    class EepromState final : public common::Timed {
       public:
        explicit EepromState(devices::SpiEeprom& eeprom) : Timed("board.eeprom"), eeprom_(eeprom) {
        }
        void save(std::vector<uint8_t>& out) const override {
            eeprom_.save(out);
        }
        void load(const uint8_t*& in) override {
            eeprom_.load(in);
        }

       private:
        devices::SpiEeprom& eeprom_;
    };
};

// The segments a dump directory has: flash_C00000.bin, flash_C10000.bin and so on. Throws std::runtime_error if there is
// none, or one does not fit.
void load_dump(Blackbox& box, const std::string& directory);

// Of the whole flash as it is now: which firmware this is, to whatever is kept about it.
std::string firmware_hash(const c166::Core& core);

}  // namespace sim::blackbox
