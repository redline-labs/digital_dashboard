#include "vehicle_dynamics/tyre_catalogue.h"

#include "vehicle_dynamics/tir_format.h"

namespace vehicle_dynamics {

namespace {

// Continental SportContact 5 SSR 255/35 R19 92Y (a run-flat), MF 5.2 (FITTYP 6), at 2.4 bar: flat-track measurements on
// dry sandpaper at 40 km/h, with Continental's speed gradients. Measured as a right tyre.
// (#embed in C++ is an extension before C++26: clang says so, GCC does not)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
#endif
constexpr char kContiSc5Text[] = {
#embed "data/continental_sportcontact5_255_35R19.tir"
};
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
constexpr TirReading kContiSc5 = read_embedded_tir(kContiSc5Text);

// A file that does not read fails the build with the reader's message. (A computed message is C++26; both compilers
// take it in C++23 and say so.)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wc++26-extensions"
static_assert(kContiSc5.ok(), kContiSc5.error);
#pragma GCC diagnostic pop

// 245/35 R19 is {0.245, 0.35, 19}.
struct TyreSize {
    double width_m;
    double aspect_ratio;
    double rim_diameter_in;

    constexpr double nominal_radius_m() const {
        return rim_diameter_in * 0.0254 / 2 + width_m * aspect_ratio;
    }
};

// A size of a tyre line that was measured in another size. Only what is known to carry over changes:
// - the unloaded radius, in proportion to the nominal one. It sets the relaxation lengths.
// - the cornering stiffness, in proportion to the section width (LKY): first order only, and of little weight, since
//   each axle's stiffness is refitted to the car. A lower sidewall stiffens it too, by an amount no data here gives.
// Not the slip stiffness (a wider tyre's contact patch is wider and shorter: the two effects roughly cancel), nor the
// friction and its load sensitivity (the sizes' load ratings would move mu by under 1 %).
constexpr TyreCoefficients resized(const TyreFile& measured, TyreSize size) {
    TyreCoefficients tyre = measured.coefficients;
    const double measured_nominal_radius = measured.rim_radius_m + measured.width_m * measured.aspect_ratio;
    tyre.unloaded_radius *= size.nominal_radius_m() / measured_nominal_radius;
    tyre.lky *= size.width_m / measured.width_m;
    return tyre;
}

static_assert(kContiSc5.file.width_m == 0.255 && kContiSc5.file.aspect_ratio == 0.35 &&
                  kContiSc5.file.rim_radius_m == 0.2413,
              "the derived sizes scale from a 255/35 R19");

constexpr TyreCoefficients kContiSc5Front = resized(kContiSc5.file, {0.245, 0.35, 19});
constexpr TyreCoefficients kContiSc5Rear = resized(kContiSc5.file, {0.265, 0.30, 19});

constexpr CatalogueTyre kTyres[] = {
    {"conti-sc5-255-35r19", "Continental SportContact 5 SSR 255/35 R19, measured (MF 5.2, 2.4 bar, sandpaper)",
     &kContiSc5.file.coefficients, kContiSc5.file.fit_type},
    {"conti-sc5-245-35r19", "Continental SportContact 5 SSR 245/35 R19, derived from the measured 255/35 R19",
     &kContiSc5Front, kContiSc5.file.fit_type},
    {"conti-sc5-265-30r19", "Continental SportContact 5 SSR 265/30 R19, derived from the measured 255/35 R19",
     &kContiSc5Rear, kContiSc5.file.fit_type},
};

constexpr TyreSet kTyreSets[] = {
    {.name = "conti-sc5-19",
     .description = "Continental SportContact 5 SSR, 245/35 R19 front and 265/30 R19 rear (the E92 M3's 19-inch sizes)",
     .front = &kContiSc5Front,
     .rear = &kContiSc5Rear,
     // Sandpaper grips more than a dry road: 0.80 puts the peaks at the M3's static loads at mu 1.10 braking and 0.99
     // cornering (40 km/h), what its published stops (1.05 to 1.15 g mean from 100 km/h) and skidpad (0.95 g) ask for.
     .road_friction = 0.80,
     .road_sliding = 0.65,
     // Fitted so that the steady yaw rate follows the brake controller's own model of the car, at the static loads on
     // the dry road at 100 km/h. They hold the suspension's compliance and steer, not the tyre's.
     .cornering_stiffness_scale_front = 0.8241,
     .cornering_stiffness_scale_rear = 1.3015},
};

template <class T>
const T* find_by_name(std::span<const T> items, std::string_view name) {
    for (const T& item : items) {
        if (item.name == name) {
            return &item;
        }
    }

    return nullptr;
}

}  // namespace

std::span<const CatalogueTyre> tyre_catalogue() {
    return kTyres;
}

std::span<const TyreSet> tyre_sets() {
    return kTyreSets;
}

const CatalogueTyre* find_tyre(std::string_view name) {
    return find_by_name(tyre_catalogue(), name);
}

const TyreSet* find_tyre_set(std::string_view name) {
    return find_by_name(tyre_sets(), name);
}

const TyreSet& continental_sc5_19() {
    return kTyreSets[0];
}

}  // namespace vehicle_dynamics
