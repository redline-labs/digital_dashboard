// The tyres built into the library, by name: a measured property file embedded in the program and read while it is
// compiled, and the sizes derived from it. A tyre set is a car's tyres with how they fit it.
//
// To add a measured tyre: put its .tir in src/data/, embed it in tyre_catalogue.cpp and list it there.
#pragma once

#include <span>
#include <string_view>

#include "vehicle_dynamics/tyre_coefficients.h"

namespace vehicle_dynamics {

struct CatalogueTyre {
    std::string_view name;
    std::string_view description;  // the size and where the coefficients come from
    const TyreCoefficients* coefficients;
    int fit_type;  // the property file's FITTYP
};

// The numbers are VehicleParams' fields of the same names.
struct TyreSet {
    std::string_view name;
    std::string_view description;
    const TyreCoefficients* front;
    const TyreCoefficients* rear;
    double road_friction;
    double road_sliding;
    double cornering_stiffness_scale_front;
    double cornering_stiffness_scale_rear;
};

std::span<const CatalogueTyre> tyre_catalogue();
std::span<const TyreSet> tyre_sets();

// nullptr for a name the catalogue does not hold
const CatalogueTyre* find_tyre(std::string_view name);
const TyreSet* find_tyre_set(std::string_view name);

// "conti-sc5-19": the measured Continental SportContact 5 in the E92 M3's 19-inch sizes.
const TyreSet& continental_sc5_19();

}  // namespace vehicle_dynamics
