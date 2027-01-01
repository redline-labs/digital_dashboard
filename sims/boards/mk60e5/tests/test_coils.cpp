// The solenoids and the current regulators against their closed forms and against a unit's readings (November 2026).
// Those are the read-back's, in counts of 400/51 mA, sampled every millisecond from the latch on.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

#include "mctest/test.h"
#include "mk60e5/board/coil.h"
#include "valve_bench.h"

using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

using Drives = SolenoidBank::Drives;

bool near(double value, double expected, double within) {
    return std::abs(value - expected) <= within;
}

// With the ASIC's reading of no current.
int counts(double amps) {
    return int(std::max(10L, std::lround(amps * 1000 * 51.0 / 100.0))) >> 2;
}

Drives only(int valve, SolenoidBank::Drive drive) {
    Drives drives{};
    drives[size_t(valve)] = drive;
    return drives;
}

// The read-back `ms` milliseconds on from now, sample by sample; [0] is now.
std::vector<int> sample(SolenoidBank& bank, int valve, const Drives& drives, int ms, double volts = kRailVolts) {
    std::vector<int> reads = {counts(bank.amps(valve))};
    for (int k = 0; k < ms; k++) {
        bank.advance(0.001, drives, volts);
        reads.push_back(counts(bank.amps(valve)));
    }
    return reads;
}

std::vector<int> drive_from_rest(int valve, int setpoint, int ms, double volts = kRailVolts, bool configured = true) {
    SolenoidBank bank;
    const Drives drives =
        only(valve, {.enable = true, .target_amps = counts_to_amps(setpoint), .configured = configured});
    return sample(bank, valve, drives, ms, volts);
}

std::vector<int> step_from(int valve, int from, int to, int ms) {
    SolenoidBank bank;
    Drives drives = only(valve, {.enable = true, .target_amps = counts_to_amps(from)});
    bank.advance(0.1, drives, true);
    drives[size_t(valve)].target_amps = counts_to_amps(to);
    return sample(bank, valve, drives, ms);
}

// When the read-back is highest within the first `to_ms`.
int peak_ms(const std::vector<int>& reads, int to_ms) {
    return int(std::max_element(reads.begin() + 1, reads.begin() + to_ms + 1) - reads.begin());
}

bool settled_from(const std::vector<int>& reads, int from_ms, int level, int within) {
    return std::all_of(reads.begin() + from_ms, reads.end(),
                       [&](int read) { return std::abs(read - level) <= within; });
}

// An inlet held at `from` amps for 100 ms and then set to `to`.
struct StepDown {
    double held_ms = -1;       // until the read-back left its last reading; -1: never
    double lowest_amps = 1e9;  // from then on
    double amps = 0;           // at at_ms after the step
    double readback = 0;
};
StepDown inlet_step_down(double from, double to, double at_ms, double volts = kRailVolts) {
    constexpr double kPiece = 10e-6;
    SolenoidBank bank;
    Drives drives = only(kInletFl, {.enable = true, .target_amps = from});
    bank.advance(0.1, drives, volts);
    const double held = bank.readback_amps(kInletFl);
    drives[kInletFl].target_amps = to;

    StepDown result;
    for (int piece = 1; piece <= 2500; piece++) {
        bank.advance(kPiece, drives, volts);
        const double ms = piece * kPiece * 1e3;
        if (result.held_ms < 0 && !near(bank.readback_amps(kInletFl), held, 0.002)) {
            result.held_ms = ms;
        }
        if (result.held_ms >= 0) {
            result.lowest_amps = std::min(result.lowest_amps, bank.amps(kInletFl));
        }
        if (near(ms, at_ms, kPiece * 1e3 / 2)) {
            result.amps = bank.amps(kInletFl);
            result.readback = bank.readback_amps(kInletFl);
        }
    }
    return result;
}

}  // namespace

// ---------------------------------------------------------------------- the coils

