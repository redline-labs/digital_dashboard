// Tyre property files: read in their units, refused with the line and the reason, written and read back; and the tyres
// built into the library.
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "mctest/test.h"
#include "vehicle_dynamics/presets.h"
#include "vehicle_dynamics/tir_file.h"
#include "vehicle_dynamics/tyre_catalogue.h"

using namespace vehicle_dynamics;

namespace {

const std::string kContinentalFile = std::string(TYRE_DATA_DIR) + "/continental_sportcontact5_255_35R19.tir";

// The coefficients of two sets agree, all of them.
bool same_tyre(const TyreCoefficients& a, const TyreCoefficients& b) {
    for (const TyreCoefficientName& coefficient : kTyreCoefficientNames) {
        if (std::abs(a.*coefficient.field - b.*coefficient.field) >
            1e-12 * std::max(1.0, std::abs(a.*coefficient.field))) {
            return false;
        }
    }

    return a.model == b.model && a.measured_as == b.measured_as;
}

// A small property file: the required coefficients, in other units, with the clutter real files
// carry (comments, a table, a key the library does not read, a Fortran exponent).
std::string small_tir(const std::string& fit_type, bool with_fnomin) {
    std::string text =
        "[MDI_HEADER]\nFILE_TYPE = 'tir'\n$ a comment line\n!another\n[UNITS]\n"
        "LENGTH = 'mm'\nFORCE = 'kN'\nPRESSURE = 'kPa'\n[MODEL]\nFITTYP = " +
        fit_type +
        "  $ the version\nTYRESIDE = 'RIGHT'\nLONGVL = 16700\n[DIMENSION]\nUNLOADED_RADIUS = 327.0\n"
        "[OPERATING_CONDITIONS]\nNOMPRES = 220\n[SHAPE]\n{radial width}\n 1.0 0.0\n[VERTICAL]\n";
    if (with_fnomin) {
        text += "FNOMIN = 4.5\n";
    }

    text +=
        "VERTICAL_STIFFNESS = 210\n[LONGITUDINAL_COEFFICIENTS]\nPCX1 = 1.6D+00\nPDX1 = 1\nPDX2 = -0.1\nPEX1 = 0.34\n"
        "PKX1 = 25\nRBX1 = 16\nRBX2 = 9.7\nRCX1 = 1\n[LATERAL_COEFFICIENTS]\nPCY1 = 1.48\nPDY1 = 1\nPDY2 = -0.1\n"
        "PEY1 = -1.2\nPKY1 = -27.31\nPKY2 = 2\nRBY1 = 18\nRBY2 = 7.9\nRCY1 = 1\nQSZ1 = 0.5\n";
    return text;
}

// Whether reading the text fails with a message that holds `says`.
bool refused(const std::string& text, const std::string& says, const std::string& source = "bad.tir") {
    try {
        parse_tir(text, source);
    } catch (const std::runtime_error& error) {
        return std::string(error.what()).find(says) != std::string::npos;
    }

    return false;
}

}  // namespace

// A file in other units is read in SI; what it leaves out is listed and stays neutral; a required coefficient left
// out, an unknown formula and an angle in degrees are refused.
TEST(tyre_file_parsing) {
    const TyreFile file = parse_tir(small_tir("61", true), "small.tir");
    const TyreCoefficients& tyre = file.coefficients;
    CHECK_EQ(tyre.model, TyreModel::kMf61);
    CHECK_EQ(tyre.measured_as, TyreSide::kRight);
    CHECK(std::abs(tyre.unloaded_radius - 0.327) < 1e-12);
    CHECK(std::abs(tyre.fnomin - 4500) < 1e-9);
    CHECK(std::abs(tyre.nompres - 2.2e5) < 1e-6);
    CHECK(std::abs(tyre.inflpres - 2.2e5) < 1e-6);  // left out: the nominal
    CHECK(std::abs(tyre.longvl - 16.7) < 1e-12);
    CHECK_EQ(tyre.pcx1, 1.6);
    CHECK_EQ(tyre.pky4, 2.0);  // left out: its neutral value
    const std::vector<std::string> absent = absent_coefficients(file);
    CHECK(std::find(absent.begin(), absent.end(), "PKY4") != absent.end());
    CHECK_EQ(parse_tir(small_tir("6", true), "pac2002.tir").coefficients.model, TyreModel::kMf52);

    CHECK(refused(small_tir("61", false), "needs FNOMIN"));
    CHECK(refused(small_tir("44", true), "FITTYP 44"));
    std::string degrees = small_tir("61", true);
    degrees.replace(degrees.find("[UNITS]\n"), 8, "[UNITS]\nANGLE = 'deg'\n");
    CHECK(refused(degrees, "unit deg"));
    std::string garbled = small_tir("61", true);
    garbled.replace(garbled.find("PDX1 = 1"), 8, "PDX1 = x1");
    CHECK(refused(garbled, "bad.tir:"));
}

