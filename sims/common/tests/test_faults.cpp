// Fault points: the effects, the activations, the list, and what each kind of point does with its faults.
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/faults.h"
#include "common/net.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::common;

namespace {

Effect generic(EffectKind kind) {
    Effect effect;
    effect.kind = kind;
    effect.name = effect_name(kind);
    return effect;
}

FaultRecord window_fault(const std::string& path, Effect effect, double from, double until) {
    FaultRecord fault;
    fault.path = path;
    fault.effect = std::move(effect);
    fault.activation.from = from;
    fault.activation.until = until;
    return fault;
}

}  // namespace

TEST(effects_on_an_analog_value) {
    FaultPoint<double> point(FaultSite{}, "sensor", "a test sensor", "stuck, offset, scale, affine, noise");
    Effect offset = generic(EffectKind::Offset);
    offset.offset = 0.5;
    Effect scale = generic(EffectKind::Scale);
    scale.scale = 2;
    Effect stuck = generic(EffectKind::Stuck);
    stuck.value = 7;
    point.attach(window_fault("sensor", offset, 1, 2));
    point.attach(window_fault("sensor", scale, 1, 2));
    CHECK_EQ(point.apply(10.0, 0.5), 10.0);  // before the window
    CHECK_EQ(point.apply(10.0, 1.5), 21.0);  // offset, then gain, in the order attached
    CHECK_EQ(point.apply(10.0, 2.0), 10.0);  // the window ends at until
    point.attach(window_fault("sensor", stuck, 1.2, 1.4));
    CHECK_EQ(point.apply(10.0, 1.3), 7.0);  // attached last, so applied last: the level it holds
    Effect noise = generic(EffectKind::Noise);
    noise.rms = 0.25;
    FaultPoint<double> noisy(FaultSite{}, "noisy", "a noisy test sensor", "noise", 0.0, {}, 3);
    noisy.attach(window_fault("noisy", noise, 0, 10));
    const double a = noisy.apply(1.0, 0.123);
    CHECK_EQ(a, noisy.apply(1.0, 0.123));  // deterministic
    CHECK(a != 1.0);
    CHECK(std::abs(a - 1.0) <= 0.25 * std::sqrt(3.0));
}

// Two noise faults on one point draw apart, so their rms adds as sqrt(2), and the
// fault's seed keys its noise; a point's single unseeded fault keeps the draw it had.
TEST(noise_draws_per_fault_and_seed) {
    Effect noise = generic(EffectKind::Noise);
    noise.rms = 0.25;
    FaultPoint<double> twice(FaultSite{}, "twice", "a sensor with two noise faults", "noise", 0.0, {}, 3);
    twice.attach(window_fault("twice", noise, 0, 100));
    twice.attach(window_fault("twice", noise, 0, 100));
    double sum_sq = 0;
    constexpr int kMillis = 40000;

    for (int k = 0; k < kMillis; k++) {
        const double e = twice.apply(0.0, (k + 0.5) / 1000);
        sum_sq += e * e;
    }

    CHECK(std::abs(std::sqrt(sum_sq / kMillis) - 0.25 * std::sqrt(2.0)) < 0.01);
    FaultPoint<double> plain(FaultSite{}, "plain", "a sensor with one noise fault", "noise", 0.0, {}, 3);
    plain.attach(window_fault("plain", noise, 0, 100));
    CHECK_EQ(plain.apply(1.0, 0.123), 1.0 + uniform_noise(0.25, 0.123, 3));
    FaultRecord seeded = window_fault("seeded", noise, 0, 100);
    seeded.activation.seed = 7;
    FaultPoint<double> other(FaultSite{}, "seeded", "a sensor with a seeded noise fault", "noise", 0.0, {}, 3);
    other.attach(seeded);
    CHECK(other.apply(1.0, 0.123) != plain.apply(1.0, 0.123));
}