TEST(usv_rises_holds_and_decays) {
    SolenoidBank bank;
    Drives drives = only(kFrontUsv, {.enable = true, .target_amps = 1.8});
    const double ohms = kIsolationCoil.ohms;
    const double tau = kIsolationCoil.henries / ohms;
    const double rail_amps = kRailVolts / ohms;
    bank.advance(0.001, drives, true);
    CHECK(near(bank.amps(kFrontUsv), rail_amps * (1 - std::exp(-0.001 / tau)), 1e-9));
    CHECK(near(bank.take_means().amps[kFrontUsv], rail_amps - rail_amps * tau * (1 - std::exp(-0.001 / tau)) / 0.001,
               1e-9));
    bank.advance(0.002, drives, true);
    CHECK(bank.amps(kFrontUsv) > 1.035);

    double peak = 0;
    for (int i = 0; i < 500; i++) {
        bank.advance(0.0001, drives, true);
        peak = std::max(peak, bank.amps(kFrontUsv));
    }
    const double expected_peak = 1.8 * (1 + bank.isolation_regulator.overshoot.at(1800));
    CHECK(peak <= expected_peak + 1e-9 && peak > expected_peak - 0.03);
    CHECK_EQ(bank.amps(kFrontUsv), 1.8);
    CHECK_EQ(bank.phase(kFrontUsv), RegulatorPhase::Steady);

    // a step down: toward the freewheel current
    drives[kFrontUsv].target_amps = 1.0;
    bank.advance(0.0003, drives, true);
    const double freewheel = -kFreewheelDiodeVolts / ohms;
    CHECK(near(bank.amps(kFrontUsv),
               freewheel + (1.8 - freewheel) * std::exp(-0.0003 / bank.isolation_regulator.fall_fast_tau_seconds),
               1e-9));
    bank.advance(0.05, drives, true);
    CHECK_EQ(bank.amps(kFrontUsv), 1.0);

    // off: the clamp
    drives[kFrontUsv].enable = false;
    bank.advance(0.001, drives, true);
    CHECK_EQ(bank.amps(kFrontUsv), 0.0);
    CHECK_EQ(bank.phase(kFrontUsv), RegulatorPhase::Off);

    drives[kFrontUsv].enable = true;
    bank.advance(0.01, drives, false);
    CHECK_EQ(bank.amps(kFrontUsv), 0.0);
}

TEST(series_resistance_limits_the_current) {
    SolenoidBank bank;
    const Drives drives = only(kFrontUsv, {.enable = true, .target_amps = 1.8});
    const double healthy = bank.conductance(drives);
    bank.set_series_ohms(kFrontUsv, 4);
    bank.advance(0.1, drives, true);
    CHECK(near(bank.amps(kFrontUsv), kRailVolts / (kIsolationCoil.ohms + 4), 1e-6));
    CHECK(bank.conductance(drives) < healthy);
}

TEST(outlet_rises_in_two_stages_and_pulls_in) {
    SolenoidBank bank;
    Drives drives = only(kOutletFl, {.enable = true});
    const CoilParams& coil = kOutletCoil;
    const double rail_amps = kRailVolts / coil.ohms;
    const double early = coil.early_henries / coil.ohms * std::log(rail_amps / (rail_amps - coil.early_until_amps));
    const double pull_in = early + coil.henries / coil.ohms *
                                       std::log((rail_amps - coil.early_until_amps) / (rail_amps - coil.pull_in_amps));
    CHECK(near(pull_in, 0.00065, 0.00005));
    bank.advance(early, drives, true);
    CHECK(near(bank.amps(kOutletFl), coil.early_until_amps, 1e-9));
    bank.advance(pull_in - early - 1e-6, drives, true);
    CHECK(!bank.pulled_in(kOutletFl));
    bank.advance(2e-6, drives, true);
    CHECK(bank.pulled_in(kOutletFl));
    drives[kOutletFl].enable = false;
    bank.advance(0.01, drives, true);
    CHECK(!bank.pulled_in(kOutletFl));
    CHECK_EQ(bank.amps(kOutletFl), 0.0);
}

TEST(open_and_shorted_coils) {
    SolenoidBank bank;
    bank.set_fault(kInletFl, CoilFault::Open);
    bank.set_fault(kInletFr, CoilFault::Short);
    bank.advance(0.1, only(kInletFl, {.enable = true, .target_amps = 1.5}), true);
    CHECK_EQ(bank.amps(kInletFl), 0.0);
    CHECK(near(bank.amps(kInletFr), kRailVolts / kInletCoil.ohms, 1e-6));
}

