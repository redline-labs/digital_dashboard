// Internal to the library.
#pragma once

#include <cstddef>
#include <span>

namespace vehicle_dynamics::internal {

// A curve's value at x: linear between its points (`x_of` rising), held beyond the first and last; 0 without points.
template <class Point>
double interpolate(std::span<const Point> points, double Point::* x_of, double Point::* y_of, double x) {
    if (points.empty()) {
        return 0;
    }

    if (x <= points.front().*x_of) {
        return points.front().*y_of;
    }

    std::size_t upper = 1;
    while (upper < points.size() && x > points[upper].*x_of) {
        upper++;
    }

    if (upper == points.size()) {
        return points.back().*y_of;
    }

    const Point& a = points[upper - 1];
    const Point& b = points[upper];
    return a.*y_of + (b.*y_of - a.*y_of) * (x - a.*x_of) / (b.*x_of - a.*x_of);
}

}  // namespace vehicle_dynamics::internal
