#include "vehicle_dynamics/tir_file.h"

#include <cmath>
#include <format>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace vehicle_dynamics {

namespace {

// The section a coefficient is written in.
std::string_view section_of(std::string_view name) {
    if (name == "UNLOADED_RADIUS") {
        return "DIMENSION";
    }
    if (name == "NOMPRES" || name == "INFLPRES") {
        return "OPERATING_CONDITIONS";
    }
    if (name == "FNOMIN") {
        return "VERTICAL";
    }
    if (name == "LONGVL" || name == "VXLOW") {
        return "MODEL";
    }
    if (name == "KPUMIN" || name == "KPUMAX") {
        return "LONG_SLIP_RANGE";
    }
    if (name == "ALPMIN" || name == "ALPMAX") {
        return "SLIP_ANGLE_RANGE";
    }
    if (name.starts_with('L')) {
        return "SCALING_COEFFICIENTS";
    }

    return name[2] == 'X' ? "LONGITUDINAL_COEFFICIENTS" : "LATERAL_COEFFICIENTS";
}

std::string line(std::string_view key, std::string_view value) {
    return std::format("{:<25} = {}\n", key, value);
}

// The shortest text that reads back as the same value.
std::string value_text(double value) {
    return std::format("{}", value);
}

// The section's coefficients; a limit a set does not give (an infinity) is left out.
std::string coefficient_lines(const TyreCoefficients& tyre, std::string_view section) {
    std::string out;
    for (const TyreCoefficientName& coefficient : kTyreCoefficientNames) {
        const double value = tyre.*coefficient.field;
        if (coefficient.unit != CoefficientUnit::kPerSpeed && section_of(coefficient.name) == section &&
            std::isfinite(value)) {
            out += line(coefficient.name, value_text(value));
        }
    }

    return out;
}

// As Continental writes them, so that other readers take the file.
std::string speed_gradient_lines(const TyreCoefficients& tyre) {
    std::string out;
    for (const TyreCoefficientName& coefficient : kTyreCoefficientNames) {
        const double value = tyre.*coefficient.field;
        if (coefficient.unit == CoefficientUnit::kPerSpeed && value != 0) {
            out += std::format("! : COMMENT :           {:<18} (1/m/s) {}\n", coefficient.name, value_text(value));
        }
    }

    return out;
}

}  // namespace

TyreFile parse_tir(std::string_view text, const std::string& source) {
    const TirReading reading = read_tir_text(text);
    if (!reading.ok()) {
        throw std::runtime_error(source + (reading.error_has_line ? ":" : ": ") +
                                 std::string(reading.error.data(), reading.error.size()));
    }

    return reading.file;
}

TyreFile read_tir(const std::string& path) {
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("cannot open tyre property file " + path);
    }

    std::stringstream text;
    text << file.rdbuf();
    return parse_tir(text.str(), path);
}

std::vector<std::string> absent_coefficients(const TyreFile& file) {
    std::vector<std::string> absent;
    for (std::size_t i = 0; i < kTyreCoefficientCount; i++) {
        if (!file.given[i]) {
            absent.emplace_back(kTyreCoefficientNames[i].name);
        }
    }

    return absent;
}

std::string write_tir(const TyreCoefficients& tyre, const std::string& title) {
    std::string out = "$ " + title + "\n";
    out += "[MDI_HEADER]\n" + line("FILE_TYPE", "'tir'") + line("FILE_VERSION", "3.0") + line("FILE_FORMAT", "'ASCII'");
    out += speed_gradient_lines(tyre);
    out += "[UNITS]\n" + line("LENGTH", "'meter'") + line("FORCE", "'newton'") + line("ANGLE", "'radians'") +
           line("MASS", "'kg'") + line("TIME", "'second'") + line("PRESSURE", "'pascal'");
    out += "[MODEL]\n" + line("FITTYP", tyre.model == TyreModel::kMf61 ? "61" : "52") +
           line("TYRESIDE", tyre.measured_as == TyreSide::kRight ? "'RIGHT'" : "'LEFT'") +
           coefficient_lines(tyre, "MODEL");
    for (const std::string_view section :
         {"DIMENSION", "OPERATING_CONDITIONS", "VERTICAL", "LONG_SLIP_RANGE", "SLIP_ANGLE_RANGE",
          "SCALING_COEFFICIENTS", "LONGITUDINAL_COEFFICIENTS", "LATERAL_COEFFICIENTS"}) {
        out += std::format("[{}]\n", section) + coefficient_lines(tyre, section);
    }

    return out;
}

}  // namespace vehicle_dynamics