// A drive of 0.3 ms leaves an outlet shut. One of n ms opens it for at least n - 0.7 ms, and at most for what the clamp
// needs to the drop-out on top of n.
TEST(outlet_opens_for_its_commanded_time) {
    const auto open_seconds = [](double drive_seconds) {
        SolenoidBank bank;
        bank.advance(drive_seconds, only(kOutletFl, {.enable = true}), true);
        const double end_amps = bank.amps(kOutletFl);
        bank.advance(0.02 - drive_seconds, {}, true);
        return std::pair{bank.take_means().pulled_in_fraction[kOutletFl] * 0.02, end_amps};
    };
    CHECK_EQ(open_seconds(0.3e-3).first, 0.0);
    for (int n = 1; n <= 10; n++) {
        const auto [open, end_amps] = open_seconds(n * 1e-3);
        const double decay = (end_amps - kOutletCoil.drop_out_amps) * kOutletCoil.henries / kDriverClampVolts;
        CHECK(open > n * 1e-3 - 0.7e-3);
        CHECK(open < n * 1e-3 + decay);
    }
}

// Without the rail a current decays through the freewheel diode, which is slow; switched off it has the clamp.
TEST(ways_to_decay) {
    for (const CoilFault fault : {CoilFault::None, CoilFault::Short}) {
        SolenoidBank bank;
        const Drives drives = only(kOutletFl, {.enable = true});
        bank.advance(0.1, drives, true);
        bank.set_fault(kOutletFl, fault);
        const double amps = bank.amps(kOutletFl);
        bank.advance(0.003, drives, false);
        const double freewheel = -kFreewheelDiodeVolts / kOutletCoil.ohms;
        const double tau = kOutletCoil.henries / kOutletCoil.ohms;
        CHECK(near(bank.amps(kOutletFl), freewheel + (amps - freewheel) * std::exp(-0.003 / tau), 1e-9));
        CHECK(bank.pulled_in(kOutletFl));
        bank.advance(0.1, drives, false);
        CHECK_EQ(bank.amps(kOutletFl), 0.0);
        CHECK(!bank.pulled_in(kOutletFl));
    }

    SolenoidBank bank;
    bank.advance(0.1, only(kOutletFl, {.enable = true}), true);
    const double amps = bank.amps(kOutletFl);
    bank.advance(0.001, {}, true);
    const double clamp = -kDriverClampVolts / kOutletCoil.ohms;
    CHECK(near(bank.amps(kOutletFl), clamp + (amps - clamp) * std::exp(-0.001 * kOutletCoil.ohms / kOutletCoil.henries),
               1e-9));
    bank.set_fault(kOutletFl, CoilFault::Open);
    bank.advance(1e-6, {}, true);
    CHECK_EQ(bank.amps(kOutletFl), 0.0);
    CHECK(!bank.pulled_in(kOutletFl));
}

// The battery's path has more resistance than the test supply's.
TEST(conductance_of_the_conducting_coils) {
    SolenoidBank bank;
    Drives drives = only(kOutletFl, {.enable = true});
    const double outlet = 1 / (kOutletCoil.ohms - kRelayPathOhms);
    CHECK(near(bank.conductance(drives), outlet, 1e-12));
    drives[kFrontHsv].enable = true;
    const double both = outlet + 1 / (kSuctionCoil.ohms - kRelayPathOhms);
    CHECK(near(bank.conductance(drives), both, 1e-12));
    bank.set_fault(kFrontHsv, CoilFault::Open);
    CHECK(near(bank.conductance(drives), outlet, 1e-12));
    bank.set_fault(kOutletRr, CoilFault::Short);
    CHECK(near(bank.conductance(drives), 2 * outlet, 1e-12));
}

TEST(switched_valves_draw_a_units_currents) {
    SolenoidBank bank;
    Drives drives = only(kOutletRr, {.enable = true});
    drives[kFrontHsv].enable = true;
    bank.advance(0.9, drives, true);
    CHECK(near(bank.amps(kOutletRr), 2.155, 0.025));
    CHECK(near(bank.amps(kFrontHsv), kRailVolts / 4.64, 0.01));
    CHECK(bank.pulled_in(kOutletRr));
    CHECK(bank.pulled_in(kFrontHsv));

    // an outlet pulsed every 10 ms: the supply's mean current, which sees nothing of the clamp's decay
    for (const auto& [on_ms, measured] : {std::pair{1, 0.029}, std::pair{2, 0.084}, std::pair{5, 0.377}}) {
        SolenoidBank pulsed;
        double amp_seconds = 0;
        for (int pulse = 0; pulse < 60; pulse++) {
            pulsed.take_means();
            pulsed.advance(on_ms * 0.001, only(kOutletFl, {.enable = true}), true);
            amp_seconds += pulsed.take_means().amps[kOutletFl] * on_ms * 0.001;
            pulsed.advance((10 - on_ms) * 0.001, {}, true);
        }
        CHECK(near(amp_seconds / 0.6, measured, 0.25 * measured));
    }
}

