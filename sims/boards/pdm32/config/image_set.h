// The flash contents the PDM's application expects beyond its own image: the blocks that live in the bootloader's,
// the factory's and PDM Manager's part of flash. The configuration is compiled (libs/pdm_config, as for a real unit)
// from a .pdm file or from a scenario's rules; the factory block is synthetic. Any block can be read from a file dumped
// from a real unit instead, so a dump replaces one piece at a time.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "pdm_config/model.h"

namespace sim::pdm32::config {

struct FlashBlock {
    std::string name;  // "config", "current_cal", "factory"
    uint16_t address = 0;
    std::vector<uint8_t> bytes;
};

struct ImageSet {
    std::vector<FlashBlock> blocks;

    const FlashBlock* find(const std::string& name) const;
};

inline constexpr uint16_t kDefaultSerial = 1;  // the simulated unit's serial number

// The factory block of an unlocked PDM32 (legacy layout), at layout::kFactory. `serial` is the number the firmware
// derives and reports (on the 0x505 stream and in the comms beacon).
std::vector<uint8_t> build_factory(uint16_t serial = kDefaultSerial);

// A list of "output `output` is on while input `input` is above `threshold_v`":
//   {"output": 1, "input": 1, "threshold_v": 6.0, "max_current_a": 20, "retries": 0, "retry_delay_s": 1.0}
// all of them optional; retries -1 is for ever. Input 3 is the channel "Input 3", output 3 "Output 3".
pdm_config::Configuration configuration_from_rules(const nlohmann::json& rules);

// The scenario's "config" member, with any of
//   "rules": [...]                    the configuration, as above; none by default
//   "pdm": "my.pdm"                   the configuration, a PDM Manager file, instead
//   "current_cal": "dumped"           a compiled-in calibration (builtin_current_cal)
//   "files": {"config": "dump.bin", "current_cal": "...", "factory": "..."}
//                                     blocks from dumps (raw bytes, loaded at the block's address)
// Paths are relative to `base_dir`.
ImageSet images_from_json(const nlohmann::json& j, const std::string& base_dir);

}  // namespace sim::pdm32::config