TEST(effects_ramp_in_from_the_window_start) {
    FaultPoint<double> point(FaultSite{}, "sensor", "a test sensor", "offset, scale");
    Effect scale = generic(EffectKind::Scale);
    scale.scale = 3;
    scale.ramp = 2;
    point.attach(window_fault("sensor", scale, 1, 10));
    CHECK_EQ(point.apply(10.0, 0.5), 10.0);  // before the window
    CHECK_EQ(point.apply(10.0, 1.0), 10.0);  // none of it at the start
    CHECK_EQ(point.apply(10.0, 2.0), 20.0);  // half way: a gain of 2
    CHECK_EQ(point.apply(10.0, 3.0), 30.0);  // all of it after the ramp
    CHECK_EQ(point.apply(10.0, 5.0), 30.0);
    Effect offset = generic(EffectKind::Offset);
    offset.offset = 4;
    offset.ramp = 4;
    FaultPoint<double> shifted(FaultSite{}, "shifted", "a shifted test sensor", "offset");
    shifted.attach(window_fault("shifted", offset, 0, 10));
    CHECK_EQ(shifted.apply(1.0, 1.0), 2.0);
    CHECK_EQ(shifted.apply(1.0, 6.0), 5.0);
}

TEST(effects_on_bits_and_levels) {
    FaultPoint<BitForce> bits(FaultSite{}, "status", "a test status word", "stuck, flip");
    Effect stuck = generic(EffectKind::Stuck);
    stuck.mask = 0x0F;
    stuck.bits = 0x05;
    Effect flip = generic(EffectKind::Flip);
    flip.mask = 0xF0;
    bits.attach(window_fault("status", stuck, 0, 1));
    bits.attach(window_fault("status", flip, 0, 1));
    CHECK_EQ(bits.apply(BitForce{}, 0.5).apply(0xFF), 0x05u);  // stuck low nibble 5, high nibble inverted
    CHECK_EQ(bits.apply(BitForce{}, 1.5).apply(0xFF), 0xFFu);

    FaultPoint<bool> line(FaultSite{}, "pin", "a test pin", "stuck, flip, open");
    Effect high = generic(EffectKind::Stuck);
    high.value = 1;
    line.attach(window_fault("pin", high, 0, 1));
    CHECK(line.apply(false, 0.5));
    CHECK(!line.apply(false, 1.5));
    Effect cut = generic(EffectKind::Open);
    cut.value = 0;
    line.attach(window_fault("pin", cut, 2, 3));
    CHECK(!line.apply(true, 2.5));
}

