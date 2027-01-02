// Fault points: the places in a composition where a fault can be attached, and the faults that attach there.
//
// A fault is plain data: {path, effect, activation}. The path names a point ("soc.pll.lock", "board.asic.status"), the
// effect says what goes wrong there (stuck at a level, offset, scaled, noisy, bits flipped, open, dropped, or a named
// condition only that part knows, such as a coil's "short"), and the activation says when (a time window, once at a
// time, at an instruction, with a seeded chance). A scenario names a point by its path, which is looked up in the
// composition's FaultList.
//
// A point is a plain member of the part it faults. Its constructor adds it to the list under the part's path, so a new
// fault is declared where the part is written and needs nothing else to be available to every run:
//
//     FaultPoint<BitForce> status_{site, "status", "bits of the status word stuck or inverted", "stuck, flip",
//                                  BitForce{}, [this](int, const BitForce& f) { force_status_bits(f); }};
//
// Three kinds of point:
//   FaultPoint<State>  A continuous condition. Each active fault folds its effect into the part's healthy State, at
//                      the tick, when the point hands the State to its sink, or at the use: apply(value, now) for a
//                      value passing through a connection.
//   FaultAction        Something that happens: a reset pulse, a memory cell flipped.
//   FaultConfig        A condition the part models by itself over time (the K-line's anchored windows, the CAN bus's
//                      error modes): it gets all its faults once, after loading.
//
// A point with no fault attached costs one empty-vector test where it is used; the list is walked only at the
// scenario's millisecond tick. Time is the simulation's seconds, passed in by the caller. How often a fault fired and
// how many draws of chance it used are in the snapshot (FaultList::save, load).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/random.h"

namespace sim::common {

// ---------------------------------------------------------------------------------------------- what a fault does

// The generic effects. Named is an effect only the point it is attached to understands (Effect::name).
enum class EffectKind : uint8_t {
    Stuck,   // the value (or the masked bits) is held at a level
    Offset,  // a zero shift: value + offset
    Scale,   // a gain error: value * scale
    Affine,  // both, in one expression: value * scale + offset
    Noise,   // white noise of rms `rms`, deterministic from the time and the point
    Flip,    // masked bits inverted (corrupt bits)
    Drop,    // the item is lost (a frame)
    Open,    // the connection is cut: the receiver reads the level `value` it floats to
    Named,   // the point's own effect, by name
};

inline const char* effect_name(EffectKind kind) {
    switch (kind) {
        case EffectKind::Stuck: return "stuck";
        case EffectKind::Offset: return "offset";
        case EffectKind::Scale: return "scale";
        case EffectKind::Affine: return "affine";
        case EffectKind::Noise: return "noise";
        case EffectKind::Flip: return "flip";
        case EffectKind::Drop: return "drop";
        case EffectKind::Open: return "open";
        case EffectKind::Named:
            break;
    }

    return "named";
}

// The kind for an effect name; a name that is not a generic effect is a Named one.
inline EffectKind effect_kind_of(const std::string& name) {
    for (EffectKind kind : {EffectKind::Stuck, EffectKind::Offset, EffectKind::Scale, EffectKind::Affine,
                            EffectKind::Noise, EffectKind::Flip, EffectKind::Drop, EffectKind::Open}) {
        if (name == effect_name(kind)) {
            return kind;
        }
    }

    return EffectKind::Named;
}

// A point's own effect (EffectKind::Named): the name the scenario format gives it and the code the point's model
// switches on (an enum class of the part's, as uint8_t). A point with such effects gives a table of them
// (FaultPointBase::name_effects); the name is looked up once, when a fault is attached, and the model reads the code
// (named_effect<E>(effect)), never the name.
struct NamedEffect {
    std::string_view name;
    uint8_t code;
};

template <class E>
constexpr NamedEffect named(std::string_view name, E code) {
    return {name, uint8_t(code)};
}

// The name of a code in a point's table ("" when the table has no such code).
inline std::string_view name_of(std::span<const NamedEffect> table, uint8_t code) {
    for (const NamedEffect& effect : table) {
        if (effect.code == code) {
            return effect.name;
        }
    }

    return {};
}

// An effect that names no mask concerns every bit.
inline constexpr uint32_t kAllBits = 0xFFFFFFFFu;

struct Effect {
    EffectKind kind = EffectKind::Named;
    std::string name;          // Named: which effect ("short", "xor", "nolock", ...); otherwise the generic name
    std::string detail;        // a second word some effects take (a CAN error kind, the K-line's anchor party)
    int select = -1;           // the item of the point it applies to (a register, a CAN id); -1: the point as a whole
    uint32_t mask = kAllBits;  // Stuck, Flip on bits: the bits concerned
    uint32_t bits = 0;         // Stuck on bits: their level; a memory upset's value
    double value = 0;          // Stuck, Open on an analog value: the level
    double scale = 1;          // Scale, Affine
    double offset = 0;         // Offset, Affine
    double rms = 0;            // Noise
    double ramp = 0;           // Offset, Scale, Affine: seconds over which the effect grows from none to full
    std::array<uint8_t, 8> data{};       // bytes some effects carry (CAN payload bits)
    std::map<std::string, double> args;  // numbers only one part understands (addr, size, delay_us, ...)
    uint8_t code = 0;                    // Named: the point's own effect, from its table (set when attached)

