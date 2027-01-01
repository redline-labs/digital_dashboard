#include "mk60e5/board/coil.h"

#include <algorithm>
#include <cmath>

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

// A piece of a switched coil's drive ends where its inductance changes and where its level is reached, no more.
constexpr int kMaxSwitchedPieces = 16;

// A switched coil on the rail. With a level: the full rail until the current has reached it once, then held there.
void advance_switched(RegulatorState& state, CoilPiece& piece, double dt, const CoilParams& coil, double rail_amps,
                      double freewheel_amps, double level_amps) {
    if (state.phase == RegulatorPhase::Off) {
        state.phase = RegulatorPhase::Rise;
    }

    const bool has_level = level_amps > 0;
    const auto take_level = [&] {
        if (has_level && piece.amps >= level_amps) {
            state.phase = RegulatorPhase::Steady;
        }
    };
    take_level();

    double left = dt;
    for (int pass = 0; pass < kMaxSwitchedPieces && left > 0; pass++) {
        double asymptote = rail_amps;
        double tau = coil.henries / coil.ohms;
        double hold = has_level && level_amps < rail_amps ? level_amps : kNoLevel;
        const bool held = has_level && state.phase == RegulatorPhase::Steady;
        const bool early = !held && piece.amps < coil.early_until_amps && coil.early_until_amps < rail_amps;
        if (held && piece.amps > std::min(level_amps, rail_amps)) {
            asymptote = freewheel_amps;
            hold = std::min(level_amps, rail_amps);
        } else if (early) {
            tau = coil.early_henries / coil.ohms;
            hold = coil.early_until_amps;
        }

        const double to_hold = std::isnan(hold) ? kInfinity : time_to_level(piece.amps, asymptote, tau, hold);
        // (held, the coil stays at its level for the rest of the piece)
        const double seconds = held ? left : std::min(left, to_hold);
        piece.integrate(asymptote, hold, tau, seconds, coil);
        left -= seconds;
        take_level();
    }
}

}  // namespace

const CoilParams& SolenoidBank::params(int valve) const {
    return valve < 4 ? inlet : valve < 8 ? outlet : valve < 10 ? isolation : suction;
}

const RegulatorParams& SolenoidBank::regulator(int valve) const {
    return valve < 4 ? inlet_regulator : valve == 8 ? front_isolation_regulator : isolation_regulator;
}

double SolenoidBank::readback_amps(int valve) const {
    const Coil& coil = at(valve);
    return coil.regulator.phase == RegulatorPhase::FallWait ? coil.regulator.kept_amps : coil.amps;
}

void SolenoidBank::advance(double dt, const Drives& drives, double volts) {
    if (dt <= 0) {
        return;
    }

    for (int valve = 0; valve < kCount; valve++) {
        advance_coil(valve, dt, drives[size_t(valve)], volts);
    }
    mean_seconds_ += dt;
    rms_seconds_ += dt;
}

void SolenoidBank::advance_coil(int valve, double dt, const Drive& drive, double volts) {
    Coil& coil = at(valve);
    CoilParams type = params(valve);
    type.ohms = coil.ohms(params(valve));
    const double tau = type.henries / type.ohms;
    const double rail_amps = volts / type.ohms;
    const double clamp_amps = -clamp_volts / type.ohms;
    const double freewheel_amps = -diode_volts / type.ohms;
    const bool driven = coil.fault == CoilFault::None && drive.enable && volts > 0;

    CoilPiece piece{.amps = coil.amps, .pulled_in = coil.pulled_in};
    if (coil.fault == CoilFault::Open) {
        piece.release();
    } else if (coil.fault == CoilFault::Short && volts > 0) {
        piece.integrate(rail_amps, kNoLevel, tau, dt, type);
    } else if (!driven) {
        const bool clamped = coil.fault == CoilFault::None && !drive.enable;
        if (piece.amps > 0 || coil.fault == CoilFault::Short) {
            piece.integrate(clamped ? clamp_amps : freewheel_amps, 0, tau, dt, type);
        } else {
            piece.release();
        }
    } else if (regulated(valve)) {
        type.pull_in_amps += regulator(valve).pull_in_amps_per_volt * (volts - kRailVolts);
        advance_regulated(coil.regulator, piece, dt,
                          {.coil = type,
                           .regulator = regulator(valve),
                           .setpoint_amps = drive.target_amps,
                           .configured = drive.configured,
                           .volts = volts,
                           .rail_amps = rail_amps,
                           .clamp_amps = clamp_amps,
                           .freewheel_amps = freewheel_amps});
    } else {
        advance_switched(coil.regulator, piece, dt, type, rail_amps, freewheel_amps, drive.target_amps);
    }

    if (!driven) {
        coil.regulator.phase = RegulatorPhase::Off;
    }

    coil.amps = std::max(0.0, piece.amps);
    coil.pulled_in = piece.pulled_in;
    coil.sum_amp_seconds += piece.amp_seconds;
    coil.sum_pulled_in_seconds += piece.pulled_in_seconds;
    coil.sum_amp_squared_seconds += piece.amp_squared_seconds;
}

double SolenoidBank::conductance(const Drives& drives) const {
    double siemens = 0;
    for (int valve = 0; valve < kCount; valve++) {
        const Coil& coil = at(valve);
        const bool conducting =
            coil.fault == CoilFault::Short || (coil.fault == CoilFault::None && drives[size_t(valve)].enable);
        if (conducting) {
            siemens += 1.0 / std::max(kMinTestPathOhms, coil.ohms(params(valve)) - kRelayPathOhms);
        }
    }
    return siemens;
}

std::array<double, SolenoidBank::kCount> SolenoidBank::currents() const {
    std::array<double, kCount> amps{};
    std::ranges::transform(coils_, amps.begin(), &Coil::amps);
    return amps;
}

SolenoidBank::StepMean SolenoidBank::take_means() {
    StepMean mean{};
    for (size_t i = 0; i < coils_.size(); i++) {
        Coil& coil = coils_[i];
        const bool passed = mean_seconds_ > 0;
        mean.amps[i] = passed ? coil.sum_amp_seconds / mean_seconds_ : coil.amps;
        mean.pulled_in_fraction[i] = passed ? coil.sum_pulled_in_seconds / mean_seconds_ : double(coil.pulled_in);
        coil.sum_amp_seconds = 0;
        coil.sum_pulled_in_seconds = 0;
    }
    mean_seconds_ = 0;
    return mean;
}

std::array<double, SolenoidBank::kCount> SolenoidBank::take_rms_currents() {
    std::array<double, kCount> rms{};
    for (size_t i = 0; i < coils_.size(); i++) {
        Coil& coil = coils_[i];
        rms[i] = rms_seconds_ > 0 ? std::sqrt(coil.sum_amp_squared_seconds / rms_seconds_) : coil.amps;
        coil.sum_amp_squared_seconds = 0;
    }
    rms_seconds_ = 0;
    return rms;
}

void SolenoidBank::save(std::vector<uint8_t>& out) const {
    put_value(out, coils_);
    put_value(out, mean_seconds_);
    put_value(out, rms_seconds_);
}

void SolenoidBank::load(const uint8_t*& in) {
    get_value(in, coils_);
    get_value(in, mean_seconds_);
    get_value(in, rms_seconds_);
}

}  // namespace sim::mk60e5
