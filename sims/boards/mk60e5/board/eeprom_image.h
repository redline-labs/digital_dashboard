// What the EEPROM of a unit in a car holds: programmed, coded and taught at the end of the line.
//
// The software keeps its values complemented, so that an erased cell reads 0. The functions here take and give those
// values; only the cells (Eeprom::cells) are complemented.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace sim::mk60e5 {

// Where the data flash has the defaults of the EEPROM: address 0 of it. 0xFF there: no default.
inline constexpr uint32_t kEepromDefaultsOffset = 0x8000;
// The last seven characters of the car's VIN, which another ECU sends (top/car_frames.h). With another one the
// software takes the unit to be in a wrong car.
inline constexpr std::string_view kVinTail = "AB12345";

constexpr uint8_t eeprom_cell(uint8_t value) {
    return uint8_t(~value);
}

// The cells of such a unit, with the defaults that came with its program.
std::vector<uint8_t> taught_eeprom(std::span<const uint8_t> data_flash);

}  // namespace sim::mk60e5