    template <class E>
    E named_effect() const {
        return E(code);
    }

    double arg(const char* key, double fallback) const {
        const auto found = args.find(key);
        return found == args.end() ? fallback : found->second;
    }
};

// ---------------------------------------------------------------------------------------------- when it applies

// Window    active from `from` (inclusive) to `until` (exclusive)
// Once      fires once, at the first tick at or after `from` (an event; `until` is not used)
// Trigger   fires each time the CPU is about to execute the instruction `pc` between `from` and `until`, at most
//           `count` times (an event; the instance resolves `pc` or `fn` and calls FaultAction::trigger)
// `probability` below 1 makes a window active on only that fraction of the evaluations, drawn from the simulator's
// keyed generator (common::Random) with `seed` and the number of draws so far, so a run is reproducible.
struct Activation {
    enum class Kind : uint8_t { Window, Once, Trigger };
    Kind kind = Kind::Window;
    double from = 0;
    double until = 1e18;
    int count = 1;
    double probability = 1;
    uint64_t seed = 0;
    uint32_t pc = 0;  // Trigger: the instruction
    std::string fn;   // Trigger: or a function by name
};

struct FaultRecord {
    std::string path;
    Effect effect;
    Activation activation;
};

// A fault's own noise key: its `seed` and its place among the point's faults, so two noise faults on one point draw
// apart (rms adding as sqrt(2), not 2) and another seed draws another noise. The first fault with seed 0 keys 0, the
// draw of a point's single fault.
inline uint64_t noise_key_of(uint64_t seed, size_t place) {
    return seed ^ uint64_t(place) * 0xD6E8FEB86659FD93ull;
}

// A fault attached to a point, with its state: how often it fired and how many chance draws it used.
struct ArmedFault {
    FaultRecord record;
    uint32_t fired = 0;
    uint64_t draws = 0;
    uint64_t noise_key = 0;  // its own noise (noise_key_of)

    // inside the time window (and, with a probability, the chance came up)
    bool window_active(double now) {
        const Activation& when = record.activation;
        if (now < when.from || now >= when.until) {
            return false;
        }

        if (when.probability >= 1) {
            return true;
        }

        return Random(when.seed ^ draws++).uniform() < when.probability;
    }
};

// ---------------------------------------------------------------------------------------------- the list

// Whether `name` is one of the comma separated names in `list` ("xor, set, hold").
inline bool lists_effect(const std::string& list, const std::string& name) {
    size_t at = 0;
    while (at <= list.size()) {
        size_t end = list.find(',', at);
        if (end == std::string::npos) {
            end = list.size();
        }

        size_t first = at;
        while (first < end && list[first] == ' ') {
            first++;
        }

        if (list.compare(first, end - first, name) == 0) {
            return true;
        }

        at = end + 1;
    }

    return false;
}

enum class FaultPhase : uint8_t {
    Inputs,  // with the analog inputs of the millisecond tick, before the supply and the stimulus
    Upsets,  // after them in the same tick: memory upsets
    Resets,  // after the supply inputs: resets from outside
};

class FaultPointBase;

// The composition's points. Owned by the Ecu; this is the only registry in the simulator.
class FaultList {
   public:
    FaultList() = default;
    FaultList(const FaultList&) = delete;
    FaultList& operator=(const FaultList&) = delete;