// A suction valve with a level rises at the full rail up to it, and is held there.
TEST(suction_valve_is_held_at_its_level) {
    SolenoidBank bank;
    const double level = (0xE9 << 2) / 505.0;
    const Drives drives = only(kFrontHsv, {.enable = true, .target_amps = level});
    bank.advance(0.002, drives, true);
    CHECK(near(bank.amps(kFrontHsv), 0.87, 0.087));
    bank.advance(0.001, drives, true);
    CHECK(near(bank.amps(kFrontHsv), 1.35, 0.135));
    bank.advance(0.003, drives, true);
    CHECK_EQ(bank.amps(kFrontHsv), level);
    bank.advance(0.5, drives, true);
    CHECK_EQ(bank.amps(kFrontHsv), level);
    CHECK(near(level * level * kSuctionCoil.ohms, 15.6, 0.3));  // watts, as the supply shows

    // however little above its level it is
    SolenoidBank above;
    above.advance(0.01, drives, true);
    Drives lower = drives;
    lower[kFrontHsv].target_amps = std::nextafter(level, 0.0);
    above.advance(1e-4, lower, true);
    CHECK_EQ(above.amps(kFrontHsv), lower[kFrontHsv].target_amps);
}

// The rail falls so far that it cannot hold the level: the current follows it down, and comes back.
TEST(held_level_follows_a_weak_rail) {
    SolenoidBank bank;
    const Drives drives = only(kFrontHsv, {.enable = true, .target_amps = 2});
    bank.advance(0.05, drives, true);
    CHECK_EQ(bank.amps(kFrontHsv), 2.0);
    bank.advance(0.2, drives, 4.64);
    CHECK(near(bank.amps(kFrontHsv), 1, 1e-9));
    bank.advance(0.2, drives, true);
    CHECK_EQ(bank.amps(kFrontHsv), 2.0);
    CHECK_EQ(bank.phase(kFrontHsv), RegulatorPhase::Steady);
}

// ---------------------------------------------------------------------- the regulators

TEST(configured_regulators_follow_a_unit) {
    for (const int setpoint : {63, 127, 191}) {
        const std::vector<int> inlet = drive_from_rest(kInletFl, setpoint, 900);
        CHECK(near(inlet[1], 55, 5));
        CHECK(settled_from(inlet, 10, setpoint, 2));
        CHECK(settled_from(inlet, 12, setpoint, 1));
        const std::vector<int> usv = drive_from_rest(kFrontUsv, setpoint, 900);
        CHECK(near(usv[1], 80, 8) || (setpoint == 63 && usv[1] <= 70));
        CHECK(settled_from(usv, 14, setpoint, 2));
        CHECK(settled_from(usv, 20, setpoint, 1));
    }

    // an inlet's peak is one sample after the setpoint's crossing
    struct Peak {
        int setpoint;
        int ms;
        int lowest;
        int highest;
    };
    for (const Peak& peak : {Peak{127, 5, 169, 183}, Peak{178, 6, 212, 232}, Peak{191, 6, 212, 232},
                             Peak{204, 7, 245, 300}, Peak{229, 7, 245, 300}}) {
        const std::vector<int> inlet = drive_from_rest(kInletFl, peak.setpoint, 20);
        CHECK_EQ(peak_ms(inlet, 8), peak.ms);
        CHECK(inlet[size_t(peak.ms)] >= peak.lowest && inlet[size_t(peak.ms)] <= peak.highest);
    }
    CHECK(drive_from_rest(kInletFl, 127, 20)[6] < 127);  // the dip
    CHECK(drive_from_rest(kInletFl, 191, 20)[7] <= 195);
    const std::vector<int> inlet_500 = drive_from_rest(kInletFl, 63, 20);
    CHECK(inlet_500[size_t(peak_ms(inlet_500, 8))] <= 70);

    const std::vector<int> usv_1500 = drive_from_rest(kFrontUsv, 191, 20);
    const int at = peak_ms(usv_1500, 8);
    CHECK(near(at, 5, 1));
    CHECK(near(usv_1500[size_t(at)], 235, 10));
    const std::vector<int> usv_1000 = drive_from_rest(kFrontUsv, 127, 20);
    CHECK(near(usv_1000[size_t(peak_ms(usv_1000, 8))], 137, 8));
}