// The speed gradients' comment lines: read in 1/(m/s), written back as such; another unit is refused.
TEST(tyre_file_speed_gradients) {
    const std::string gradient = "! : COMMENT :           LKXSpeedGrad       (1/m/s) -0.0025   \t$Gradient\n";
    const TyreFile file = parse_tir(gradient + small_tir("61", true), "graded.tir");
    CHECK_EQ(file.coefficients.lkxspeedgrad, -0.0025);
    CHECK_EQ(parse_tir(write_tir(file.coefficients, "x"), "x").coefficients.lkxspeedgrad, -0.0025);
    CHECK(refused("! : COMMENT : LKXSpeedGrad (1/km/h) -0.0007\n" + small_tir("61", true), "kmh.tir:1: LKXSpeedGrad",
                  "kmh.tir"));
}

// A tyre written and read back is the same, with the coefficients it does not limit or leave at 0 left out.
TEST(tyre_file_round_trip) {
    TyreCoefficients small = parse_tir(small_tir("61", true), "small.tir").coefficients;
    small.measured_as = TyreSide::kLeft;
    for (const TyreCoefficients& tyre : {small, *find_tyre("conti-sc5-245-35r19")->coefficients}) {
        const TyreFile back = parse_tir(write_tir(tyre, "round trip"), "x");
        CHECK(same_tyre(back.coefficients, tyre));
    }

    // a limit the small file does not give stays out of what is written
    CHECK(write_tir(small, "x").find("KPUMAX") == std::string::npos);
}

// A file that cannot be opened is named.
TEST(tyre_file_that_is_missing_is_named) {
    std::string message;
    try {
        read_tir("/nonexistent/nowhere.tir");
    } catch (const std::runtime_error& error) {
        message = error.what();
    }

    CHECK(message.find("nowhere.tir") != std::string::npos);
}

// The built-in tyres: the measured file is read while compiling into what the run-time reader reads from it; the
// derived sizes differ from the measured tyre in their radius and cornering stiffness alone; every name is found, and
// the preset car has the set.
TEST(tyre_catalogue_holds_the_measured_file) {
    const TyreFile conti = read_tir(kContinentalFile);
    const CatalogueTyre* measured = find_tyre("conti-sc5-255-35r19");
    CHECK(measured != nullptr);
    CHECK(same_tyre(*measured->coefficients, conti.coefficients));
    CHECK_EQ(conti.coefficients.model, TyreModel::kMf52);
    CHECK_EQ(conti.coefficients.measured_as, TyreSide::kRight);
    CHECK_EQ(conti.coefficients.lkyspeedgrad, -0.00224457);  // from the file's comment lines
    CHECK_EQ(conti.coefficients.lmuxspeedgrad, -0.000692404);
    CHECK_EQ(conti.width_m, 0.255);

    // 245/35 R19 and 265/30 R19: the radius in proportion to the nominal, the cornering stiffness to the width
    const TyreCoefficients& front = *find_tyre("conti-sc5-245-35r19")->coefficients;
    const TyreCoefficients& rear = *find_tyre("conti-sc5-265-30r19")->coefficients;
    CHECK(std::abs(front.unloaded_radius - 0.32482) < 5e-5);
    CHECK(std::abs(rear.unloaded_radius - 0.31862) < 5e-5);
    CHECK(std::abs(front.lky - 245.0 / 255) < 1e-12);
    CHECK(std::abs(rear.lky - 265.0 / 255) < 1e-12);
    for (const TyreCoefficients* derived : {&front, &rear}) {
        TyreCoefficients undone = *derived;
        undone.unloaded_radius = conti.coefficients.unloaded_radius;
        undone.lky = 1;
        CHECK(same_tyre(undone, conti.coefficients));
    }

    for (const CatalogueTyre& tyre : tyre_catalogue()) {
        CHECK(find_tyre(tyre.name) == &tyre);
    }

    for (const TyreSet& set : tyre_sets()) {
        CHECK(find_tyre_set(set.name) == &set);
    }

    CHECK(find_tyre("nothing") == nullptr);
    CHECK(find_tyre_set("nothing") == nullptr);
    const VehicleParams params = e92_m3();
    CHECK_EQ(continental_sc5_19().name, std::string_view("conti-sc5-19"));
    CHECK(same_tyre(params.tyre_front, front));
    CHECK(same_tyre(params.tyre_rear, rear));
    CHECK_EQ(params.tyre_road_friction, continental_sc5_19().road_friction);
}
