#include "mk60e5/board/driver_sense.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "common/snapshot_io.h"
#include "mk60e5/board/asic_registers.h"

namespace sim::mk60e5 {

namespace {

constexpr uint16_t kMuxSelectBit = 8;
constexpr uint16_t kMuxChannelMask = 7;

constexpr double kCycleSeconds = 143.82e-6;
constexpr uint32_t kUnsettledNode = 1;
constexpr uint32_t kUnsettledReference = 0;
constexpr uint32_t kUnhandedNode = 0;

// No output driven: 8 counts at 10 V, 10 at 13.5 and 16 V (taken as linear between, and held beyond), 0 while the
// relay's driver is shut. A node's bit 0 reads 0, the reference's 1.
constexpr double kRestLowVolts = 10.0;
constexpr double kRestHighVolts = 13.5;
constexpr double kRestLowCounts = 8;
constexpr double kRestHighCounts = 10;
constexpr uint32_t kRestShutCounts = 0;
constexpr uint32_t kRestReference = 1009;

// The reference against a regulated valve's node: least squares over 220 readings, within 22 counts but for one of 37.
constexpr double kDrivenReferenceAt0 = 1029.3;
constexpr double kDrivenReferencePerCount = 0.958;

// A USV detuned at 1000 mA swings between 472 and 544 counts with this period, where a tuned one holds within 4.
constexpr double kDetunedSwingAmps = counts_to_amps(9.5);
constexpr double kDetunedSwingSeconds = 0.0103;
constexpr double kCountsPerStep = 51.0;
constexpr double kMilliampsPerStep = 100.0;

// ---- the HSVs, front and rear
struct SuctionOutput {
    uint32_t channel;  // its latch bit
    int valve;
};
constexpr std::array<SuctionOutput, 2> kSuctionOutputs = {{{.channel = 0, .valve = 10}, {.channel = 5, .valve = 11}}};
constexpr size_t kFront = 0;

// The rise with the full rail at 13.5 V; it goes in proportion to the rail. Not measured beyond 5.5 ms.
struct RisePoint {
    double ms;
    double counts;
};
constexpr std::array<RisePoint, 9> kRise = {
    {{0.0, 0}, {0.2, 0}, {1.0, 250}, {2.0, 440}, {3.0, 680}, {4.0, 862}, {5.5, 932}, {8.0, 980}, {12.0, 1000}}};
constexpr double kRiseVolts = 13.5;
constexpr double kRiseStartMs = 0.2;  // the gap begins here

// From the level's first reaching on: level (1 + share e^(-t/tau)), measured at two levels, linear between them and
// held beyond.
struct Settling {
    double level_counts;
    double share;
    double tau_ms;
};
constexpr Settling kSettlingLow = {.level_counts = 212, .share = -0.25, .tau_ms = 1.2};
constexpr Settling kSettlingHigh = {.level_counts = 932, .share = 0.0805, .tau_ms = 5.8};

struct SuctionReference {
    double rise_per_count;  // rising: kRestReference less this for every count above the rest level
    double at_0;            // regulated: at_0 - per_count * node
    double per_count;
};
constexpr std::array<SuctionReference, 2> kSuctionReference = {{{0.909, 1034.0, 0.983}, {0.875, 1047.0, 0.983}}};

// After the release the node stays where that left it while the current dies away: driven in the release's own
// millisecond, at rest in the next.
constexpr double kReleaseSeconds = 0.0006;

// With the front HSV latched, the mux at 0 (no selection) reads these until the level is reached.
constexpr uint32_t kFrontUnselectedNode = 1;
constexpr uint32_t kFrontUnselectedReference = 0;

// The data frame of a write of the mux reads the node too. When the mux is rewritten with the selection that it holds,
// over and over, that reading is a share of the node, here by the milliseconds since the latch. Measured at one level
// (0x0E9) and taken for all; why is not known. A node read by its address is the whole node.
constexpr std::array<double, 16> kRewriteShare = {1.0,  0.58, 0.70, 0.63, 0.61, 0.64, 0.60, 0.50,
                                                  0.61, 0.72, 0.81, 0.88, 0.92, 0.91, 0.91, 0.905};
// Such a rewrite comes this soon after the write before ...
constexpr double kRewriteSeconds = 0.002;
// ... with the selection held for at least this: one that is written twice within microseconds counts as changed.
constexpr double kRewriteHeldSeconds = 0.0001;

uint32_t clamped(double counts) {
    return uint32_t(std::clamp(std::lround(counts), 0L, long(asic_reg::kDataMask)));
}

// At 13.5 V and with the relay closed, `ms` after the latch.
double rise_counts(double ms) {
    for (size_t i = 1; i < kRise.size(); i++) {
        if (ms <= kRise[i].ms) {
            const RisePoint& a = kRise[i - 1];
            const RisePoint& b = kRise[i];
            return a.counts + (b.counts - a.counts) * (ms - a.ms) / (b.ms - a.ms);
        }
    }
    return kRise.back().counts;
}

// When the rise, times `rail_share`, first reaches `level`. None: its end is lower.
std::optional<double> reaching_ms(double level, double rail_share) {
    double before = kRiseStartMs;
    double after = kRise.back().ms;
    if (rail_share * rise_counts(after) < level) {
        return std::nullopt;
    }

    constexpr int kBisections = 40;
    for (int i = 0; i < kBisections; i++) {
        const double middle = (before + after) / 2;
        (rail_share * rise_counts(middle) >= level ? after : before) = middle;
    }
    return after;
}

double settling_counts(double level, double ms) {
    const double x = std::clamp(
        (level - kSettlingLow.level_counts) / (kSettlingHigh.level_counts - kSettlingLow.level_counts), 0.0, 1.0);
    const double share = kSettlingLow.share + (kSettlingHigh.share - kSettlingLow.share) * x;
    const double tau_ms = kSettlingLow.tau_ms + (kSettlingHigh.tau_ms - kSettlingLow.tau_ms) * x;
    return level * (1 + share * std::exp(-ms / tau_ms));
}

}  // namespace

uint32_t regulated_counts(const Valves& valves, int valve, bool detuned, const common::Clock& clock) {
    double amps = valves.readback_amps(valve);
    const RegulatorPhase phase = valves.coils().phase(valve);
    const bool holding = phase == RegulatorPhase::Steady || phase == RegulatorPhase::Settle;
    if (detuned && holding && clock.hz() != 0) {
        amps += kDetunedSwingAmps * std::sin(2 * std::numbers::pi * clock.seconds() / kDetunedSwingSeconds);
    }
    return clamped(amps * kMilliampsPerAmp * kCountsPerStep / kMilliampsPerStep);
}

// An HSV's node since its latch.
struct DriverSense::SuctionCurve {
    std::optional<uint64_t> latched_at;  // none: never, or no time has passed
    std::optional<double> reached_ms;    // when it reaches its level; none: never
    double ms = 0;                       // since the latch, up to the release
    double counts = 0;
    bool regulated = false;  // it has reached the level
};

DriverSense::SuctionCurve DriverSense::suction_curve(const Inputs& in, size_t circuit) {
    const uint32_t channel = kSuctionOutputs[circuit].channel;
    const uint64_t latched_at = in.valves.latched_since(channel);
    const bool latched = ((in.valves.latch_pattern() >> channel) & 1) != 0;
    const uint64_t until = latched ? in.clock.now() : in.valves.last_latched(channel);
    if (latched_at == kNever || in.clock.hz() == 0 || until <= latched_at) {
        return {};
    }

    SuctionCurve curve;
    curve.latched_at = latched_at;
    curve.ms = double(until - latched_at) * 1000.0 / double(in.clock.hz());
    const double rail_share = in.valves.rail_volts() / kRiseVolts;
    const std::optional<uint8_t> level = in.suction_levels[circuit];
    const double level_counts = level.value_or(0) * 4.0;
    if (level) {
        curve.reached_ms = reaching_ms(level_counts, rail_share);
    }

    curve.regulated = curve.reached_ms && curve.ms >= *curve.reached_ms;
    curve.counts = curve.regulated ? settling_counts(level_counts, curve.ms - *curve.reached_ms)
                                   : rail_share * rise_counts(curve.ms);
    return curve;
}

DriverSense::Reading DriverSense::at_rest(const Inputs& in) {
    if (!in.valves.stage_enabled()) {
        return {.node = kRestShutCounts, .reference = kRestReference};
    }

    const double share = std::clamp((in.battery_volts - kRestLowVolts) / (kRestHighVolts - kRestLowVolts), 0.0, 1.0);
    const double counts = kRestLowCounts + (kRestHighCounts - kRestLowCounts) * share;
    return {.node = uint32_t(std::lround(counts / 2)) * 2, .reference = kRestReference};
}

bool DriverSense::rewritten_lately(const Inputs& in) const {
    return state_.mux_rewritten && state_.mux_written_at != kNever && in.clock.hz() != 0 &&
           double(in.clock.now() - state_.mux_written_at) < kRewriteSeconds * double(in.clock.hz());
}

DriverSense::Reading DriverSense::suction_reading(const Inputs& in, size_t circuit, bool after_rewrite,
                                                  bool* regulated) const {
    const SuctionCurve curve = suction_curve(in, circuit);
    const Reading rest = at_rest(in);
    if (curve.counts <= double(rest.node)) {
        return rest;
    }

    if (regulated != nullptr) {
        *regulated = curve.regulated;
    }
    const double share = after_rewrite && rewritten_lately(in)
                             ? kRewriteShare[std::min(size_t(curve.ms), kRewriteShare.size() - 1)]
                             : 1.0;
    const long node = std::max(std::lround(curve.counts * share), long(rest.node));
    const SuctionReference& law = kSuctionReference[circuit];
    const double reference = curve.regulated
                                 ? law.at_0 - law.per_count * double(node)
                                 : double(kRestReference) - law.rise_per_count * double(node - long(rest.node));
    return {.node = uint32_t(std::min(node, long(asic_reg::kDataMask))) & ~1u, .reference = clamped(reference) | 1};
}

// The node that the mux selects, and the reference against it.
DriverSense::Reading DriverSense::selected(const Inputs& in, bool after_rewrite) const {
    const Reading rest = at_rest(in);
    const uint32_t channel = in.mux & kMuxChannelMask;
    const bool select = (in.mux & kMuxSelectBit) != 0;

    for (size_t circuit = 0; circuit < kSuctionOutputs.size(); circuit++) {
        const SuctionOutput& output = kSuctionOutputs[circuit];
        if (channel != output.channel) {
            continue;
        }

        const bool driven =
            ((in.valves.latch_pattern() >> channel) & 1) != 0 ||
            (in.valves.latched_lately(channel, kReleaseSeconds) && in.valves.coil_amps(output.valve) > 0);
        if (!in.valves.stage_enabled() || !driven || (!select && circuit != kFront)) {
            return rest;
        }

        bool regulated = false;
        const Reading reading = suction_reading(in, circuit, after_rewrite, &regulated);
        return select || regulated ? reading : Reading{kFrontUnselectedNode, kFrontUnselectedReference};
    }

    if (select) {
        for (int valve = 0; valve < SolenoidBank::kCount; valve++) {
            if (!SolenoidBank::regulated(valve) || kValveWiring[size_t(valve)].latch_bit != 1u << channel) {
                continue;
            }

            const uint32_t counts = regulated_counts(in.valves, valve, ((in.detuned >> valve) & 1) != 0, in.clock);
            if (counts <= rest.node) {
                return rest;
            }
            const uint32_t node = counts & ~1u;
            return {.node = node,
                    .reference = clamped(kDrivenReferenceAt0 - kDrivenReferencePerCount * double(node)) | 1};
        }
    }
    return rest;
}

// The gap of the HSV that is selected and latched. The front one is selected by the mux at 0 as well.
std::optional<DriverSense::Gap> DriverSense::selected_gap(const Inputs& in) {
    const uint32_t channel = in.mux & kMuxChannelMask;
    const bool select = (in.mux & kMuxSelectBit) != 0;
    if (!in.valves.stage_enabled() || ((in.valves.latch_pattern() >> channel) & 1) == 0) {
        return std::nullopt;
    }

    for (size_t circuit = 0; circuit < kSuctionOutputs.size(); circuit++) {
        if (channel != kSuctionOutputs[circuit].channel || (!select && circuit != kFront)) {
            continue;
        }

        const SuctionCurve curve = suction_curve(in, circuit);
        if (!curve.latched_at) {
            return std::nullopt;
        }
        const auto at = [&](double ms) { return *curve.latched_at + uint64_t(ms / 1000.0 * double(in.clock.hz())); };
        return Gap{.from = at(kRiseStartMs), .until = curve.reached_ms ? at(*curve.reached_ms) : kNever};
    }
    return std::nullopt;
}

bool DriverSense::cycle_ended(const Inputs& in, uint64_t from, uint64_t to) {
    const double cycle = kCycleSeconds * double(in.clock.hz());
    const auto cycles = [&](uint64_t t) {
        return std::floor(double(t > in.powered_at ? t - in.powered_at : 0) / cycle);
    };
    return to > from && cycles(to) > cycles(from);
}

bool DriverSense::settled(const Inputs& in) const {
    const uint64_t from = state_.conversion_from;
    if (from == kNever || in.clock.hz() == 0) {
        return true;
    }

    const uint64_t now = in.clock.now();
    const std::optional<Gap> gap = state_.conversion_by_write ? std::nullopt : selected_gap(in);
    if (!gap) {
        return cycle_ended(in, from, now);
    }
    return cycle_ended(in, from, std::min(now, gap->from)) ||
           (now > gap->until && cycle_ended(in, std::max(from, gap->until), now));
}

// A conversion that is done in the gap is the one from before the rise.
bool DriverSense::from_before_the_gap(const Inputs& in) const {
    if (state_.conversion_by_write) {
        return false;
    }
    const std::optional<Gap> gap = selected_gap(in);
    return gap && in.clock.now() >= gap->from && in.clock.now() < gap->until;
}

void DriverSense::mux_written(const Inputs& in, bool changed) {
    const uint64_t now = in.clock.now();
    const double hz = double(in.clock.hz());
    if (state_.mux_written_at == kNever || changed) {
        state_.mux_selected_at = now;
    }
    state_.mux_rewritten = in.clock.hz() != 0 && double(now - state_.mux_selected_at) >= kRewriteHeldSeconds * hz &&
                           double(now - state_.mux_written_at) < kRewriteSeconds * hz;
    state_.mux_written_at = now;
    state_.conversion_from = now;
    state_.conversion_by_write = true;
}

uint32_t DriverSense::reference(const Inputs& in, bool is_read) {
    if (!settled(in)) {
        if (is_read) {
            state_.handed_node = kNone;
        }
        return kUnsettledReference;
    }

    const bool before = from_before_the_gap(in);
    const Reading reading = before ? at_rest(in) : selected(in, false);
    if (is_read) {
        state_.handed_node = int32_t(reading.node);
        state_.handed_rewrite_node = before ? state_.handed_node : int32_t(selected(in, true).node);
        state_.conversion_from = in.clock.now();
        state_.conversion_by_write = false;
    }
    return reading.reference;
}

uint32_t DriverSense::node(const Inputs& in, bool is_read) {
    if (state_.handed_node == kNone) {
        return state_.conversion_by_write && !settled(in) ? kUnsettledNode : kUnhandedNode;
    }

    const int32_t handed = is_read ? state_.handed_node : state_.handed_rewrite_node;
    state_.handed_node = kNone;
    return uint32_t(handed);
}

void DriverSense::save(std::vector<uint8_t>& out) const {
    common::put_value(out, state_);
}

void DriverSense::load(const uint8_t*& in) {
    common::get_value(in, state_);
}

}  // namespace sim::mk60e5