// 1000 mA from rest: the first sample and the peak, at three supply voltages.
TEST(regulators_follow_the_supply) {
    struct Case {
        int valve;
        double volts;
        int first;
        int peak;
        int ms;
    };
    for (const Case& c :
         {Case{kInletFl, 10.0, 41, 158, 8}, Case{kInletFl, 13.5, 53, 174, 5}, Case{kInletFl, 16.0, 65, 185, 4},
          Case{kFrontUsv, 10.0, 56, 146, 5}, Case{kFrontUsv, 13.5, 73, 138, 4}, Case{kFrontUsv, 16.0, 100, 136, 4}}) {
        const std::vector<int> reads = drive_from_rest(c.valve, 127, 30, c.volts);
        CHECK(near(reads[1], c.first, 12));
        const int at = peak_ms(reads, 8);
        CHECK(near(reads[size_t(at)], c.peak, c.peak / 10));
        CHECK(near(at, c.ms, 1) || c.valve == kFrontUsv);
        CHECK(settled_from(reads, 20, 127, 1));
    }
    const std::vector<int> usv = drive_from_rest(kFrontUsv, 204, 30, 10.0);
    CHECK(usv[size_t(peak_ms(usv, 8))] >= 255);  // the top of the read-back
}

TEST(unconfigured_regulators_let_go) {
    struct Case {
        int valve;
        int setpoint;
        int held;
        int decay_ms;  // the first reading under 0.85 of that
        int floor;
    };
    for (const Case& c :
         {Case{kInletFl, 63, 54, 29, 13}, Case{kInletFl, 127, 109, 9, 13}, Case{kFrontUsv, 63, 56, 40, 20},
          Case{kFrontUsv, 127, 113, 15, 20}, Case{kFrontUsv, 191, 162, 5, 20}}) {
        const std::vector<int> reads = drive_from_rest(c.valve, c.setpoint, 300, kRailVolts, false);
        const auto top = std::max_element(reads.begin() + 2, reads.begin() + c.decay_ms - 1);
        CHECK(near(*top, c.held, 8));
        const auto decay = std::find_if(top, reads.end(), [&](int read) { return read < 0.85 * *top; });
        CHECK(near(double(decay - reads.begin()), c.decay_ms, 2));
        CHECK(settled_from(reads, 200, c.floor, 1));
    }

    // only a new drive holds again, not a higher setpoint; the configuration does at once
    SolenoidBank bank;
    Drives drives = only(kFrontUsv, {.enable = true, .target_amps = 1.0, .configured = false});
    bank.advance(0.1, drives, true);
    CHECK(counts(bank.amps(kFrontUsv)) <= 21);
    drives[kFrontUsv].target_amps = 1.5;
    bank.advance(0.01, drives, true);
    CHECK(counts(bank.amps(kFrontUsv)) <= 21);
    bank.advance(0.002, {}, true);
    drives[kFrontUsv].target_amps = 1.0;
    bank.advance(0.005, drives, true);
    CHECK(counts(bank.amps(kFrontUsv)) >= 110);
    bank.advance(0.1, drives, true);
    drives[kFrontUsv].configured = true;
    bank.advance(0.05, drives, true);
    CHECK_EQ(bank.amps(kFrontUsv), 1.0);
}

// 400 to 880 mA: the front USV's current stops for 2 ms on the way, the rear one's does not.
TEST(usv_steps_up_from_a_held_current) {
    const std::vector<int> front = step_from(kFrontUsv, 51, 112, 4);
    const std::vector<int> rear = step_from(kRearUsv, 51, 112, 4);
    const std::vector<int> far = step_from(kFrontUsv, 63, 191, 3);
    constexpr double kFront[] = {0, 101, 103.5, 112, 116.5};
    constexpr double kRear[] = {0, 98, 109.5, 114.5, 115.5};
    constexpr double kFar[] = {0, 124, 180, 215};
    for (size_t k = 1; k < std::size(kFront); k++) {
        CHECK(near(front[k], kFront[k], 3));
        CHECK(near(rear[k], kRear[k], 4));
    }
    CHECK(rear[2] - front[2] >= 6);
    for (size_t k = 1; k < std::size(kFar); k++) {
        CHECK(near(far[k], kFar[k], 12));
    }
}