    void add(FaultPointBase& point);
    const std::vector<FaultPointBase*>& points() const {
        return points_;
    }

    FaultPointBase* find(const std::string& path) const;
    // Attaches a fault to the point its path names; throws std::runtime_error naming an unknown path or an effect or
    // activation the point cannot take.
    void attach(FaultRecord record);
    // After the last attach: hands the faults to the points that model them by themselves.
    void commit();
    // The millisecond tick: the points of `phase` that have faults.
    void tick(double now, FaultPhase phase);
    size_t armed() const {
        return armed_;
    }

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& p);

   private:
    std::vector<FaultPointBase*> points_;
    size_t armed_ = 0;  // faults attached to all points
};

// Where a part registers its points: the list and the part's path. A default site registers nothing (a part built
// by hand in a test).
struct FaultSite {
    FaultList* list = nullptr;
    std::string prefix;

    FaultSite sub(const std::string& name) const {
        return FaultSite{list, prefix.empty() ? name : prefix + "." + name};
    }

    std::string path_of(const std::string& name) const {
        return prefix.empty() ? name : prefix + "." + name;
    }
};

class FaultPointBase {
   public:
    FaultPointBase(const FaultSite& site, const std::string& name, std::string doc, std::string effects,
                   FaultPhase phase)
        : path_(site.path_of(name)), doc_(std::move(doc)), effects_(std::move(effects)), phase_(phase) {
        if (site.list != nullptr) {
            site.list->add(*this);
        }
    }

    // the list holds the address
    FaultPointBase(const FaultPointBase&) = delete;
    FaultPointBase& operator=(const FaultPointBase&) = delete;
    virtual ~FaultPointBase() = default;

    const std::string& path() const {
        return path_;
    }

    // one line: what the point is and what a fault there means
    const std::string& doc() const {
        return doc_;
    }

    // the effect names the point takes
    const std::string& effects() const {
        return effects_;
    }

    FaultPhase phase() const {
        return phase_;
    }

    virtual const char* type() const = 0;

    size_t attached() const {
        return faults_.size();
    }

    const ArmedFault& fault(size_t index) const {
        return faults_.at(index);
    }

    // The point's own effects (the Named ones its description lists). Throws std::logic_error when the table and the
    // description disagree: each name the description lists is a generic effect or in the table, and each table entry
    // is in the description.
    void name_effects(std::span<const NamedEffect> table) {
        for (const NamedEffect& effect : table) {
            if (!lists_effect(effects_, std::string(effect.name))) {
                throw std::logic_error(path_ + ": effect \"" + std::string(effect.name) +
                                       "\" is not in its description");
            }
        }

        named_ = table;
        size_t at = 0;

        while (at < effects_.size()) {
            size_t end = effects_.find(',', at);
            end = end == std::string::npos ? effects_.size() : end;
            const size_t first = effects_.find_first_not_of(' ', at);
            const std::string name = effects_.substr(first, end - first);

            if (effect_kind_of(name) == EffectKind::Named && !named_code(name)) {
                throw std::logic_error(path_ + ": effect \"" + name + "\" has no code in its table");
            }

            at = end + 1;
        }
    }

    std::span<const NamedEffect> named_effects() const {
        return named_;
    }

    // Throws std::runtime_error when the point cannot take the fault.
    void attach(FaultRecord record) {
        resolve_named(record.effect);
        check(record);
        const uint64_t key = noise_key_of(record.activation.seed, faults_.size());
        faults_.push_back(ArmedFault{std::move(record), 0, 0, key});
    }

