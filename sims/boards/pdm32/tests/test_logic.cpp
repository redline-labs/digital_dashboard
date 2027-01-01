// What libs/pdm_config compiles, run on the CPU core: the routines are PDM Manager's bytes (its own tests say so), and
// here is that they do what the configuration says. Each operation is stepped through random inputs as the firmware
// steps it, every 20 ms, next to a few lines of C++ that say what it means.
#include <array>
#include <functional>
#include <map>
#include <random>
#include <string>

#include "flat_env.h"
#include "hc08/cpu.h"
#include "mctest/test.h"
#include "pdm_config/compiler.h"
#include "pdm_config/layout.h"
#include "pdm_config/pdm_file.h"

using namespace pdm_config;

namespace {

// The firmware's logic engine: calls every operation with its state, and lets a change through once it has lasted the
// time the operation asked for.
class Logic {
   public:
    explicit Logic(const Configuration& configuration) : compiled_(compile(configuration)) {
        std::ranges::copy(compiled_.image, env_.mem.begin() + layout::kConfig);
        put16(layout::kZpChannels, kChannels);
        put16(layout::kZpMemory, kMemory);
        put16(layout::kZpTimers, kTimers);
        env_.mem[kChannels + layout::kChTrue] = 1;
        env_.load(kCaller, {0xFD, 0x8F});  // JSR ,X; WAIT
    }

    void step() {
        env_.mem[layout::kZpTimeouts] = timeouts;
        uint16_t code = layout::kCompiledLogic;
        for (uint16_t i = 0; i < layout::kLogicChannels; i++) {
            uint8_t& state = env_.mem[kChannels + layout::kChLogic + i];
            const uint8_t invert = env_.mem[layout::kLogicInvert + i];
            const auto expected = static_cast<uint8_t>(state ^ invert);
            code = static_cast<uint16_t>(code + env_.mem[layout::kLogicCodeLengths + i]);
            const uint8_t result = call(code, expected);
            if ((result & 0x80) != 0) {
                continue;
            }
            const auto timer = static_cast<uint16_t>(kTimers + 2 * i);
            if (result == expected) {
                if (get16(timer) != 0) {
                    put16(timer, static_cast<uint16_t>(get16(timer) - 1));
                }
            } else {
                put16(timer, static_cast<uint16_t>(get16(timer) + 1));
                if (get16(timer) >= get16(layout::kZpLimit)) {
                    put16(timer, 0);
                    state = result ^ invert;
                }
            }
        }
    }

    uint8_t channel(const std::string& name) const {
        const NamedChannel& c = find(name);
        return env_.mem[kChannels + c.index] & static_cast<uint8_t>(c.mask);
    }
    void set(const std::string& name, uint8_t value) {
        env_.mem[kChannels + find(name).index] = value;
    }
    uint8_t timeouts = 0;
    size_t calls = 0;

   private:
    static constexpr uint16_t kChannels = 0x0114;
    static constexpr uint16_t kMemory = 0x0600;
    static constexpr uint16_t kTimers = 0x0700;
    static constexpr uint16_t kCaller = 0x9000;

    const NamedChannel& find(const std::string& name) const {
        for (const NamedChannel& c : compiled_.channels) {
            if (c.name == name) {
                return c;
            }
        }
        throw std::runtime_error("no channel " + name);
    }
    uint16_t get16(uint16_t a) const {
        return static_cast<uint16_t>((env_.mem[a] << 8) | env_.mem[a + 1]);
    }
    void put16(uint16_t a, uint16_t v) {
        env_.mem[a] = static_cast<uint8_t>(v >> 8);
        env_.mem[a + 1] = static_cast<uint8_t>(v);
    }
    uint8_t call(uint16_t code, uint8_t a) {
        sim::hc08::CpuState s;
        s.pc = kCaller;
        s.hx = code;
        s.a = a;
        s.sp = 0x04FF;
        s.ccr = sim::hc08::ccr::kOnes | sim::hc08::ccr::kI;
        const sim::hc08::Stop stop = sim::hc08::interpret(s, env_);
        // Back at the caller with the stack as it was: a routine that pulls too little would return to nowhere.
        if (stop.kind != sim::hc08::StopKind::Sleep || s.sp != 0x04FF) {
            throw std::runtime_error("a routine did not return");
        }
        ++calls;
        return s.a;
    }

    Compiled compiled_;
    sim::hc08::test::FlatEnv env_;
};

// Two inputs from CAN message 0, and an operation on them called "Out".
Configuration with(Operation operation) {
    Configuration c;
    c.can_inputs.inputs.push_back({.output = "A", .offset = {.raw = 0}});
    c.can_inputs.inputs.push_back({.output = "B", .offset = {.raw = 1}});
    c.conditions.push_back({.output = "Out", .groups = {{.operations = {std::move(operation)}}}});
    return c;
}

// A change that has to last before it counts, as the firmware times it.
class Debounce {
   public:
    Debounce(uint16_t on, uint16_t off) : on_(on), off_(off) {}
    bool operator()(bool raw) {
        if (raw == state) {
            timer_ -= timer_ > 0 ? 1 : 0;
        } else if (++timer_ >= (state ? off_ : on_)) {
            timer_ = 0;
            state = raw;
        }
        return state;
    }
    bool state = false;

