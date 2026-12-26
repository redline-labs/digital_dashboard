// A number as a person or an agent writes it.
#pragma once

#include <optional>

#include <nlohmann/json.hpp>

namespace sim::common {

// "0x1A", "$1A", "26", or a JSON number (a boolean counts as 0 or 1). Hex is read at full width: addresses are 16 bits
// on one device and 32 on another.
std::optional<double> parse_number(const nlohmann::json& value);

}  // namespace sim::common