    virtual void commit() {
    }

    virtual void tick(double now) = 0;

    void save(std::vector<uint8_t>& out) const {
        for (const ArmedFault& armed : faults_) {
            put(out, &armed.fired, sizeof armed.fired);
            put(out, &armed.draws, sizeof armed.draws);
        }
    }

    void load(const uint8_t*& p) {
        for (ArmedFault& armed : faults_) {
            get(p, &armed.fired, sizeof armed.fired);
            get(p, &armed.draws, sizeof armed.draws);
        }
    }

   protected:
    [[noreturn]] void refuse(const std::string& why) const {
        throw std::runtime_error(path_ + ": " + why);
    }

    std::optional<uint8_t> named_code(const std::string& name) const {
        for (const NamedEffect& effect : named_) {
            if (effect.name == name) {
                return effect.code;
            }
        }

        return std::nullopt;
    }

    // A Named effect gets its code from the point's table (a point without a table keeps its effects by name).
    void resolve_named(Effect& effect) const {
        if (effect.kind != EffectKind::Named || named_.empty()) {
            return;
        }

        const std::optional<uint8_t> code = named_code(effect.name);
        if (!code) {
            refuse("effect \"" + effect.name + "\" does not apply here (takes: " + effects_ + ")");
        }

        effect.code = *code;
    }

    // the point's own checks of a fault about to be attached
    virtual void check(const FaultRecord& record) const = 0;

    std::vector<ArmedFault> faults_;

   private:
    static void put(std::vector<uint8_t>& out, const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        out.insert(out.end(), bytes, bytes + size);
    }

    static void get(const uint8_t*& p, void* data, size_t size) {
        std::copy(p, p + size, static_cast<uint8_t*>(data));
        p += size;
    }

    std::string path_;
    std::string doc_;
    std::string effects_;
    std::span<const NamedEffect> named_;
    FaultPhase phase_;
};

inline void FaultList::add(FaultPointBase& point) {
    if (find(point.path()) != nullptr) {
        throw std::logic_error("fault point declared twice: " + point.path());
    }

    points_.push_back(&point);
}

inline FaultPointBase* FaultList::find(const std::string& path) const {
    for (FaultPointBase* point : points_) {
        if (point->path() == path) {
            return point;
        }
    }

    return nullptr;
}

inline void FaultList::attach(FaultRecord record) {
    FaultPointBase* point = find(record.path);
    if (point == nullptr) {
        throw std::runtime_error("unknown fault point \"" + record.path + "\"");
    }

    point->attach(std::move(record));
    armed_++;
}

inline void FaultList::commit() {
    for (FaultPointBase* point : points_) {
        if (point->attached() > 0) {
            point->commit();
        }
    }
}

inline void FaultList::tick(double now, FaultPhase phase) {
    if (armed_ == 0) {
        return;
    }

    for (FaultPointBase* point : points_) {
        if (point->attached() > 0 && point->phase() == phase) {
            point->tick(now);
        }
    }
}

inline void FaultList::save(std::vector<uint8_t>& out) const {
    for (const FaultPointBase* point : points_) {
        point->save(out);
    }
}

inline void FaultList::load(const uint8_t*& p) {
    for (FaultPointBase* point : points_) {
        point->load(p);
    }
}

// ---------------------------------------------------------------------------------------------- generic states

// What an effect needs to know about where it is applied.
struct FaultContext {
    double now = 0;          // seconds
    uint32_t stream = 0;     // the item of the point (a sensor's number): separate noise per item
    double since = 0;        // seconds since the fault's window opened (a ramped effect grows over its `ramp`)
    uint64_t noise_key = 0;  // the fault's own (ArmedFault::noise_key): separate noise per fault
};

// How much of a ramped effect applies: linear from none at the window's start to all of it after `ramp` seconds.
inline double ramp_share(const Effect& effect, const FaultContext& where) {
    if (effect.ramp <= 0 || where.since >= effect.ramp) {
        return 1;
    }

    return where.since <= 0 ? 0 : where.since / effect.ramp;
}