TEST(usv_steps_down) {
    const std::vector<int> to_110 = step_from(kFrontUsv, 112, 14, 60);
    constexpr int kTo110[] = {112, 85, 74, 65, 59, 53, 49, 45, 42, 41};
    for (size_t k = 0; k < std::size(kTo110); k++) {
        CHECK(near(to_110[k], kTo110[k], 1));
    }
    CHECK(near(to_110.back(), 14, 1));
    const std::vector<int> to_400 = step_from(kFrontUsv, 112, 51, 60);
    constexpr int kTo400[] = {112, 87, 75, 66, 59, 54, 49, 46};
    for (size_t k = 0; k < std::size(kTo400); k++) {
        CHECK(near(to_400[k], kTo400[k], 2));
    }
    CHECK(near(to_400[12], 50, 1));
}

TEST(inlet_steps_down) {
    // the drive stops and the read-back keeps its reading, until the setpoint is reached from above
    for (const auto& [amps, held_ms] :
         {std::pair{0.220, 2.95}, std::pair{0.275, 2.49}, std::pair{0.330, 2.23}, std::pair{0.392, 1.96}}) {
        const StepDown step = inlet_step_down(1.098, amps, 20);
        CHECK(near(step.held_ms, held_ms, 0.15));
        CHECK(step.lowest_amps >= 0.78 * amps && step.lowest_amps <= 0.95 * amps);
        CHECK(near(step.amps, amps, 0.02 * amps));
        CHECK(near(step.readback, step.amps, 1e-9));
    }
    const StepDown small = inlet_step_down(1.490, 1.098, 10);
    CHECK(near(small.held_ms, 0.5, 0.15));
    CHECK(small.lowest_amps > 0.85 * 1.098 && small.lowest_amps < 0.95 * 1.098);

    // under 59 mA: off for good
    const StepDown early = inlet_step_down(1.098, 0.039, 1.3);
    CHECK(early.amps > 0.2 && early.amps < 0.35);
    CHECK(near(early.readback, 1.098, 0.01));
    CHECK(inlet_step_down(1.098, 0.039, 2).amps < 0.01);
    const StepDown off = inlet_step_down(1.098, 0.039, 20);
    CHECK(off.held_ms < 0);
    CHECK_EQ(off.amps, 0.0);

    // between: off for about 4 ms, then the least current
    const StepDown low = inlet_step_down(1.098, 0.086, 20);
    CHECK(low.held_ms > 3.5 && low.held_ms < 4.8);
    CHECK(low.amps > 0.095 && low.amps < 0.155);
}

TEST(inlets_least_current_follows_the_supply) {
    const double count = counts_to_amps(1) / 4;  // of the read-back with its two lowest bits
    CHECK(near(inlet_step_down(1.098, 0.078, 20).amps, 54 * count, 2 * count));
    CHECK(near(inlet_step_down(1.098, 0.063, 20).amps, 54 * count, 2 * count));
    CHECK(near(inlet_step_down(1.098, 0.110, 20).amps, 0.110, 2 * count));
    CHECK(near(inlet_step_down(1.098, 0.078, 20, 16).amps, 73 * count, 2 * count));
    CHECK(near(inlet_step_down(1.098, 0.110, 20, 16).amps, 73 * count, 2 * count));
    CHECK(near(inlet_step_down(1.098, 0.078, 20, 10).amps, 0.078, 2 * count));
}

// The regulator takes over at a clock of its own, which an armature that has not moved or a rail that cannot drive the
// current must not start again and again: every setpoint is reached.
TEST(inlet_settles_at_every_setpoint) {
    for (const double volts : {10.0, 13.5, 16.0}) {
        for (int milliamps = 200; milliamps <= 1200; milliamps += 5) {
            SolenoidBank bank;
            const double amps = milliamps / 1000.0;
            const Drives drives = only(kInletFl, {.enable = true, .target_amps = amps});
            for (int i = 0; i < 300; i++) {
                bank.advance(0.0001, drives, volts);
            }
            bank.advance(0.05, drives, volts);
            mctest::check(near(bank.amps(kInletFl), amps, 1e-9),
                          ("settles at " + std::to_string(milliamps) + " mA").c_str());
        }
    }
}

