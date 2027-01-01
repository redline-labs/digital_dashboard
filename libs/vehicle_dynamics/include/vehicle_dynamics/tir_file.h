// Tyre property files (.tir) at run time: read with tir_format.h's reader, and written.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "vehicle_dynamics/tir_format.h"
#include "vehicle_dynamics/tyre_coefficients.h"

namespace vehicle_dynamics {

// Throws std::runtime_error "SOURCE:LINE: what" for a malformed line, an unknown FITTYP or unit, and a required
// coefficient left out.
TyreFile parse_tir(std::string_view text, const std::string& source);
// The same from a file; also throws when it cannot be opened.
TyreFile read_tir(const std::string& path);

// The optional coefficients the file leaves out, at their neutral values.
std::vector<std::string> absent_coefficients(const TyreFile& file);

// A property file of the coefficients, in SI units, FITTYP 61 (or 52 for an MF 5.2 set).
std::string write_tir(const TyreCoefficients& tyre, const std::string& title);

}  // namespace vehicle_dynamics