// The noise a Noise effect adds: uniform with the rms, a hash of the millisecond the time is in, the stream and the
// fault's key (deterministic, no state): one draw a millisecond, whatever the rate it is asked at. (A time on a
// millisecond as a double may lie a rounding below it: within a nanosecond of the next millisecond is that
// millisecond.)
inline double uniform_noise(double rms, double now, uint32_t stream, uint64_t noise_key = 0) {
    constexpr double kGridToleranceMs = 1e-6;
    const uint64_t millisecond = uint64_t(std::floor(now * 1000 + kGridToleranceMs));
    uint64_t h = millisecond * 0x9E3779B97F4A7C15ull ^ uint64_t(stream) * 0xC2B2AE3D27D4EB4Full ^
                 noise_key * 0x94D049BB133111EBull;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    return rms * std::sqrt(3.0) * (double(h >> 11) / double(1ull << 53) * 2 - 1);
}

// An analog value: a stuck level, an offset, a gain error, noise, a cut connection floating to `value`.
inline bool apply_effect(double& level, const Effect& effect, const FaultContext& where) {
    switch (effect.kind) {
        case EffectKind::Stuck:
        case EffectKind::Open:
            level = effect.value;
            return true;
        case EffectKind::Offset:
            level += effect.offset * ramp_share(effect, where);
            return true;
        case EffectKind::Scale:
            level *= 1 + (effect.scale - 1) * ramp_share(effect, where);
            return true;
        case EffectKind::Affine:
            level = level * (1 + (effect.scale - 1) * ramp_share(effect, where)) +
                    effect.offset * ramp_share(effect, where);
            return true;
        case EffectKind::Noise:
            level += uniform_noise(effect.rms, where.now, where.stream, where.noise_key);
            return true;
        case EffectKind::Flip:
        case EffectKind::Drop:
        case EffectKind::Named:
            return false;
    }
    return false;
}

// A digital level: stuck, inverted, or a cut connection floating to `value` (0: low).
inline bool apply_effect(bool& level, const Effect& effect, const FaultContext&) {
    switch (effect.kind) {
        case EffectKind::Stuck:
        case EffectKind::Open:
            level = effect.value != 0;
            return true;
        case EffectKind::Flip:
            level = !level;
            return true;
        case EffectKind::Offset:
        case EffectKind::Scale:
        case EffectKind::Affine:
        case EffectKind::Noise:
        case EffectKind::Drop:
        case EffectKind::Named:
            return false;
    }
    return false;
}

// Bits of a word held at a level and nothing else (a pin shorted to ground or to the supply, a status output stuck).
struct StuckBits {
    uint32_t mask = 0;
    uint32_t value = 0;

    uint32_t apply(uint32_t word) const {
        return (word & ~mask) | (value & mask);
    }

    bool operator==(const StuckBits&) const = default;
};

inline bool apply_effect(StuckBits& held, const Effect& effect, const FaultContext&) {
    if (effect.kind != EffectKind::Stuck) {
        return false;
    }

    held.mask |= effect.mask;
    held.value = (held.value & ~effect.mask) | (effect.bits & effect.mask);
    return true;
}

// Bits of a word inverted and nothing else (corrupt bits on the way).
struct FlipBits {
    uint32_t flip = 0;

    bool operator==(const FlipBits&) const = default;
};

inline bool apply_effect(FlipBits& corrupt, const Effect& effect, const FaultContext&) {
    if (effect.kind != EffectKind::Flip) {
        return false;
    }

    corrupt.flip |= effect.mask;
    return true;
}

// Bits of a word forced or inverted: the bits in stuck_mask read stuck_value, those in flip read inverted. Later
// faults override earlier ones on the bits they share.
struct BitForce {
    uint32_t stuck_mask = 0;
    uint32_t stuck_value = 0;
    uint32_t flip = 0;

    uint32_t apply(uint32_t word) const {
        return ((word ^ flip) & ~stuck_mask) | (stuck_value & stuck_mask);
    }

    bool operator==(const BitForce&) const = default;
};