   private:
    int on_;
    int off_;
    int timer_ = 0;
};

// Steps the operation and `expected` through the same random inputs, which change now and then, so that there is
// something to debounce.
void run(const std::string& what, const Operation& operation, std::array<int, 2> range,
         const std::function<int(int a, int b)>& expected) {
    Logic logic(with(operation));
    std::mt19937 random(7);  // NOLINT: the same every time
    int a = 0;
    int b = 0;
    int wrong = 0;
    for (int i = 0; i < 4000; i++) {
        const auto roll = random() % 8;
        a = roll == 0 ? static_cast<int>(random() % static_cast<unsigned>(range[0])) : a;
        b = roll == 1 ? static_cast<int>(random() % static_cast<unsigned>(range[1])) : b;
        logic.set("A", static_cast<uint8_t>(a));
        logic.set("B", static_cast<uint8_t>(b));
        logic.step();
        wrong += logic.channel("Out") != expected(a, b) ? 1 : 0;
    }
    mctest::check(wrong == 0, what + ": " + std::to_string(wrong) + " of 4000 steps differ");
}

}  // namespace

TEST(logic_compares_with_a_constant) {
    for (const auto& [op, name, meaning] : std::initializer_list<std::tuple<Operator, const char*, std::function<bool(int)>>>{
             {Operator::Less, "<", [](int a) { return a < 5; }},
             {Operator::Greater, ">", [](int a) { return a > 5; }},
             {Operator::LessEqual, "<=", [](int a) { return a <= 5; }},
             {Operator::GreaterEqual, ">=", [](int a) { return a >= 5; }},
             {Operator::Equal, "==", [](int a) { return a == 5; }},
             {Operator::NotEqual, "!=", [](int a) { return a != 5; }},
             {Operator::BitAnd, "&", [](int a) { return (a & 5) != 0; }},
             {Operator::IsTrue, "true", [](int a) { return a != 0; }},
             {Operator::IsFalse, "false", [](int a) { return a == 0; }}}) {
        for (const auto& [on, off] : {std::pair<uint16_t, uint16_t>{0, 0}, {3, 1}, {1, 300}}) {
            if (op == Operator::IsTrue && on == 0) {
                continue;  // no operation at all: "Out" is then another name for A, whatever its value
            }
            Debounce state(on, off);
            run(name,
                {.left = "A", .op = op, .constant = {.raw = 5}, .time_on = {.raw = on, .step = 0.02}, .time_off = {.raw = off, .step = 0.02}},
                {11, 1}, [&, &means = meaning](int a, int) { return state(means(a)) ? 1 : 0; });
        }
    }
}

TEST(logic_combines_two_channels) {
    for (const auto& [op, name, meaning] : std::initializer_list<std::tuple<Operator, const char*, std::function<bool(bool, bool)>>>{
             {Operator::And, "and", [](bool a, bool b) { return a && b; }},
             {Operator::Or, "or", [](bool a, bool b) { return a || b; }},
             {Operator::Xor, "xor", [](bool a, bool b) { return a != b; }}}) {
        for (const bool invert : {false, true}) {
            run(name, {.left = "A", .op = op, .right = "B", .invert = invert}, {2, 2},
                [&, &means = meaning](int a, int b) { return means(a != 0, b != 0) != invert ? 1 : 0; });
        }
    }
}

TEST(logic_hysteresis) {
    for (const Polarity polarity : {Polarity::ActiveHigh, Polarity::ActiveLow}) {
        bool above = false;
        run("hysteresis", {.left = "A", .op = Operator::Hysteresis, .constant = {.raw = 12}, .constant2 = {.raw = 6}, .polarity = polarity},
            {20, 1}, [&](int a, int) {
                // Before it has ever been above, an active-low one is off.
                above = a > 12 ? true : a < 6 ? false : above;
                return above == (polarity == Polarity::ActiveHigh) ? 1 : 0;
            });
    }
}

TEST(logic_toggle_and_set_reset) {
    for (const Edge edge : {Edge::Rising, Edge::Falling}) {
        bool state = false;
        bool before = false;
        run("toggle", {.left = "A", .op = Operator::Toggle, .edge = edge}, {2, 1}, [&](int a, int) {
            const bool now = a != 0;
            state ^= now != before && now == (edge == Edge::Rising);
            before = now;
            return state ? 1 : 0;
        });
    }
    bool state = false;
    run("set-reset", {.left = "A", .op = Operator::SetReset, .right = "B"}, {2, 2}, [&](int a, int b) {
        state = a != 0 ? true : b != 0 ? false : state; // set wins
        return state ? 1 : 0;
    });
}

