// What every core and device agrees on.
#pragma once

#include <cstddef>
#include <cstdint>

namespace sim {

// A time that never comes (ticks or cycles): no event scheduled, nothing due, none known yet.
inline constexpr uint64_t kNever = ~uint64_t(0);

}  // namespace sim
