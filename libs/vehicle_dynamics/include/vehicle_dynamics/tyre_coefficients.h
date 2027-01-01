// A Magic Formula tyre as data: the coefficients of a tyre property file (.tir), under the file's names in lower case.
#pragma once

#include <cstddef>
#include <iterator>
#include <limits>
#include <string_view>

namespace vehicle_dynamics {

// Which edition of the formula a set was fitted with: they differ in the camber terms of the lateral force, and MF 5.2
// has no pressure terms.
enum class TyreModel { kMf52, kMf61 };

// The side of the car a tyre is on, or was measured as (a file's TYRESIDE). Fitted on the other side it is mirrored:
// its lateral asymmetries (conicity, ply steer) then point the other way, as a real tyre's do when it is turned round.
enum class TyreSide { kLeft, kRight };

// One set per axle, in SI units and radians. A coefficient a file may leave out defaults to the value that switches its
// effect off, a scaling factor to 1. A default-constructed set has no friction: it is no tyre.
struct TyreCoefficients {
    TyreModel model = TyreModel::kMf61;
    TyreSide measured_as = TyreSide::kLeft;

    // [DIMENSION], [OPERATING_CONDITIONS], [VERTICAL], [MODEL]
    double unloaded_radius = 0.33;  // m
    double fnomin = 4500;           // N: the nominal load the coefficients are normalised to
    double nompres = 2.2e5;         // Pa: the nominal inflation pressure
    double inflpres = 2.2e5;        // Pa: the pressure the tyre runs at
    double longvl = 16.7;           // m/s: the measurement speed
    double vxlow = 1;               // m/s: below this the carcass has its low-speed damping (tyre_transient.h)

    // [LONG_SLIP_RANGE], [SLIP_ANGLE_RANGE]: the slips the coefficients are valid for; the formula limits its inputs to
    // them
    double kpumin = -std::numeric_limits<double>::infinity(), kpumax = std::numeric_limits<double>::infinity();
    double alpmin = -std::numeric_limits<double>::infinity(), alpmax = std::numeric_limits<double>::infinity();

    // [SCALING_COEFFICIENTS]
    double lfzo = 1, lcx = 1, lmux = 1, lex = 1, lkx = 1, lhx = 1, lvx = 1;
    double lcy = 1, lmuy = 1, ley = 1, lky = 1, lkyc = 1, lhy = 1, lvy = 1;
    double lxal = 1, lyka = 1, lvyka = 1, lsgkp = 1, lsgal = 1;
    double lmuv = 0;
    // Continental's speed dependence (comment lines of their files): the peak friction and the slip and cornering
    // stiffnesses change linearly with the speed, by these fractions per m/s away from LONGVL
    double lmuxspeedgrad = 0, lmuyspeedgrad = 0, lkxspeedgrad = 0, lkyspeedgrad = 0;

    // [LONGITUDINAL_COEFFICIENTS]
    double pcx1 = 0, pdx1 = 0, pdx2 = 0, pdx3 = 0, pex1 = 0, pex2 = 0, pex3 = 0, pex4 = 0;
    double pkx1 = 0, pkx2 = 0, pkx3 = 0, phx1 = 0, phx2 = 0, pvx1 = 0, pvx2 = 0;
    double ppx1 = 0, ppx2 = 0, ppx3 = 0, ppx4 = 0;
    double rbx1 = 0, rbx2 = 0, rbx3 = 0, rcx1 = 0, rex1 = 0, rex2 = 0, rhx1 = 0;
    double ptx1 = 0, ptx2 = 0, ptx3 = 0;