inline bool apply_effect(BitForce& forced, const Effect& effect, const FaultContext&) {
    switch (effect.kind) {
        case EffectKind::Stuck:
            forced.stuck_mask |= effect.mask;
            forced.stuck_value = (forced.stuck_value & ~effect.mask) | (effect.bits & effect.mask);
            return true;
        case EffectKind::Flip:
            forced.flip |= effect.mask;
            return true;
        case EffectKind::Offset:
        case EffectKind::Scale:
        case EffectKind::Affine:
        case EffectKind::Noise:
        case EffectKind::Drop:
        case EffectKind::Open:
        case EffectKind::Named:
            return false;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------- the points

// A continuous condition. `State` is what the part's healthy condition and the folded faults are expressed in; the
// overload apply_effect(State&, const Effect&, const FaultContext&) says what each effect does to it and returns false
// for an effect that means nothing there.
template <class State>
class FaultPoint : public FaultPointBase {
   public:
    // The part takes the folded State at the tick: select is the item the faults named (-1 for the point as a whole).
    using Sink = std::function<void(int select, const State& state)>;

    FaultPoint(const FaultSite& site, const std::string& name, std::string doc, std::string effects,
               State healthy = State{}, Sink sink = {}, uint32_t stream = 0)
        : FaultPointBase(site, name, std::move(doc), std::move(effects), FaultPhase::Inputs),
          healthy_(std::move(healthy)),
          sink_(std::move(sink)),
          stream_(stream) {
    }

    // Called at the start of every tick that has faults, before the sink (a part that keeps a table of forced items
    // clears it here).
    std::function<void()> begin;
    // false: the sink hears only the items that have an active fault now (a table, not a switch)
    bool report_idle = true;

    // At the use: `value` as it passes through the connection at `now`, with the active faults applied in the order
    // they were attached. A fault with a `select` applies only to that item; one without applies to every item.
    State apply(State value, double now, int select = -1) {
        for (ArmedFault& armed : faults_) {
            const Effect& effect = armed.record.effect;
            if ((effect.select < 0 || select < 0 || effect.select == select) && armed.window_active(now)) {
                apply_effect(value, effect,
                             FaultContext{now, stream_, now - armed.record.activation.from, armed.noise_key});
            }
        }

        return value;
    }

    // The active faults at `now` as one map of an analog value (State double): every effect on a level is affine in it
    // (stuck, open, offset, scale, affine, noise), so `value` -> gain * value + offset. Each fault's window is asked
    // once, as apply() asks it, so a fault active on a fraction of the evaluations draws once.
    std::pair<double, double> affine_at(double now, int select = -1)
        requires std::is_same_v<State, double>
    {
        double at_zero = 0;
        double at_one = 1;
        for (ArmedFault& armed : faults_) {
            const Effect& effect = armed.record.effect;
            if ((effect.select < 0 || select < 0 || effect.select == select) && armed.window_active(now)) {
                const FaultContext where{now, stream_, now - armed.record.activation.from, armed.noise_key};
                apply_effect(at_zero, effect, where);
                apply_effect(at_one, effect, where);
            }
        }

        return {at_one - at_zero, at_zero};
    }

    const char* type() const override {
        return "state";
    }

    // At the tick: fold the active faults per item and hand each State to the sink.
    void tick(double now) override {
        if (!sink_) {
            return;
        }

        if (begin) {
            begin();
        }

        std::vector<int> items;

        for (const ArmedFault& armed : faults_) {
            if (std::find(items.begin(), items.end(), armed.record.effect.select) == items.end()) {
                items.push_back(armed.record.effect.select);
            }
        }

        for (int item : items) {
            State state = healthy_;
            bool active = false;

            for (ArmedFault& armed : faults_) {
                if (armed.record.effect.select == item && armed.window_active(now)) {
                    apply_effect(state, armed.record.effect,
                                 FaultContext{now, stream_, now - armed.record.activation.from, armed.noise_key});
                    active = true;
                }
            }

            if (active || report_idle) {
                sink_(item, state);
            }
        }
    }

   protected:
    void check(const FaultRecord& record) const override {
        if (record.activation.kind != Activation::Kind::Window) {
            refuse("a continuous condition takes a time window, not a one-shot or a trigger");
        }

        State probe = healthy_;
        if (!apply_effect(probe, record.effect, FaultContext{})) {
            refuse("effect \"" +
                   (record.effect.name.empty() ? std::string(effect_name(record.effect.kind)) : record.effect.name) +
                   "\" does not apply here (takes: " + effects() + ")");
        }
    }

   private:
    State healthy_;
    Sink sink_;
    uint32_t stream_;
};

// Something that happens at a time or at an instruction. `fire` is the part's reaction to the effect.
class FaultAction : public FaultPointBase {
   public:
    using Fire = std::function<void(const Effect& effect, double now)>;
    // `effects`: the names of the Named effects the point takes, comma separated
    FaultAction(const FaultSite& site, const std::string& name, std::string doc, std::string effects, FaultPhase phase,
                Fire fire)
        : FaultPointBase(site, name, std::move(doc), std::move(effects), phase), fire_(std::move(fire)) {
    }

    const char* type() const override {
        return "event";
    }

    // At the tick: a window fires every tick it is active, a one-shot once.
    void tick(double now) override {
        for (ArmedFault& armed : faults_) {
            const Activation& when = armed.record.activation;
            if (when.kind == Activation::Kind::Window && armed.window_active(now)) {
                fire_(armed.record.effect, now);
            } else if (when.kind == Activation::Kind::Once && armed.fired == 0 && now >= when.from) {
                armed.fired = 1;
                fire_(armed.record.effect, now);
            }
        }
    }

    // The CPU is about to execute the instruction fault `index` waits at: fires it if its window is open and its count
    // is not used up.
    void trigger(size_t index, double now) {
        if (index >= faults_.size()) {
            return;
        }

        ArmedFault& armed = faults_[index];
        const Activation& when = armed.record.activation;
        if (when.kind != Activation::Kind::Trigger || now < when.from || now >= when.until ||
            int(armed.fired) >= when.count) {
            return;
        }

        armed.fired++;
        fire_(armed.record.effect, now);
    }

   protected:
    void check(const FaultRecord& record) const override {
        if (record.effect.kind != EffectKind::Named) {
            refuse(std::string("effect \"") + effect_name(record.effect.kind) +
                   "\" does not apply here (takes: " + effects() + ")");
        }

        if (!lists_effect(effects(), record.effect.name)) {
            refuse("effect \"" + record.effect.name + "\" does not apply here (takes: " + effects() + ")");
        }
    }

   private:
    Fire fire_;
};

// A condition the part models over time by itself. Each of its faults is handed over once, in the order they
// were attached: after the loader has attached them all, and after each one injected during a run.
class FaultConfig : public FaultPointBase {
   public:
    // All the point's faults so far, and how many of them an earlier commit handed over already.
    using Configure = std::function<void(const std::vector<FaultRecord>& faults, size_t known)>;
    // Throws std::runtime_error for a fault this point cannot take; called when the fault is attached.
    using Validate = std::function<void(const FaultRecord& fault)>;

    FaultConfig(const FaultSite& site, const std::string& name, std::string doc, std::string effects,
                Configure configure, Validate validate = nullptr)
        : FaultPointBase(site, name, std::move(doc), std::move(effects), FaultPhase::Inputs),
          configure_(std::move(configure)),
          validate_(std::move(validate)) {
    }

    const char* type() const override {
        return "config";
    }

    void commit() override {
        if (known_ == faults_.size()) {
            return;
        }

        std::vector<FaultRecord> records;

        for (const ArmedFault& armed : faults_) {
            records.push_back(armed.record);
        }

        configure_(records, std::exchange(known_, faults_.size()));
    }

    void tick(double) override {
    }

   protected:
    void check(const FaultRecord& record) const override {
        if (validate_) {
            validate_(record);
        }
    }

   private:
    Configure configure_;
    size_t known_ = 0;
    Validate validate_;
};

}  // namespace sim::common