TEST(point_refuses_what_does_not_apply) {
    FaultPoint<bool> line(FaultSite{}, "pin", "a test pin", "stuck, flip, open");
    bool refused = false;
    try {
        line.attach(window_fault("pin", generic(EffectKind::Scale), 0, 1));
    } catch (const std::runtime_error& error) {
        refused = std::string(error.what()).find("pin: effect \"scale\" does not apply here") == 0;
    }

    CHECK(refused);
    FaultRecord once = window_fault("pin", generic(EffectKind::Flip), 0, 1);
    once.activation.kind = Activation::Kind::Once;
    refused = false;
    try {
        line.attach(once);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    CHECK(refused);
}

TEST(list_names_an_unknown_path) {
    FaultList list;
    FaultPoint<bool> pin(FaultSite{&list, "board.test"}, "pin", "a test pin", "stuck, flip");
    CHECK(pin.path() == std::string("board.test.pin"));
    CHECK(list.find("board.test.pin") == &pin);
    bool named = false;
    try {
        list.attach(window_fault("board.test.pni", generic(EffectKind::Flip), 0, 1));
    } catch (const std::runtime_error& error) {
        named = std::string(error.what()).find("unknown fault point \"board.test.pni\"") == 0;
    }

    CHECK(named);
    bool duplicate = false;
    try {
        FaultPoint<bool> again(FaultSite{&list, "board.test"}, "pin", "the same path", "stuck");
    } catch (const std::logic_error&) {
        duplicate = true;
    }

    CHECK(duplicate);
}

TEST(state_point_hands_the_folded_state_to_its_sink) {
    FaultList list;
    int calls = 0;
    BitForce seen;
    FaultPoint<BitForce> status(FaultSite{&list, "dev"}, "status", "a test status word", "stuck, flip", BitForce{},
                                [&](int, const BitForce& forced) {
                                    calls++;
                                    seen = forced;
                                });
    Effect stuck = generic(EffectKind::Stuck);
    stuck.mask = 0x40;
    stuck.bits = 0x40;
    list.attach(window_fault("dev.status", stuck, 0.002, 0.004));
    list.tick(0.001, FaultPhase::Inputs);
    CHECK_EQ(calls, 1);  // idle ticks still report the healthy state: the part sees the fault end
    CHECK_EQ(seen.stuck_mask, 0u);
    list.tick(0.003, FaultPhase::Inputs);
    CHECK_EQ(seen.stuck_mask, 0x40u);
    list.tick(0.005, FaultPhase::Inputs);
    CHECK_EQ(seen.stuck_mask, 0u);
    list.tick(0.003, FaultPhase::Resets);  // another phase: not this point's
    CHECK_EQ(calls, 3);
}

TEST(activation_once_trigger_and_chance) {
    FaultList list;
    int fired = 0;
    FaultAction upset(FaultSite{&list, "soc"}, "ram", "a test upset", "xor, set", FaultPhase::Upsets,
                      [&](const Effect&, double) { fired++; });
    Effect xor_bits;
    xor_bits.name = "xor";
    FaultRecord once = window_fault("soc.ram", xor_bits, 0.5, 1e18);
    once.activation.kind = Activation::Kind::Once;
    list.attach(once);
    FaultRecord trigger = window_fault("soc.ram", xor_bits, 1.0, 2.0);
    trigger.activation.kind = Activation::Kind::Trigger;
    trigger.activation.count = 2;
    list.attach(trigger);
    list.tick(0.4, FaultPhase::Upsets);
    CHECK_EQ(fired, 0);
    list.tick(0.5, FaultPhase::Upsets);
    list.tick(0.6, FaultPhase::Upsets);
    CHECK_EQ(fired, 1);  // once
    upset.trigger(1, 0.9);
    CHECK_EQ(fired, 1);  // before its window
    upset.trigger(1, 1.1);
    upset.trigger(1, 1.2);
    upset.trigger(1, 1.3);
    CHECK_EQ(fired, 3);  // at most count times
    upset.trigger(1, 2.5);
    CHECK_EQ(fired, 3);

    // a chance: reproducible from the seed, and about the probability
    ArmedFault a;
    a.record = window_fault("x", xor_bits, 0, 100);
    a.record.activation.probability = 0.25;
    a.record.activation.seed = 7;
    ArmedFault b = a;
    int hits = 0;

    for (int i = 0; i < 4000; i++) {
        const bool x = a.window_active(1.0);
        CHECK_EQ(x, b.window_active(1.0));
        hits += x;
    }

    CHECK(hits > 800 && hits < 1200);
    CHECK_EQ(a.draws, 4000u);
}

TEST(state_is_saved_and_restored) {
    FaultList list;
    int fired = 0;
    FaultAction upset(FaultSite{&list, "soc"}, "reset", "a test reset", "ext", FaultPhase::Resets,
                      [&](const Effect&, double) { fired++; });
    Effect ext;
    ext.name = "ext";
    FaultRecord once = window_fault("soc.reset", ext, 0.1, 1e18);
    once.activation.kind = Activation::Kind::Once;
    list.attach(once);
    std::vector<uint8_t> before;
    list.save(before);
    list.tick(0.2, FaultPhase::Resets);
    CHECK_EQ(fired, 1);
    std::vector<uint8_t> after;
    list.save(after);
    CHECK(before != after);
    list.tick(0.3, FaultPhase::Resets);
    CHECK_EQ(fired, 1);
    const uint8_t* p = before.data();
    list.load(p);  // back to before it fired
    CHECK(p == before.data() + before.size());
    list.tick(0.3, FaultPhase::Resets);
    CHECK_EQ(fired, 2);
    std::vector<uint8_t> none;
    FaultList empty;
    empty.save(none);
    CHECK(none.empty());  // a run without faults saves nothing extra
}

TEST(config_point_gets_all_its_faults_once) {
    FaultList list;
    std::vector<FaultRecord> got;
    int calls = 0;
    size_t already = 0;
    FaultConfig config(FaultSite{&list, "bus"}, "wire", "a test wire", "open",
                       [&](const std::vector<FaultRecord>& all, size_t known) {
                           calls++;
                           already = known;
                           got = all;
                       });
    Effect open;
    open.name = "open";
    list.attach(window_fault("bus.wire", open, 1, 2));
    list.attach(window_fault("bus.wire", open, 3, 4));
    list.commit();
    CHECK_EQ(calls, 1);
    CHECK_EQ(got.size(), 2u);
    CHECK_EQ(got[1].activation.from, 3.0);
    list.commit();  // as for a fault on another point, injected during the run
    CHECK_EQ(calls, 1);
    list.attach(window_fault("bus.wire", open, 5, 6));
    list.commit();
    CHECK_EQ(calls, 2);
    CHECK_EQ(got.size(), 3u);
    CHECK_EQ(already, 2u);
}

TEST(point_on_a_net_tap) {
    FaultPoint<bool> pin(FaultSite{}, "pin", "a test pin", "stuck");
    Net<bool> net;
    int heard = 0;
    net.listen([&](bool, uint64_t) { heard++; });
    constexpr double kHz = 80e6;
    net.tap = [&pin](bool level, uint64_t now) { return pin.apply(level, double(now) / kHz); };
    Effect high;
    high.kind = EffectKind::Stuck;
    high.value = 1;
    pin.attach(window_fault("pin", high, 1, 2));
    net.set(false, uint64_t(0.5 * kHz));
    CHECK(!net.level());
    net.set(false, uint64_t(1.5 * kHz));  // the driver wants low, the wire is stuck high
    CHECK(net.level());
    CHECK_EQ(heard, 1);
    net.set(false, uint64_t(2.5 * kHz));
    CHECK(!net.level());
}

// A point's own effects: the code is looked up once, when the fault is attached, and the table has to match the
// description.
TEST(named_effects_resolve_to_their_codes) {
    enum class Coil : uint8_t { Open, Short };
    static constexpr NamedEffect kEffects[] = {named("cut", Coil::Open), named("short", Coil::Short)};
    FaultConfig coil(FaultSite{}, "coil", "a test coil", "cut, short", [](const std::vector<FaultRecord>&, size_t) {});
    coil.name_effects(kEffects);
    Effect shorted;
    shorted.name = "short";
    coil.attach(window_fault("coil", shorted, 0, 1));
    CHECK(coil.fault(0).record.effect.named_effect<Coil>() == Coil::Short);
    CHECK(name_of(kEffects, uint8_t(Coil::Open)) == "cut");

    Effect unknown;
    unknown.name = "melted";
    bool refused = false;
    try {
        coil.attach(window_fault("coil", unknown, 0, 1));
    } catch (const std::runtime_error&) {
        refused = true;
    }
    CHECK(refused);

    for (const char* description : {"cut", "cut, short, melted"}) {
        FaultConfig other(FaultSite{}, "coil", "a test coil", description,
                          [](const std::vector<FaultRecord>&, size_t) {});
        bool disagrees = false;
        try {
            other.name_effects(kEffects);
        } catch (const std::logic_error&) {
            disagrees = true;
        }
        CHECK(disagrees);
    }
}
