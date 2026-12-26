// The PDM application image for the tests that run it, or empty when none was named or it is not there: the image is
// MoTeC's and not in the tree, and the tests that need it skip.
#pragma once

#include <filesystem>
#include <string>

#include "mctest/options.h"

namespace sim::pdm32::test {

inline const mctest::Option kFirmware{"firmware", "the PDM application image (S-records), PDM Manager's pdm.hex"};

inline std::string firmware_hex() {
    // CMake's default is where PDM Manager's files usually are, which is not on every machine
    const std::string& path = kFirmware.value();
    return std::filesystem::exists(path) ? path : std::string();
}

}  // namespace sim::pdm32::test
