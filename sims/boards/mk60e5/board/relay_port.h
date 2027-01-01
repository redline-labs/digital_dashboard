// The command port of the fail-safe relay's driver: a data and a clock line. Every fourth rising clock completes a
// command of four bits, the lowest first.
//
//   0x9, 0x0   shut the driver
//   0xD        shuts it too, and starts a release: during the next word the driver follows the clock line, and when
//              that word completes, whatever its bits, the driver is open. (A 0x0 that completes a release does not
//              shut it.)
//   0x7, 0xB, 0xF   nothing
//
// The driver is shut from power-on, and then a relay request never closes the contact. The release alone opens it. The
// others were only tried on a shut driver (0x1, 0x4, 0x5, 0x8 and 0xC do not open it) or not at all; they do nothing
// here. The test supply works with the driver shut.
//
// The shifter is the driver's own: a reset of the microcontroller leaves the bits of a command that it cut short, and
// the next clocks complete that one. A loss of the supply clears it, which is assumed.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace sim::mk60e5 {

// (A snapshot takes the bytes: no padding.)
struct RelayDriverPort {
    static constexpr uint8_t kShutCommand = 0x9;
    static constexpr uint8_t kZeroCommand = 0x0;
    static constexpr uint8_t kReleaseCommand = 0xD;
    static constexpr unsigned kCommandBits = 4;

    bool shut = true;
    bool releasing = false;
    bool clock = false;  // the line's level
    uint8_t shifted = 0;
    uint8_t shifted_bits = 0;
    std::array<uint8_t, 3> unused = {};

    // Whether the relay's coil can be energised.
    bool open() const {
        return !shut || (releasing && clock);
    }

    // A rising clock with the data line at `data`. Returns the command that it completes.
    std::optional<uint8_t> shift_in(bool data) {
        shifted = uint8_t(shifted | unsigned(data) << shifted_bits);
        if (++shifted_bits < kCommandBits) {
            return std::nullopt;
        }

        const uint8_t command = shifted;
        shifted = 0;
        shifted_bits = 0;
        return command;
    }

    void take(uint8_t command) {
        const bool completes_release = releasing;
        if (completes_release) {
            shut = false;
            releasing = false;
        }

        if (command == kReleaseCommand) {
            shut = true;
            releasing = true;
        } else if (command == kShutCommand || (command == kZeroCommand && !completes_release)) {
            shut = true;
        }
    }
};

}  // namespace sim::mk60e5
