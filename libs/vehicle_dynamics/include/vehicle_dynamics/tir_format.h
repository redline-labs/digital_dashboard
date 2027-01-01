// Tyre property files (.tir, the MF-Tyre / Adams format) read into TyreCoefficients. The reader is constexpr: the
// built-in tyres are read while the program is compiled (tyre_catalogue.h), a file at run time (tir_file.h) by the same
// code.
//
// A file is [SECTION]s of KEY = value lines; '$' starts a comment, '!' a comment line. Read are the coefficients the
// formula uses, [MODEL]'s FITTYP and TYRESIDE, [DIMENSION]'s nominal size and the [UNITS]; everything else (the
// aligning torque's, the vertical stiffness's, the [SHAPE] tables) is skipped. Of the comment lines only Continental's
// speed gradients are read ("! : COMMENT :  LKXSpeedGrad  (1/m/s) -0.0022").
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "text_parse/chars.h"
#include "text_parse/diagnostic.h"
#include "text_parse/lines.h"
#include "text_parse/message.h"
#include "vehicle_dynamics/tyre_coefficients.h"

namespace vehicle_dynamics {

struct TyreFile {
    TyreCoefficients coefficients;
    int fit_type = 0;  // FITTYP as the file gives it
    // [DIMENSION]'s nominal size, 0 where the file leaves it out: what a size derived from the tyre is scaled from
    double width_m = 0;
    double aspect_ratio = 0;
    double rim_radius_m = 0;
    // the coefficients the file gives, in kTyreCoefficientNames' order; the others keep their neutral values
    std::array<bool, kTyreCoefficientCount> given{};
};

struct TirReading {
    TyreFile file;                    // partly read on an error
    text_parse::StaticMessage error;  // "LINE: what", or "what" for the file as a whole; empty when the file was read
    bool error_has_line = false;

