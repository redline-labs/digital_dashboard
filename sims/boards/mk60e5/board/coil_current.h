// A solenoid's current while its drive does not change: an exponential, integrated exactly.
#pragma once

#include <limits>

namespace sim::mk60e5 {

inline constexpr double kInfinity = std::numeric_limits<double>::infinity();
inline constexpr double kNoLevel = std::numeric_limits<double>::quiet_NaN();

// A coil and its armature.
struct CoilParams {
    double ohms;
    double henries;
    double pull_in_amps;  // the armature pulls in above this (an inlet's: the level its rise dwells at)
    double drop_out_amps;
    // A rise in two stages: with early_henries up to early_until_amps, then with henries. 0: one stage.
    double early_henries = 0;
    double early_until_amps = 0;
};

// Where the coil is, and what accumulated since the piece began.
struct CoilPiece {
    double amps;
    double amp_seconds = 0;
    double amp_squared_seconds = 0;  // what heats the coil
    double pulled_in_seconds = 0;
    bool pulled_in;

    // For `dt` seconds the current goes from its value toward `asymptote` with the time constant `tau`. From `hold_at`
    // on, if it gets there, it stays (kNoLevel: it does not stop).
    void integrate(double asymptote, double hold_at, double tau, double dt, const CoilParams& coil);
    void integrate_constant(double dt);
    // Nothing left in the coil.
    void release();
};

// The time from `start` to `level` on the way toward `asymptote`; kInfinity if it is never reached.
double time_to_level(double start, double asymptote, double tau, double level);

}  // namespace sim::mk60e5
