#include "mk60e5/board/coil_current.h"

#include <algorithm>
#include <cmath>

namespace sim::mk60e5 {

double time_to_level(double start, double asymptote, double tau, double level) {
    const bool behind = (level - start) * (asymptote - start) <= 0 && level != start;
    const bool past_asymptote = (level - asymptote) * (start - asymptote) <= 0;
    if (behind || past_asymptote) {
        return kInfinity;
    }

    return tau * std::log((start - asymptote) / (level - asymptote));
}

void CoilPiece::release() {
    amps = 0;
    pulled_in = false;
}

void CoilPiece::integrate_constant(double dt) {
    amp_seconds += amps * dt;
    amp_squared_seconds += amps * amps * dt;
    if (pulled_in) {
        pulled_in_seconds += dt;
    }
}

void CoilPiece::integrate(double asymptote, double hold_at, double tau, double dt, const CoilParams& coil) {
    if (dt <= 0) {
        return;
    }

    const double start = amps;
    const bool has_hold = !std::isnan(hold_at);
    if (start == asymptote || (has_hold && start == hold_at)) {
        integrate_constant(dt);
        return;
    }

    const double hold_time = has_hold ? time_to_level(start, asymptote, tau, hold_at) : kInfinity;
    const double moving_time = std::min(dt, hold_time);
    const double decay = std::exp(-moving_time / tau);
    const double end_amps = moving_time == hold_time ? hold_at : asymptote + (start - asymptote) * decay;

    // i(t) = a + d e^(-t/tau), d = start - a: the integrals of i and of i^2 = a^2 + 2 a d e^(-t/tau) + d^2 e^(-2t/tau)
    const double offset = start - asymptote;
    const double moving_amp_seconds = asymptote * moving_time + offset * tau * (1 - decay);
    const double moving_amp_squared_seconds = asymptote * asymptote * moving_time +
                                              2 * asymptote * offset * tau * (1 - decay) +
                                              offset * offset * tau / 2 * (1 - decay * decay);

    // The terms are of the order of a^2 t and cancel, so for a short rise from 0 A the rounding is larger than the
    // result and of either sign; the root of a negative mean square is no current. i is monotonic, so its integrals lie
    // between those of its two ends (i^2 from 0 if it crosses zero).
    const double low = std::min(start, end_amps);
    const double high = std::max(start, end_amps);
    const double least_square = low <= 0 && high >= 0 ? 0 : std::min(low * low, high * high);
    const double most_square = std::max(low * low, high * high);
    amp_seconds += std::clamp(moving_amp_seconds, low * moving_time, high * moving_time);
    amp_squared_seconds +=
        std::clamp(moving_amp_squared_seconds, least_square * moving_time, most_square * moving_time);

    // The armature moves at most once on a monotonic piece.
    const bool rising = asymptote > start;
    double crossing_time = kInfinity;
    if (!pulled_in && rising) {
        crossing_time = time_to_level(start, asymptote, tau, coil.pull_in_amps);
    } else if (pulled_in && !rising) {
        crossing_time = time_to_level(start, asymptote, tau, coil.drop_out_amps);
    }

    if (crossing_time < moving_time) {
        pulled_in_seconds += pulled_in ? crossing_time : moving_time - crossing_time;
        pulled_in = !pulled_in;
    } else if (pulled_in) {
        pulled_in_seconds += moving_time;
    }

    amps = end_amps;
    if (moving_time < dt) {
        integrate_constant(dt - moving_time);
    }
}

}  // namespace sim::mk60e5