// ---------------------------------------------------------------------- what accumulates, and the snapshot

// A sliver of a rise from rest: the terms of the closed form, which are of the order of the rail's current, cancel.
TEST(rms_of_a_short_rise_is_a_number) {
    for (const int valve : {kInletFl, kOutletFl, kFrontUsv, kFrontHsv}) {
        for (int k = 0; k < 400; k++) {
            SolenoidBank bank;
            bank.advance(1e-12 * std::pow(10.0, k / 100.0), only(valve, {.enable = true, .target_amps = 1.5}), true);
            const double rms = bank.take_rms_currents()[size_t(valve)];
            CHECK(std::isfinite(rms) && rms >= 0);
            CHECK(rms <= bank.amps(valve) * (1 + 1e-12));
        }
    }
}

// A rise, a hold and a decay, in one piece each and in steps of a microsecond.
TEST(whole_pieces_match_small_ones) {
    for (const int valve : {kInletFl, kOutletFl, kFrontUsv, kRearUsv, kFrontHsv}) {
        for (const bool configured : {true, false}) {
            SolenoidBank whole;
            SolenoidBank pieces;
            for (const auto& [target, seconds] :
                 {std::pair{1.0, 0.03}, std::pair{1.5, 0.02}, std::pair{0.5, 0.03}, std::pair{0.0, 0.004}}) {
                const Drives drives =
                    target == 0 ? Drives{}
                                : only(valve, {.enable = true, .target_amps = target, .configured = configured});
                whole.advance(seconds, drives, true);
                double sum = 0;
                double squares = 0;
                int pulled_in = 0;
                const int steps = int(std::lround(seconds * 1e6));
                for (int i = 0; i < steps; i++) {
                    const double before = pieces.amps(valve);
                    pieces.advance(1e-6, drives, true);
                    const double middle = (before + pieces.amps(valve)) / 2;
                    sum += middle;
                    squares += middle * middle;
                    pulled_in += pieces.pulled_in(valve) ? 1 : 0;
                }
                const SolenoidBank::StepMean means = whole.take_means();
                CHECK(near(means.amps[size_t(valve)], sum / steps, 2e-4));
                CHECK(near(means.pulled_in_fraction[size_t(valve)], double(pulled_in) / steps, 2e-3));
                CHECK(near(whole.take_rms_currents()[size_t(valve)], std::sqrt(squares / steps), 2e-4));
                CHECK(near(whole.amps(valve), pieces.amps(valve), 1e-6));
                CHECK_EQ(whole.pulled_in(valve), pieces.pulled_in(valve));
                CHECK_EQ(whole.phase(valve), pieces.phase(valve));
            }
        }
    }
}

// No time has passed: what there is now.
TEST(means_of_no_time) {
    SolenoidBank bank;
    bank.advance(0.1, only(kOutletFl, {.enable = true}), true);
    bank.take_means();
    bank.take_rms_currents();
    CHECK_EQ(bank.take_means().amps[kOutletFl], bank.amps(kOutletFl));
    CHECK_EQ(bank.take_means().pulled_in_fraction[kOutletFl], 1.0);
    CHECK_EQ(bank.take_rms_currents()[kOutletFl], bank.amps(kOutletFl));
}

TEST(snapshot_goes_on_like_the_original) {
    SolenoidBank original;
    Drives drives{};
    drives[0] = {.enable = true, .target_amps = 1.2};
    drives[5] = {.enable = true};
    drives[8] = {.enable = true, .target_amps = 1.8};
    original.set_series_ohms(8, 2);
    original.set_fault(3, CoilFault::Short);
    original.advance(0.0023, drives, true);
    SolenoidBank restored;
    reload(original, restored);

    drives[5].enable = false;
    original.advance(0.004, drives, true);
    restored.advance(0.004, drives, true);
    CHECK(original.currents() == restored.currents());
    CHECK(original.take_rms_currents() == restored.take_rms_currents());
    const SolenoidBank::StepMean means = original.take_means();
    const SolenoidBank::StepMean restored_means = restored.take_means();
    CHECK(means.amps == restored_means.amps);
    CHECK(means.pulled_in_fraction == restored_means.pulled_in_fraction);
}
