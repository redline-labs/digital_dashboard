// The output current calibration (pdm_config/current_cal.h has the format), from the simulator's side: the calibrations
// it compiles in, and the sense hardware each was made for. The block is the factory's, one per unit; the default here
// is a real unit's (current_cal_dumped.h).
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "pdm_config/current_cal.h"

namespace sim::pdm32::config {

using pdm_config::CurrentCal;
using pdm_config::OutputCurrentCal;

// The sense hardware this calibration was made for: for each calibrated count, the smallest raw count that calibrates
// to at least it (255 when none does). The board's current sense produces raw counts through it.
constexpr std::array<uint8_t, 256> raw_for_count(const OutputCurrentCal& cal) {
    std::array<uint8_t, 256> raw{};
    size_t r = 0;
    for (size_t c = 0; c < 256; c++) {
        while (r < 255 && cal.apply(uint8_t(r)) < c) {
            r++;
        }
        raw[c] = uint8_t(r);
    }
    return raw;
}

// A compiled-in calibration by name: "dumped" (the default, from a real unit) or "unity". Throws on an unknown name.
const CurrentCal& builtin_current_cal(const std::string& name);

inline constexpr const char* kDefaultCurrentCal = "dumped";

}  // namespace sim::pdm32::config