TEST(logic_flash_and_pulse) {
    Logic flash(with({.left = "A", .op = Operator::Flash, .time_on = {.raw = 3}, .time_off = {.raw = 5}}));
    std::string seen;
    for (int i = 0; i < 24; i++) {
        flash.set("A", i >= 2 && i < 20 ? 1 : 0);
        flash.step();
        seen += flash.channel("Out") != 0 ? '#' : '.';
    }
    CHECK_EQ(seen, "..###.....###.....##....");

    Logic pulse(with({.left = "A", .op = Operator::Pulse, .time_on = {.raw = 4}}));
    seen.clear();
    for (const char c : std::string("..1........1111111..1.1.......")) {
        pulse.set("A", c == '1' ? 1 : 0);
        pulse.step();
        seen += pulse.channel("Out") != 0 ? '#' : '.';
    }
    // Another edge starts it again, one step into its time.
    CHECK_EQ(seen, "..####.....####.....#####.....");
}

TEST(logic_counter) {
    for (const bool wrap : {false, true}) {
        int count = 2;
        bool up = false;
        bool down = false;
        run("counter",
            {.left = "A", .op = Operator::Counter, .right = "B", .constant = {.raw = 2}, .constant2 = {.raw = 7}, .wrap = wrap, .wrap2 = wrap},
            {2, 2}, [&](int a, int b) {
                if (a != 0 && !up) {
                    count = count < 7 ? count + 1 : wrap ? 2 : 7;
                }
                if (b != 0 && !down) {
                    count = count > 2 ? count - 1 : wrap ? 7 : 2;
                }
                up = a != 0;
                down = b != 0;
                return count;
            });
    }
}

TEST(logic_a_16_bit_can_input_is_scaled) {
    for (const bool swapped : {false, true}) {
        Configuration c;
        CanInput input{.output = "RPM", .message = {.raw = 1}, .offset = {.raw = 2}, .data_size = 1};
        input.operation.constant.raw = 50;
        input.operation.divide_mask.raw = 0xFFFF;
        input.operation.byte_swap = swapped;
        c.can_inputs.inputs.push_back(input);
        c = parse_pdm(write_pdm(c));  // reading a file is what connects the operation to the message's bytes
        Logic logic(c);
        int wrong = 0;
        for (int rpm = 0; rpm < 0x10000; rpm += 77) {
            const auto high = static_cast<uint8_t>(rpm >> 8);
            const auto low = static_cast<uint8_t>(rpm);
            logic.set("PDM.CAN Inputs.Message 1.Byte 2", swapped ? low : high);
            logic.set("PDM.CAN Inputs.Message 1.Byte 3", swapped ? high : low);
            logic.step();
            wrong += logic.channel("RPM") != std::min(rpm / 50, 255) ? 1 : 0;
        }
        CHECK_EQ(wrong, 0);
    }
}

TEST(logic_an_overdue_message_gives_the_failsafe_value) {
    Configuration c = with({.left = "A", .op = Operator::Greater, .constant = {.raw = 5}});
    c.can_inputs.inputs[0].has_timeout = true;
    c.can_inputs.inputs[0].timeout_value.raw = 9;
    Logic logic(c);
    logic.set("A", 1);
    logic.step();
    CHECK_EQ(logic.channel("Out"), 0);
    logic.timeouts = 1;
    logic.step();
    CHECK_EQ(logic.channel("Out"), 1);
}

TEST(logic_operations_feed_each_other) {
    // (A > 5 and B > 5) or Out2, where Out2 is a toggle of it: every result is a channel of its own.
    Configuration c = with({.left = "A", .op = Operator::Greater, .constant = {.raw = 5}});
    c.conditions[0].groups[0].operations.push_back({.left = "B", .op = Operator::Greater, .constant = {.raw = 5}});
    c.conditions[0].groups.push_back({.operations = {{.left = "Held", .op = Operator::IsTrue}}});
    c.conditions.push_back({.output = "Held", .groups = {{.operations = {{.left = "Out", .op = Operator::Toggle}}}}});
    Logic logic(c);
    const auto settle = [&](uint8_t a, uint8_t b) {
        logic.set("A", a);
        logic.set("B", b);
        for (int i = 0; i < 6; i++) {
            logic.step();
        }
    };
    settle(9, 0);
    CHECK_EQ(logic.channel("Out"), 0);
    settle(9, 9);
    CHECK_EQ(logic.channel("Out"), 1);
    settle(0, 0);
    CHECK_EQ(logic.channel("Out"), 1);
    CHECK_EQ(logic.channel("Held"), 1);
}
