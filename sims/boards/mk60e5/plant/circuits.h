// The two brake circuits as a type, one per axle, so that a quantity per circuit is indexed by name.
#pragma once

#include <array>
#include <cstddef>

#include "vehicle_dynamics/wheels.h"

namespace sim::mk60e5 {

using vehicle_dynamics::is_rear;
using vehicle_dynamics::kWheels;
using vehicle_dynamics::PerWheel;
using vehicle_dynamics::Wheel;

enum class Circuit { Front, Rear };

inline constexpr std::array<Circuit, 2> kCircuits = {Circuit::Front, Circuit::Rear};

constexpr std::size_t index_of(Circuit circuit) {
    return static_cast<std::size_t>(circuit);
}

constexpr Circuit circuit_at(std::size_t index) {
    return kCircuits[index];
}

constexpr Circuit circuit_of(Wheel wheel) {
    return is_rear(wheel) ? Circuit::Rear : Circuit::Front;
}

// The two wheels a circuit brakes: left first.
constexpr std::array<Wheel, 2> wheels_of(Circuit circuit) {
    return circuit == Circuit::Front ? std::array{Wheel::FL, Wheel::FR} : std::array{Wheel::RL, Wheel::RR};
}

// One value per circuit. Trivially copyable when T is.
template <class T>
struct PerCircuit {
    std::array<T, 2> items{};

    constexpr T& operator[](Circuit circuit) {
        return items[index_of(circuit)];
    }

    constexpr const T& operator[](Circuit circuit) const {
        return items[index_of(circuit)];
    }

    static constexpr PerCircuit all(const T& value) {
        return PerCircuit{{value, value}};
    }
};

}  // namespace sim::mk60e5