    constexpr bool ok() const {
        return error.size() == 0;
    }
};

namespace tir {

// A decimal number before it is rounded: digits x 10^exponent.
struct Decimal {
    std::uint64_t digits = 0;
    int exponent = 0;
};

constexpr bool take_sign(std::string_view& text) {
    const bool negative = text.starts_with('-');
    if (negative || text.starts_with('+')) {
        text.remove_prefix(1);
    }

    return negative;
}

// Takes the digits and the point off the front of `text`; empty without a digit.
constexpr std::optional<Decimal> take_mantissa(std::string_view& text) {
    constexpr int kMaxDigits = 19;  // what a 64-bit integer holds
    Decimal number;
    int kept = 0;
    bool any_digit = false;
    bool after_point = false;
    for (; !text.empty(); text.remove_prefix(1)) {
        const char c = text.front();
        if (c == '.' && !after_point) {
            after_point = true;
            continue;
        }

        if (!text_parse::is_digit(c)) {
            break;
        }

        any_digit = true;
        const bool leading_zero = number.digits == 0 && c == '0';
        if (!leading_zero && kept == kMaxDigits) {
            number.exponent += after_point ? 0 : 1;  // a digit beyond what is kept
            continue;
        }

        number.exponent -= after_point ? 1 : 0;
        if (!leading_zero) {
            number.digits = number.digits * 10 + static_cast<std::uint64_t>(c - '0');
            kept++;
        }
    }

    return any_digit ? std::optional(number) : std::nullopt;
}

// Takes an exponent (E or D) off the front of `text`, 0 if there is none; empty for one without digits.
constexpr std::optional<int> take_exponent(std::string_view& text) {
    constexpr int kEnough = 1000;  // (past it the value is 0 or infinite)
    if (text.empty() || (text_parse::to_lower(text.front()) != 'e' && text_parse::to_lower(text.front()) != 'd')) {
        return 0;
    }

    text.remove_prefix(1);
    const bool negative = take_sign(text);
    if (text.empty() || !text_parse::is_digit(text.front())) {
        return std::nullopt;
    }

    int exponent = 0;
    for (; !text.empty() && text_parse::is_digit(text.front()); text.remove_prefix(1)) {
        exponent = exponent < kEnough ? exponent * 10 + (text.front() - '0') : exponent;
    }

    return negative ? -exponent : exponent;
}

constexpr double scaled(Decimal number) {
    constexpr double kPowers[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                  1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    constexpr int kMaxPower = static_cast<int>(std::size(kPowers)) - 1;
    double value = static_cast<double>(number.digits);
    for (; number.exponent > kMaxPower; number.exponent -= kMaxPower) {
        value *= kPowers[kMaxPower];
    }

    for (; number.exponent < -kMaxPower; number.exponent += kMaxPower) {
        value /= kPowers[kMaxPower];
    }

    return number.exponent >= 0 ? value * kPowers[number.exponent] : value / kPowers[-number.exponent];
}

// A number as the files write them, Fortran's D exponent too (1.5D-02). The digits are gathered into an integer and
// scaled by one exact power of ten, so a value of up to 15 significant digits and a scale within 10^+-22 rounds once,
// as strtod rounds it (Clinger's fast path); beyond, a few ulps.
constexpr std::optional<double> number(std::string_view text) {
    text = text_parse::trim(text);
    const bool negative = take_sign(text);
    std::optional<Decimal> decimal = take_mantissa(text);
    const std::optional<int> exponent = decimal ? take_exponent(text) : std::nullopt;
    if (!exponent || !text.empty()) {
        return std::nullopt;
    }

    decimal->exponent += *exponent;
    return negative ? -scaled(*decimal) : scaled(*decimal);
}

// A value without its quotes ('meter' -> meter).
constexpr std::string_view unquote(std::string_view value) {
    value = text_parse::trim(value);
    if (value.size() >= 2 && (value.front() == '\'' || value.front() == '"') && value.back() == value.front()) {
        value = text_parse::trim(value.substr(1, value.size() - 2));
    }

    return value;
}

// The first whitespace-separated word of `text`, which loses it.
constexpr std::string_view next_word(std::string_view& text) {
    text = text_parse::trim(text);
    std::size_t end = 0;
    while (end < text.size() && !text_parse::is_space(text[end])) {
        end++;
    }

    const std::string_view word = text.substr(0, end);
    text.remove_prefix(end);
    return word;
}

constexpr std::string_view without_comment(std::string_view text) {
    return text_parse::trim(text.substr(0, text.find('$')));
}

// The keys read besides the coefficients.
enum class FileKey { kFileType, kFitType, kTyreSide, kWidth, kAspectRatio, kRimRadius };
inline constexpr std::string_view kFileKeys[] = {"FILE_TYPE", "FITTYP",       "TYRESIDE",
                                                 "WIDTH",     "ASPECT_RATIO", "RIM_RADIUS"};

// [UNITS]: each unit's size in SI. The coefficients are per radian; a file in degrees would need every angle term
// converted, so no other angle unit is known.
struct UnitName {
    std::string_view unit;
    double factor;
};

struct QuantityName {
    std::string_view name;
    std::span<const UnitName> units;
};

inline constexpr UnitName kLengthUnits[] = {{"METER", 1},         {"M", 1},     {"MILLIMETER", 1e-3}, {"MM", 1e-3},
                                            {"CENTIMETER", 1e-2}, {"CM", 1e-2}, {"INCH", 0.0254},     {"FOOT", 0.3048}};
inline constexpr UnitName kForceUnits[] = {
    {"NEWTON", 1}, {"N", 1}, {"KILONEWTON", 1e3}, {"KN", 1e3}, {"POUND_FORCE", 4.4482216}, {"LBF", 4.4482216}};
inline constexpr UnitName kTimeUnits[] = {{"SECOND", 1}, {"SEC", 1}, {"S", 1}, {"MILLISECOND", 1e-3}};
inline constexpr UnitName kPressureUnits[] = {{"PASCAL", 1}, {"PA", 1},    {"KPASCAL", 1e3}, {"KPA", 1e3},
                                              {"MPA", 1e6},  {"BAR", 1e5}, {"PSI", 6894.757}};
inline constexpr UnitName kMassUnits[] = {{"KG", 1}, {"KILOGRAM", 1}, {"GRAM", 1e-3}, {"POUND_MASS", 0.45359237}};
inline constexpr UnitName kAngleUnits[] = {{"RADIAN", 1}, {"RADIANS", 1}, {"RAD", 1}};

enum class Quantity { kLength, kForce, kTime, kPressure, kMass, kAngle };
inline constexpr QuantityName kQuantities[] = {{"LENGTH", kLengthUnits}, {"FORCE", kForceUnits},
                                               {"TIME", kTimeUnits},     {"PRESSURE", kPressureUnits},
                                               {"MASS", kMassUnits},     {"ANGLE", kAngleUnits}};

constexpr std::optional<std::size_t> coefficient_index(std::string_view name) {
    for (std::size_t i = 0; i < kTyreCoefficientCount; i++) {
        if (text_parse::iequals(name, kTyreCoefficientNames[i].name)) {
            return i;
        }
    }

    return std::nullopt;
}

constexpr std::optional<TyreModel> model_of(int fit_type) {
    switch (fit_type) {
        case 5:   // MF-Tyre 5.x
        case 6:   // PAC2002
        case 52:  // MF-Tyre 5.2
            return TyreModel::kMf52;
        case 61:
        case 62: return TyreModel::kMf61;
        default: return std::nullopt;
    }
}

class Reader {
   public:
    constexpr TirReading read(std::string_view text) {
        if (collect(text) && read_model() && read_units() && read_coefficients()) {
            read_size();
        }

        return reading_;
    }

   private:
    // A key's value as the file gives it, and its line (0: not given). The last of a key's lines counts.
    struct Given {
        std::string_view text;
        int line = 0;
    };

    template <class... Parts>
    constexpr bool fail(int line, const Parts&... parts) {
        reading_.error_has_line = line != 0;
        if (line != 0) {
            reading_.error.append(text_parse::message(line, ": "));
        }

        reading_.error.append(text_parse::message(parts...));
        return false;
    }

    constexpr const Given& key(FileKey which) const {
        return keys_[static_cast<std::size_t>(which)];
    }

    constexpr double factor(Quantity quantity) const {
        return factors_[static_cast<std::size_t>(quantity)];
    }

    // Every line once: each value that is read, as text.
    constexpr bool collect(std::string_view text) {
        text_parse::LineReader lines(text);
        while (const std::optional<text_parse::Line> line = lines.next()) {
            const std::string_view content = text_parse::trim(line->text);
            if (content.empty() || content.front() == '[' || content.front() == '{') {
                continue;  // a section header, a table's header
            }

            if (content.front() != '!') {
                collect_key(without_comment(content), line->number);
            } else if (!collect_speed_gradient(content.substr(1), line->number)) {
                return false;
            }
        }

        return true;
    }

    constexpr void collect_key(std::string_view content, int line) {
        const std::size_t equals = content.find('=');
        if (equals == std::string_view::npos) {
            return;  // a table row ([SHAPE], [LOADED_RADIUS] ...)
        }

        const std::string_view name = text_parse::trim(content.substr(0, equals));
        const Given value{text_parse::trim(content.substr(equals + 1)), line};
        if (const std::optional<std::size_t> index = coefficient_index(name)) {
            coefficients_[*index] = value;
            return;
        }

        for (std::size_t i = 0; i < std::size(kFileKeys); i++) {
            if (text_parse::iequals(name, kFileKeys[i])) {
                keys_[i] = value;
            }
        }

        for (std::size_t i = 0; i < std::size(kQuantities); i++) {
            if (text_parse::iequals(name, kQuantities[i].name)) {
                units_[i] = value;
            }
        }
    }

    // ": COMMENT :  LKXSpeedGrad  (1/m/s)  -0.00224457"; any other comment is skipped.
    constexpr bool collect_speed_gradient(std::string_view comment, int line) {
        constexpr std::string_view kPrefix = ": COMMENT :";
        comment = text_parse::trim(comment);
        if (!text_parse::istarts_with(comment, kPrefix)) {
            return true;
        }

        comment = without_comment(comment.substr(kPrefix.size()));
        const std::string_view name = next_word(comment);
        const std::optional<std::size_t> index = coefficient_index(name);
        if (!index || kTyreCoefficientNames[*index].unit != CoefficientUnit::kPerSpeed) {
            return true;
        }

        const std::string_view unit = next_word(comment);
        if (unit != "(1/m/s)") {
            return fail(line, name, " is given in ", unit, ", not (1/m/s)");
        }

        coefficients_[*index] = {text_parse::trim(comment), line};
        return true;
    }

    // The file's kind, and which formula its coefficients are for.
    constexpr bool read_model() {
        const Given& file_type = key(FileKey::kFileType);
        if (file_type.line != 0 && !text_parse::iequals(unquote(file_type.text), "tir")) {
            return fail(file_type.line, "FILE_TYPE ", unquote(file_type.text), ", not a tir file");
        }

        const Given& given = key(FileKey::kFitType);
        if (given.line == 0) {
            return fail(0, "no FITTYP: which Magic Formula the coefficients are for is not known");
        }

        const std::optional<double> fit_type = number(unquote(given.text));
        if (!fit_type) {
            return fail(given.line, "FITTYP is not a number");
        }

        reading_.file.fit_type = static_cast<int>(*fit_type);
        const std::optional<TyreModel> model = model_of(reading_.file.fit_type);
        if (!model) {
            return fail(given.line, "FITTYP ", reading_.file.fit_type,
                        " is not a known Magic Formula (5, 6, 52: MF 5.2; 61, 62: MF 6.x)");
        }

        reading_.file.coefficients.model = *model;
        const bool right = text_parse::iequals(unquote(key(FileKey::kTyreSide).text), "RIGHT");
        reading_.file.coefficients.measured_as = right ? TyreSide::kRight : TyreSide::kLeft;
        return true;
    }

    constexpr bool read_units() {
        for (std::size_t q = 0; q < std::size(kQuantities); q++) {
            factors_[q] = 1;
            if (units_[q].line == 0) {
                continue;
            }

            const std::string_view unit = unquote(units_[q].text);
            bool known = false;
            for (const UnitName& candidate : kQuantities[q].units) {
                if (text_parse::iequals(unit, candidate.unit)) {
                    factors_[q] = candidate.factor;
                    known = true;
                }
            }

            if (!known) {
                return fail(units_[q].line, "unit ", unit, " for ", kQuantities[q].name, " is not known");
            }
        }

        // a pressure unit the file does not name is its force over its length squared
        const std::size_t pressure = static_cast<std::size_t>(Quantity::kPressure);
        if (units_[pressure].line == 0) {
            factors_[pressure] = factor(Quantity::kForce) / (factor(Quantity::kLength) * factor(Quantity::kLength));
        }

        return true;
    }

    constexpr double to_si(CoefficientUnit unit) const {
        switch (unit) {
            case CoefficientUnit::kLength: return factor(Quantity::kLength);
            case CoefficientUnit::kForce: return factor(Quantity::kForce);
            case CoefficientUnit::kPressure: return factor(Quantity::kPressure);
            case CoefficientUnit::kSpeed: return factor(Quantity::kLength) / factor(Quantity::kTime);
            case CoefficientUnit::kNone:
            case CoefficientUnit::kPerSpeed: return 1;
        }

        return 1;
    }

    constexpr bool read_coefficients() {
        TyreCoefficients& tyre = reading_.file.coefficients;
        std::string missing;
        for (std::size_t i = 0; i < kTyreCoefficientCount; i++) {
            const TyreCoefficientName& coefficient = kTyreCoefficientNames[i];
            const Given& given = coefficients_[i];
            if (given.line == 0) {
                missing += coefficient.required ? text_parse::message(" ", coefficient.name) : std::string();
                continue;
            }

            const std::optional<double> value = number(given.text);
            if (!value) {
                return fail(given.line, coefficient.name, " = ", given.text, " is not a number");
            }

            tyre.*coefficient.field = *value * to_si(coefficient.unit);
            reading_.file.given[i] = true;
        }

        if (!missing.empty()) {
            return fail(0, "the formula needs", std::string_view(missing));
        }

        if (coefficients_[*coefficient_index("INFLPRES")].line == 0) {
            tyre.inflpres = tyre.nompres;  // the tyre runs at its nominal pressure
        }

        return true;
    }

    constexpr bool read_dimension(FileKey which, double unit, double& out) {
        const Given& given = key(which);
        if (given.line == 0) {
            return true;
        }

        const std::optional<double> value = number(given.text);
        if (!value) {
            return fail(given.line, kFileKeys[static_cast<std::size_t>(which)], " = ", given.text, " is not a number");
        }

        out = *value * unit;
        return true;
    }

    constexpr bool read_size() {
        const double length = factor(Quantity::kLength);
        return read_dimension(FileKey::kWidth, length, reading_.file.width_m) &&
               read_dimension(FileKey::kAspectRatio, 1, reading_.file.aspect_ratio) &&
               read_dimension(FileKey::kRimRadius, length, reading_.file.rim_radius_m);
    }

    TirReading reading_;
    std::array<Given, kTyreCoefficientCount> coefficients_{};
    std::array<Given, std::size(kFileKeys)> keys_{};
    std::array<Given, std::size(kQuantities)> units_{};
    std::array<double, std::size(kQuantities)> factors_{};
};

}  // namespace tir

// On a malformed line, an unknown FITTYP or unit, or a required coefficient left out, the reading's error says what.
constexpr TirReading read_tir_text(std::string_view text) {
    return tir::Reader().read(text);
}

// A file embedded with #embed: a character array without a terminator.
template <std::size_t N>
constexpr TirReading read_embedded_tir(const char (&text)[N]) {
    return read_tir_text(std::string_view(text, N));
}

}  // namespace vehicle_dynamics
