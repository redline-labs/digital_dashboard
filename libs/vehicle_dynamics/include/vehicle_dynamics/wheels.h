// The car's four wheels as a type, so that a quantity per wheel is indexed by name: omega[Wheel::RL].
#pragma once

#include <array>
#include <cstddef>

namespace vehicle_dynamics {

enum class Wheel { FL, FR, RL, RR };

inline constexpr std::array<Wheel, 4> kWheels = {Wheel::FL, Wheel::FR, Wheel::RL, Wheel::RR};

constexpr std::size_t index_of(Wheel wheel) {
    return static_cast<std::size_t>(wheel);
}

constexpr Wheel wheel_at(std::size_t index) {
    return kWheels[index];
}

constexpr bool is_right_side(Wheel wheel) {
    return wheel == Wheel::FR || wheel == Wheel::RR;
}

constexpr bool is_rear(Wheel wheel) {
    return wheel == Wheel::RL || wheel == Wheel::RR;
}

// One value per wheel. Trivially copyable when T is.
template <class T>
struct PerWheel {
    std::array<T, 4> items{};

    constexpr T& operator[](Wheel wheel) {
        return items[index_of(wheel)];
    }

    constexpr const T& operator[](Wheel wheel) const {
        return items[index_of(wheel)];
    }

    static constexpr PerWheel all(const T& value) {
        return PerWheel{{value, value, value, value}};
    }
};

}  // namespace vehicle_dynamics