    // [LATERAL_COEFFICIENTS]
    double pcy1 = 0, pdy1 = 0, pdy2 = 0, pdy3 = 0, pey1 = 0, pey2 = 0, pey3 = 0, pey4 = 0, pey5 = 0;
    double pky1 = 0, pky2 = 0, pky3 = 0, pky4 = 2, pky5 = 0, pky6 = 0, pky7 = 0;
    double phy1 = 0, phy2 = 0, phy3 = 0, pvy1 = 0, pvy2 = 0, pvy3 = 0, pvy4 = 0;
    double ppy1 = 0, ppy2 = 0, ppy3 = 0, ppy4 = 0, ppy5 = 0;
    double rby1 = 0, rby2 = 0, rby3 = 0, rby4 = 0, rcy1 = 0, rey1 = 0, rey2 = 0, rhy1 = 0, rhy2 = 0;
    double rvy1 = 0, rvy2 = 0, rvy3 = 0, rvy4 = 0, rvy5 = 0, rvy6 = 0;
    double pty1 = 0, pty2 = 0;
};

// What converts a coefficient to SI as a file's [UNITS] give it. The speed gradients are always per m/s.
enum class CoefficientUnit { kNone, kLength, kForce, kPressure, kSpeed, kPerSpeed };

// A coefficient by its name in a tyre property file (there in upper case). The required ones are those without which
// the formula has no curve to give: the pure-slip curves' peak, shape and stiffness, and the combined-slip weights.
struct TyreCoefficientName {
    std::string_view name;
    double TyreCoefficients::* field;
    bool required;
    CoefficientUnit unit = CoefficientUnit::kNone;
};

inline constexpr TyreCoefficientName kTyreCoefficientNames[] = {
    {"UNLOADED_RADIUS", &TyreCoefficients::unloaded_radius, true, CoefficientUnit::kLength},
    {"FNOMIN", &TyreCoefficients::fnomin, true, CoefficientUnit::kForce},
    {"NOMPRES", &TyreCoefficients::nompres, false, CoefficientUnit::kPressure},
    {"INFLPRES", &TyreCoefficients::inflpres, false, CoefficientUnit::kPressure},
    {"LONGVL", &TyreCoefficients::longvl, false, CoefficientUnit::kSpeed},
    {"VXLOW", &TyreCoefficients::vxlow, false, CoefficientUnit::kSpeed},
    {"KPUMIN", &TyreCoefficients::kpumin, false},
    {"KPUMAX", &TyreCoefficients::kpumax, false},
    {"ALPMIN", &TyreCoefficients::alpmin, false},
    {"ALPMAX", &TyreCoefficients::alpmax, false},
    {"LFZO", &TyreCoefficients::lfzo, false},
    {"LCX", &TyreCoefficients::lcx, false},
    {"LMUX", &TyreCoefficients::lmux, false},
    {"LEX", &TyreCoefficients::lex, false},
    {"LKX", &TyreCoefficients::lkx, false},
    {"LHX", &TyreCoefficients::lhx, false},
    {"LVX", &TyreCoefficients::lvx, false},
    {"LCY", &TyreCoefficients::lcy, false},
    {"LMUY", &TyreCoefficients::lmuy, false},
    {"LEY", &TyreCoefficients::ley, false},
    {"LKY", &TyreCoefficients::lky, false},
    {"LKYC", &TyreCoefficients::lkyc, false},
    {"LHY", &TyreCoefficients::lhy, false},
    {"LVY", &TyreCoefficients::lvy, false},
    {"LXAL", &TyreCoefficients::lxal, false},
    {"LYKA", &TyreCoefficients::lyka, false},
    {"LVYKA", &TyreCoefficients::lvyka, false},
    {"LSGKP", &TyreCoefficients::lsgkp, false},
    {"LSGAL", &TyreCoefficients::lsgal, false},
    {"LMUV", &TyreCoefficients::lmuv, false},
    {"LMUXSPEEDGRAD", &TyreCoefficients::lmuxspeedgrad, false, CoefficientUnit::kPerSpeed},
    {"LMUYSPEEDGRAD", &TyreCoefficients::lmuyspeedgrad, false, CoefficientUnit::kPerSpeed},
    {"LKXSPEEDGRAD", &TyreCoefficients::lkxspeedgrad, false, CoefficientUnit::kPerSpeed},
    {"LKYSPEEDGRAD", &TyreCoefficients::lkyspeedgrad, false, CoefficientUnit::kPerSpeed},
    {"PCX1", &TyreCoefficients::pcx1, true},
    {"PDX1", &TyreCoefficients::pdx1, true},
    {"PDX2", &TyreCoefficients::pdx2, true},
    {"PDX3", &TyreCoefficients::pdx3, false},
    {"PEX1", &TyreCoefficients::pex1, true},
    {"PEX2", &TyreCoefficients::pex2, false},
    {"PEX3", &TyreCoefficients::pex3, false},
    {"PEX4", &TyreCoefficients::pex4, false},
    {"PKX1", &TyreCoefficients::pkx1, true},
    {"PKX2", &TyreCoefficients::pkx2, false},
    {"PKX3", &TyreCoefficients::pkx3, false},
    {"PHX1", &TyreCoefficients::phx1, false},
    {"PHX2", &TyreCoefficients::phx2, false},
    {"PVX1", &TyreCoefficients::pvx1, false},
    {"PVX2", &TyreCoefficients::pvx2, false},
    {"PPX1", &TyreCoefficients::ppx1, false},
    {"PPX2", &TyreCoefficients::ppx2, false},
    {"PPX3", &TyreCoefficients::ppx3, false},
    {"PPX4", &TyreCoefficients::ppx4, false},
    {"RBX1", &TyreCoefficients::rbx1, true},
    {"RBX2", &TyreCoefficients::rbx2, true},
    {"RBX3", &TyreCoefficients::rbx3, false},
    {"RCX1", &TyreCoefficients::rcx1, true},
    {"REX1", &TyreCoefficients::rex1, false},
    {"REX2", &TyreCoefficients::rex2, false},
    {"RHX1", &TyreCoefficients::rhx1, false},
    {"PTX1", &TyreCoefficients::ptx1, false},
    {"PTX2", &TyreCoefficients::ptx2, false},
    {"PTX3", &TyreCoefficients::ptx3, false},
    {"PCY1", &TyreCoefficients::pcy1, true},
    {"PDY1", &TyreCoefficients::pdy1, true},
    {"PDY2", &TyreCoefficients::pdy2, true},
    {"PDY3", &TyreCoefficients::pdy3, false},
    {"PEY1", &TyreCoefficients::pey1, true},
    {"PEY2", &TyreCoefficients::pey2, false},
    {"PEY3", &TyreCoefficients::pey3, false},
    {"PEY4", &TyreCoefficients::pey4, false},
    {"PEY5", &TyreCoefficients::pey5, false},
    {"PKY1", &TyreCoefficients::pky1, true},
    {"PKY2", &TyreCoefficients::pky2, true},
    {"PKY3", &TyreCoefficients::pky3, false},
    {"PKY4", &TyreCoefficients::pky4, false},
    {"PKY5", &TyreCoefficients::pky5, false},
    {"PKY6", &TyreCoefficients::pky6, false},
    {"PKY7", &TyreCoefficients::pky7, false},
    {"PHY1", &TyreCoefficients::phy1, false},
    {"PHY2", &TyreCoefficients::phy2, false},
    {"PHY3", &TyreCoefficients::phy3, false},
    {"PVY1", &TyreCoefficients::pvy1, false},
    {"PVY2", &TyreCoefficients::pvy2, false},
    {"PVY3", &TyreCoefficients::pvy3, false},
    {"PVY4", &TyreCoefficients::pvy4, false},
    {"PPY1", &TyreCoefficients::ppy1, false},
    {"PPY2", &TyreCoefficients::ppy2, false},
    {"PPY3", &TyreCoefficients::ppy3, false},
    {"PPY4", &TyreCoefficients::ppy4, false},
    {"PPY5", &TyreCoefficients::ppy5, false},
    {"RBY1", &TyreCoefficients::rby1, true},
    {"RBY2", &TyreCoefficients::rby2, true},
    {"RBY3", &TyreCoefficients::rby3, false},
    {"RBY4", &TyreCoefficients::rby4, false},
    {"RCY1", &TyreCoefficients::rcy1, true},
    {"REY1", &TyreCoefficients::rey1, false},
    {"REY2", &TyreCoefficients::rey2, false},
    {"RHY1", &TyreCoefficients::rhy1, false},
    {"RHY2", &TyreCoefficients::rhy2, false},
    {"RVY1", &TyreCoefficients::rvy1, false},
    {"RVY2", &TyreCoefficients::rvy2, false},
    {"RVY3", &TyreCoefficients::rvy3, false},
    {"RVY4", &TyreCoefficients::rvy4, false},
    {"RVY5", &TyreCoefficients::rvy5, false},
    {"RVY6", &TyreCoefficients::rvy6, false},
    {"PTY1", &TyreCoefficients::pty1, false},
    {"PTY2", &TyreCoefficients::pty2, false},
};

inline constexpr std::size_t kTyreCoefficientCount = std::size(kTyreCoefficientNames);

}  // namespace vehicle_dynamics
