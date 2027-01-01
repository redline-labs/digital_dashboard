// SPDX-License-Identifier: GPL-3.0-or-later
//
// Compiles a configuration into the block the firmware runs, byte for byte as
// PDM Manager 1.9 does. That includes the way it orders, simplifies and shares
// logic operations:
//
// 1. Every channel gets a name and, unless it is computed, a fixed index.
// 2. Conditions are flattened into two-operand operations. Each result is a
//    channel named after its own expression, such as
//    "(Fan.Switch and (Engine.Temp > 95.0C))", and equal operations are shared.
// 3. Operation n writes channel n + 8 and is compiled from routines.h.
// 4. The block is laid out around that code (layout.h).
//
// The order of everything matters to the bytes. Do not tidy it.
#ifndef PDM_CONFIG_COMPILER_H
#define PDM_CONFIG_COMPILER_H

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "crc/crc.h"
#include "pdm_config/decimal.h"
#include "pdm_config/error.h"
#include "pdm_config/layout.h"
#include "pdm_config/model.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/routines.h"

namespace pdm_config
{

// A channel as the unit has it, for the map PDM Manager's monitor reads.
struct NamedChannel
{
    std::string name;
    uint16_t index = 0;
    uint8_t mask = 0;
    double step = 1.0;
    std::string units;
    int decimals = 0;
    bool is_signed = false;
};

struct Compiled
{
    std::vector<uint8_t> image; // from layout::kConfig, its CRC included
    PdmType type = PdmType::Pdm32;
    size_t operations = 0;
    bool links_output_9 = false;
    std::vector<NamedChannel> channels; // in PDM Manager's order
    // What compiles but cannot mean what it says. PDM Manager is silent.
    std::vector<std::string> problems;
};

namespace detail
{

// The order of the UTF-16 code units, which is how PDM Manager sorts names. It
// differs from UTF-8's only above U+FFFF, whose surrogates sort below U+E000.
constexpr bool name_less(std::string_view a, std::string_view b)
{
    const size_t common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i)
    {
        uint32_t x = static_cast<uint8_t>(a[i]);
        uint32_t y = static_cast<uint8_t>(b[i]);
        if (x != y)
        {
            if (x >= 0xEE && y >= 0xEE)
            {
                x += x < 0xF0 ? 0x10 : 0;
                y += y < 0xF0 ? 0x10 : 0;
            }
            return x < y;
        }
    }
    return a.size() < b.size();
}

// An identifier as the MSCAN's IDR0-IDR3 registers hold it.
constexpr uint32_t identifier_registers(uint32_t id, bool extended)
{
    return extended ? ((id & 0x1FFC0000) << 3) | ((id & 0x3FFFF) << 1) | 0x180000 : id << 21;
}

constexpr uint32_t kIdrDisabled = 0x80000;

constexpr std::string_view operator_name(Operator op)
{
    constexpr std::array<std::string_view, 19> kNames { "= true", "= false", "<", ">", "<=", ">=", "=", "!=", "and",
        "or", "bit-and", "toggle", "set-reset", "flash", "hysteresis", "pulse", "xor", "/", "counter" };
    return kNames[std::to_underlying(op)];
}

// Which of an operation's fields its operator uses; the rest are cleared.
struct Uses
{
    bool right = false;
    bool overrides = false;
    bool k = false;
    bool k2 = false;
    bool k3_k4 = false;
    bool t_on = false;
    bool t_off = false;
    bool divide = false; // the mask and the byte swap
    bool polarity = false;
    bool invert = false;
    bool edge = false;
    bool edge2_wraps = false;
};

constexpr Uses uses(Operator op)
{
    switch (op)
    {
    case Operator::IsTrue:
    case Operator::IsFalse:
    case Operator::Flash:
        return { .t_on = true, .t_off = true };
    case Operator::Less:
    case Operator::Greater:
    case Operator::LessEqual:
    case Operator::GreaterEqual:
    case Operator::Equal:
    case Operator::NotEqual:
    case Operator::BitAnd:
        return { .k = true, .t_on = true, .t_off = true, .invert = true };
    case Operator::And:
    case Operator::Or:
    case Operator::Xor:
        return { .right = true, .t_on = true, .t_off = true, .invert = true };
    case Operator::Toggle:
        return { .overrides = true, .edge = true };
    case Operator::SetReset:
        return { .right = true, .t_on = true, .t_off = true };
    case Operator::Hysteresis:
        return { .k = true, .k2 = true, .t_on = true, .t_off = true, .polarity = true };
    case Operator::Pulse:
        return { .t_on = true, .edge = true };
    case Operator::Divide:
        return { .k = true, .divide = true };
    case Operator::Counter:
        return { .right = true,
            .overrides = true,
            .k = true,
            .k2 = true,
            .k3_k4 = true,
            .edge = true,
            .edge2_wraps = true };
    }
    return {};
}

inline constexpr size_t kNone = static_cast<size_t>(-1);

struct Channel
{
    std::string name {};
    bool generated = false; // named after its own expression
    bool defined = false;
    uint16_t index = 0;
    uint8_t mask = 0;
    uint8_t timeout_mask = 0; // the bit of the CAN message that carries it
    uint8_t failsafe = 0;
    double step = 1.0;
    std::string units {};
    int decimals = 0;
    bool is_signed = false;
    size_t alias = kNone; // shares that channel's place
};

struct Format
{
    double step = 1.0;
    std::string_view units = "";
    int decimals = 0;
    bool is_signed = false;
};

// An operation with its channels looked up.
struct Node
{
    Operator op = Operator::IsTrue;
    size_t left = kNone;
    size_t right = kNone;
    size_t output = kNone;
    size_t override1 = kNone;
    size_t override2 = kNone;
    SteppedValue k {};
    SteppedValue k2 {};
    SteppedValue k3 {};
    SteppedValue k4 {};
    SteppedValue t_on { .step = 0.02, .units = "s", .decimals = 2 };
    SteppedValue t_off { .step = 0.02, .units = "s", .decimals = 2 };
    uint16_t divide_mask = 0;
    Polarity polarity = Polarity::ActiveLow;
    bool invert = false;
    Edge edge = Edge::Rising;
    Edge edge2 = Edge::Rising;
    bool byte_swap = false;
    bool wrap = true;
    bool wrap2 = true;
};

class Compiler
{
public:
    constexpr explicit Compiler(const Configuration& configuration) : c_(configuration)
    {
    }

    constexpr Compiled build();

private:
    // Every channel that is mentioned anywhere has to exist.
    struct ReferenceCollector
    {
        constexpr explicit ReferenceCollector(Compiler& owner) : compiler(owner)
        {
        }
        constexpr void reference(std::string_view, const std::string& name) { compiler.channel(name); }
        constexpr void derived_reference(std::string_view, const std::string&) { }
        constexpr void empty(std::string_view, std::string_view) { }
        constexpr void integer(std::string_view, std::string_view, uint16_t) { }
        constexpr void enumeration(std::string_view, std::string_view, auto, auto) { }
        constexpr void boolean(std::string_view, bool) { }
        constexpr void text(std::string_view, const std::string&) { }
        constexpr void stepped(std::string_view, const SteppedValue&, schema::Limits = {}) { }
        constexpr void group(std::string_view, std::string_view, const auto& inside) { inside(); }
        constexpr void array(std::string_view, std::string_view, const auto& values, const auto& each)
        {
            for (const auto& value : values)
            {
                each(*this, value);
            }
        }
        constexpr void indexed_array(
            std::string_view tag, std::string_view item, std::string_view, auto, const auto& values, const auto& each)
        {
            array(tag, item, values, each);
        }
        Compiler& compiler;
    };

    // --- channels ----------------------------------------------------------------

    // The channel with this name, made if there is none. Results of operations
    // have a name space of their own.
    constexpr size_t channel(std::string_view name, bool generated = false)
    {
        if (name.empty())
        {
            return kNone;
        }
        std::vector<size_t>& sorted = generated ? generated_ : named_;
        const auto at = std::lower_bound(sorted.begin(), sorted.end(), name,
            [&](size_t i, std::string_view wanted) { return channels_[i].name < wanted; });
        if (at != sorted.end() && channels_[*at].name == name)
        {
            return *at;
        }
        const size_t id = channels_.size();
        sorted.insert(at, id);
        channels_.push_back({ .name = std::string(name), .generated = generated, .defined = generated });
        return id;
    }

    constexpr size_t define(std::string_view name)
    {
        const size_t id = channel(name);
        if (id != kNone)
        {
            if (channels_[id].defined)
            {
                throw ConfigError("channel \"" + std::string(name) + "\" is generated twice");
            }
            channels_[id].defined = true;
        }
        return id;
    }

    constexpr void define(std::string_view name, size_t index, unsigned mask, const Format& format = {})
    {
        const size_t id = define(name);
        if (id != kNone)
        {
            Channel& c = channels_[id];
            c.index = static_cast<uint16_t>(index);
            c.mask = static_cast<uint8_t>(mask);
            c.step = format.step;
            c.units = format.units;
            c.decimals = format.decimals;
            c.is_signed = format.is_signed;
        }
    }

    constexpr size_t resolve(size_t id) const
    {
        while (channels_[id].alias != kNone)
        {
            id = channels_[id].alias;
        }
        return id;
    }

    constexpr const Channel& resolved(size_t id) const
    {
        return channels_[resolve(id)];
    }

    constexpr void set_alias(std::string_view name, size_t to)
    {
        const size_t id = channel(name);
        if (id != kNone && to != kNone && resolve(id) != resolve(to))
        {
            channels_[id].alias = to;
        }
    }

    // The CAN message that carries a channel, or 7.
    constexpr int timeout_bit(size_t id) const
    {
        const uint8_t mask = resolved(id).timeout_mask;
        return mask == 0 ? 7 : std::bit_width(mask) - 1;
    }

    static constexpr void check_pin(
        size_t pin, size_t limit, std::array<bool, 256>& seen, std::string_view what, std::string_view where)
    {
        if (pin >= limit)
        {
            throw ConfigError(
                std::string(what) + " " + decimal::integer(pin + 1) + " does not exist" + std::string(where));
        }
        if (std::exchange(seen[pin], true))
        {
            throw ConfigError(std::string(what) + " " + decimal::integer(pin + 1) + " is configured twice");
        }
    }

    constexpr void define_channels()
    {
        constexpr Format kInputVolts { .step = 0.1978609, .units = "V", .decimals = 2 };
        define("PDM.Battery Voltage", layout::kChBattery, 0xFF, { .step = 0.1215686, .units = "V", .decimals = 2 });
        define("PDM.Internal 9V5", layout::kCh9V5, 0xFF, { .step = 0.0614973262, .units = "V", .decimals = 2 });
        define("PDM.Temperature", layout::kChTemperature, 0xFF, { .units = "C", .is_signed = true });
        define("PDM.Total Current", layout::kChTotalCurrent, 0xFF, { .units = "A" });
        define("PDM.Global Error", layout::kChAnyFault, 1);
        define("PDM.Constants.False", layout::kChFalse, 1);
        define("PDM.Constants.True", layout::kChTrue, 1);
        define("PDM.CAN Timeout", layout::kChCanTimeout, 0x7F);
        define("PDM.Keypad Timeout", layout::kChKeypadValid, 0x0F);
        for (uint32_t i = 0; i < layout::kCanRxMessages; ++i)
        {
            define("PDM.CAN Timeout.Message " + decimal::integer(i), layout::kChCanTimeout, 1u << i);
            for (uint32_t j = 0; j < 8; ++j)
            {
                define(can_byte_channel(i, j), layout::kChCanInput + i * 8 + j, 0xFF);
            }
        }
        for (uint32_t i = 0; i < layout::kKeypadCount; ++i)
        {
            define("PDM.Keypad Timeout.Keypad " + decimal::integer(i + 1), layout::kChKeypadValid, 1u << i);
        }
        for (size_t i = 0; i < layout::kInputs; ++i)
        {
            define(input_voltage_name(i), layout::kChInputVoltage + i, 0xFF, kInputVolts);
        }

        std::array<bool, 256> seen {};
        for (const InputPin& pin : c_.inputs)
        {
            check_pin(pin.pin, layout::kInputs, seen, "input pin", "");
            define(pin.output);
            define(pin.voltage, layout::kChInputVoltage + pin.pin, 0xFF, kInputVolts);
        }
        seen = {};
        for (const OutputPin& pin : c_.outputs.pins)
        {
            check_pin(
                pin.pin, output_count(c_.type), seen, "output pin", " on a " + std::string(to_string(c_.type)));
            define_output(pin);
        }
        for (const Condition& condition : c_.conditions)
        {
            define(condition.output);
        }
        for (const CanInput& input : c_.can_inputs.inputs)
        {
            define_can_input(input);
        }
        define(c_.can_outputs.condition.output);
        seen = {};
        for (const Keypad& keypad : c_.keypads)
        {
            check_pin(keypad.index, layout::kKeypadCount, seen, "keypad", "");
            std::array<bool, 256> buttons {};
            for (const KeypadButton& button : keypad.buttons)
            {
                const std::string what = "keypad " + decimal::integer(keypad.index + 1) + " button";
                check_pin(button.index, kKeypadButtons.back(), buttons, what, "");
                if (button.button.empty() == keypad.enabled)
                {
                    throw ConfigError(what + " " + decimal::integer(button.index + 1) + ": " +
                                      (keypad.enabled ? "no channel" : "the keypad is disabled"));
                }
                define(button.button, layout::kChKeypadButtons + 3 * keypad.index + (button.index >> 3),
                    1u << (button.index & 7));
            }
        }
    }

    static constexpr std::string input_voltage_name(size_t pin)
    {
        return "PDM.Input Voltages.Pin " + decimal::integer(pin + 1);
    }

    constexpr void define_output(const OutputPin& pin)
    {
        const std::string& name = pin.condition.output;
        const size_t i = pin.pin;
        define(name);
        if (name.empty())
        {
            return;
        }
        define(name + ".Current", layout::kChOutputCurrent + i, 0xFF,
            { .step = i < layout::kHighCurrentOutputs ? 0.5 : 0.2, .units = "A", .decimals = 1 });
        define(name + ".Voltage", layout::kChOutputVoltage + i, 0xFF, { .step = 0.2, .units = "V", .decimals = 1 });
        define(name + ".Load", layout::kChOutputLoad + i, 0xFF, { .units = "%" });
        define(name + ".Status", layout::kChOutputStatus + i, 0xFF);
        define(name + ".Status.Active", layout::kChOutputStatus + i, 1);
        define(name + ".Status.Fault", layout::kChOutputStatus + i, 2);
        define(name + ".Status.Over Current", layout::kChOutputStatus + i, 4);
        define(name + ".Status.Retries Done", layout::kChOutputStatus + i, 8);
    }

    constexpr void define_can_input(const CanInput& input)
    {
        const size_t id = define(input.output);
        if (id == kNone)
        {
            return;
        }
        Channel& c = channels_[id];
        if (input.has_timeout)
        {
            c.timeout_mask = static_cast<uint8_t>(1u << input.message.raw);
            c.failsafe = static_cast<uint8_t>(input.timeout_value.raw);
        }
        if (input.data_size == 0)
        {
            c.index = static_cast<uint16_t>(layout::kChCanInput + input.message.raw * 8 + input.offset.raw);
            c.mask = static_cast<uint8_t>(input.mask.raw);
        }
    }

    // --- flattening --------------------------------------------------------------

    constexpr Node node_of(const Operation& o, size_t left)
    {
        Node n { .op = o.op,
            .left = left,
            .right = channel(o.right),
            .override1 = channel(o.override1),
            .override2 = channel(o.override2),
            .k = o.constant,
            .k2 = o.constant2,
            .k3 = o.constant3,
            .k4 = o.constant4,
            .t_on = o.time_on,
            .t_off = o.time_off,
            .divide_mask = static_cast<uint16_t>(o.divide_mask.raw),
            .polarity = o.polarity,
            .invert = o.invert,
            .edge = o.edge,
            .edge2 = o.edge2,
            .byte_swap = o.byte_swap,
            .wrap = o.wrap,
            .wrap2 = o.wrap2 };
        if (o.op != Operator::Counter)
        {
            const std::string what = "an operation (" + std::string(operator_name(o.op)) + ") has no ";
            if (left == kNone)
            {
                throw ConfigError(what + "input channel");
            }
            if (uses(o.op).right && n.right == kNone)
            {
                throw ConfigError(what + "second channel");
            }
        }
        return n;
    }

    constexpr void normalise(Node& n)
    {
        const Uses u = uses(n.op);
        const auto keep_if = [](bool used, auto& value) {
            if (!used)
            {
                value = {};
            }
        };
        const auto keep_raw_if = [](bool used, SteppedValue& value) { value.raw = used ? value.raw : 0; };
        n.right = u.right ? n.right : kNone;
        n.override1 = u.overrides ? n.override1 : kNone;
        n.override2 = u.overrides ? n.override2 : kNone;
        keep_raw_if(u.k, n.k);
        keep_raw_if(u.k2, n.k2);
        keep_raw_if(u.k3_k4, n.k3);
        keep_raw_if(u.k3_k4, n.k4);
        keep_raw_if(u.t_on, n.t_on);
        keep_raw_if(u.t_off, n.t_off);
        keep_if(u.divide, n.divide_mask);
        keep_if(u.divide, n.byte_swap);
        keep_if(u.polarity, n.polarity);
        keep_if(u.invert, n.invert);
        keep_if(u.edge, n.edge);
        keep_if(u.edge2_wraps, n.edge2);
        keep_if(u.edge2_wraps, n.wrap);
        keep_if(u.edge2_wraps, n.wrap2);

        // The routines compare with one more than this, as a byte: it wraps to 0.
        // PDM Manager does that without a word; the bytes here follow it, and the
        // problem is reported.
        if (n.k.raw == 255 && (n.op == Operator::Greater || n.op == Operator::LessEqual || n.op == Operator::Hysteresis))
        {
            std::string problem = text(n) + ": the limit is a channel's full scale, which the PDM gets wrong. " +
                                  (n.op == Operator::Greater         ? "The comparison is always true"
                                      : n.op == Operator::LessEqual ? "The comparison is always false"
                                                                    : "It never switches");
            if (!std::ranges::contains(problems_, problem))
            {
                problems_.push_back(std::move(problem));
            }
        }
        if (n.op == Operator::LessEqual)
        {
            n.op = Operator::Less;
            n.k.raw = (n.k.raw + 1) & 0xFF;
        }
        else if (n.op == Operator::GreaterEqual)
        {
            n.op = Operator::Greater;
            n.k.raw = (n.k.raw - 1) & 0xFF;
        }
        else if ((n.op == Operator::And || n.op == Operator::Or || n.op == Operator::Xor) && n.left != kNone &&
                 n.right != kNone && sorts_before(n.right, n.left))
        {
            std::swap(n.left, n.right);
        }
    }

    constexpr bool sorts_before(size_t a, size_t b) const
    {
        const Channel& x = channels_[a];
        const Channel& y = channels_[b];
        return x.generated != y.generated ? y.generated : name_less(x.name, y.name);
    }

    static constexpr std::string shown(const SteppedValue& v)
    {
        return decimal::fixed(v.value(), v.decimals) + v.units;
    }

    constexpr std::string name_of(size_t id) const
    {
        return id == kNone ? std::string() : channels_[id].name;
    }

    // The expression, which is also the name of the result.
    constexpr std::string text(const Node& n) const
    {
        const std::string name(operator_name(n.op));
        const std::string left = name_of(n.left);
        const std::string right = name_of(n.right);
        const auto edge = [](Edge e) { return std::string(e == Edge::Rising ? "rising" : "falling"); };
        const auto yes = [](bool b) { return std::string(b ? "true" : "false"); };
        const auto held = [&](std::string_view before, const SteppedValue& t) {
            return t.raw == 0 ? std::string() : std::string(before) + shown(t);
        };
        switch (n.op)
        {
        case Operator::IsTrue:
        case Operator::IsFalse:
        case Operator::Less:
        case Operator::Greater:
        case Operator::LessEqual:
        case Operator::GreaterEqual:
        case Operator::Equal:
        case Operator::NotEqual:
        case Operator::And:
        case Operator::Or:
        case Operator::BitAnd:
        case Operator::Xor:
        case Operator::Divide:
        {
            std::string s = left + " " + name;
            if (n.right != kNone)
            {
                s += " " + right;
            }
            else if (n.op == Operator::BitAnd)
            {
                constexpr std::string_view kHex = "0123456789ABCDEF";
                s += std::string(" ") + kHex[n.k.raw >> 4] + kHex[n.k.raw & 15] + " hex";
            }
            else if (n.op != Operator::IsTrue && n.op != Operator::IsFalse)
            {
                s += " " + shown(n.k);
            }
            s += held(", true for ", n.t_on) + held(", false for ", n.t_off);
            return n.invert ? "not(" + s + ")" : s;
        }
        case Operator::Toggle:
            return name + "(" + left + ", edge=" + edge(n.edge) +
                   (n.override1 == kNone ? "" : ", true override=" + name_of(n.override1)) +
                   (n.override2 == kNone ? "" : ", false override=" + name_of(n.override2)) + ")";
        case Operator::SetReset:
            return name + "(set: " + left + " = true" + held(" for ", n.t_on) + ", reset: " + right + " = true" +
                   held(" for ", n.t_off) + ")";
        case Operator::Flash:
            return name + "(" + left + " = true, true time=" + shown(n.t_on) + ", false time=" + shown(n.t_off) + ")";
        case Operator::Hysteresis:
            return name + "(" + left + (n.polarity == Polarity::ActiveHigh ? ", active high" : ", active low") +
                   ", hi=" + shown(n.k) + ", hi time=" + shown(n.t_on) + ", low=" + shown(n.k2) +
                   ", low time=" + shown(n.t_off) + ")";
        case Operator::Pulse:
            return name + "(" + left + ", edge=" + edge(n.edge) + ", width=" + shown(n.t_on) + ")";
        case Operator::Counter:
        {
            std::string s = name + "(range:" + shown(n.k) + "," + shown(n.k2);
            if (n.left != kNone)
            {
                s += ", increment:" + left + ",edge=" + edge(n.edge) + ",wrap=" + yes(n.wrap);
            }
            if (n.right != kNone)
            {
                s += ", decrement:" + right + ",edge=" + edge(n.edge2) + ",wrap=" + yes(n.wrap2);
            }
            if (n.override1 != kNone)
            {
                s += ", override:" + name_of(n.override1) + ",constant=" + shown(n.k3);
            }
            if (n.override2 != kNone)
            {
                s += ", override:" + name_of(n.override2) + ",constant=" + shown(n.k4);
            }
            return s + ")";
        }
        }
        return name;
    }

    // Steps and units are only how a value reads; the unit sees the raw ones.
    static constexpr bool same(const Node& a, const Node& b)
    {
        return a.op == b.op && a.left == b.left && a.right == b.right && a.output == b.output &&
               a.override1 == b.override1 && a.override2 == b.override2 && a.k.raw == b.k.raw && a.k2.raw == b.k2.raw &&
               a.k3.raw == b.k3.raw && a.k4.raw == b.k4.raw && a.t_on.raw == b.t_on.raw &&
               a.t_off.raw == b.t_off.raw && a.divide_mask == b.divide_mask && a.polarity == b.polarity &&
               a.invert == b.invert && a.edge == b.edge && a.edge2 == b.edge2 && a.byte_swap == b.byte_swap &&
               a.wrap == b.wrap && a.wrap2 == b.wrap2;
    }

    // Registers an operation and returns the channel of its result.
    constexpr size_t add(Node n)
    {
        normalise(n);
        if (n.op == Operator::IsTrue && n.t_on.raw == 0 && n.t_off.raw == 0 && timeout_bit(n.left) == 7)
        {
            n.output = n.left; // nothing to compute
        }
        else
        {
            n.output = channel("(" + text(n) + ")", true);
        }
        for (const Node& existing : nodes_)
        {
            if (same(existing, n))
            {
                return existing.output;
            }
            if (existing.output == n.output && n.output != n.left)
            {
                // Two values that read the same once rounded for display.
                throw ConfigError("two different operations are both named " + name_of(n.output));
            }
        }
        nodes_.push_back(n);
        return n.output;
    }

    constexpr size_t add(Operator op, size_t left, size_t right)
    {
        return add(Node { .op = op, .left = left, .right = right });
    }

    // The channel of a condition's result, or kNone if it is empty.
    constexpr size_t flatten(const Condition& condition)
    {
        if (condition.empty())
        {
            return kNone;
        }
        size_t result = kNone;
        for (const OperationGroup& group : condition.groups)
        {
            size_t value = kNone;
            for (const Operation& operation : group.operations)
            {
                const size_t one = add(node_of(operation, channel(operation.left)));
                value = value == kNone ? one : add(group.op, value, one);
            }
            if (value == kNone)
            {
                throw ConfigError("a condition has an empty group");
            }
            result = result == kNone ? value : add(condition.op, result, value);
        }
        return result;
    }

    constexpr void flatten()
    {
        for (const InputPin& pin : c_.inputs)
        {
            set_alias(pin.output, add(node_of(pin.operation, channel(input_voltage_name(pin.pin)))));
        }
        for (const OutputPin& pin : c_.outputs.pins)
        {
            const size_t result = flatten(pin.condition);
            set_alias(pin.condition.output, result == kNone ? channel(pin.input) : result);
        }
        for (const Condition& condition : c_.conditions)
        {
            set_alias(condition.output, flatten(condition));
        }
        for (const CanInput& input : c_.can_inputs.inputs)
        {
            if (input.data_size != 0)
            {
                const size_t source = channel(can_byte_channel(input.message.raw, input.offset.raw));
                set_alias(input.output, add(node_of(input.operation, source)));
            }
        }
        size_t transmit = flatten(c_.can_outputs.condition);
        if (transmit == kNone)
        {
            transmit = channel(c_.can_outputs.input);
        }
        if (transmit == kNone && c_.can_outputs.always_transmit)
        {
            transmit = channel("PDM.Constants.True");
        }
        set_alias(c_.can_outputs.condition.output, transmit);
        std::erase_if(nodes_, [](const Node& n) { return n.output == n.left; });
    }

    constexpr void number_operations()
    {
        if (nodes_.size() > layout::kLogicChannels)
        {
            throw ConfigError("too many operations: " + decimal::integer(nodes_.size()) + " of " +
                              decimal::integer(layout::kLogicChannels));
        }
        for (size_t i = 0; i < nodes_.size(); ++i)
        {
            Channel& c = channels_[nodes_[i].output];
            c.index = static_cast<uint16_t>(layout::kChLogic + i);
            c.mask = nodes_[i].op == Operator::Divide || nodes_[i].op == Operator::Counter ? 0xFF : 1;
        }
    }

    constexpr void check_channels() const
    {
        // These first: what has no value may only be following one of them.
        for (const Channel& c : channels_)
        {
            if (!c.generated && !c.defined)
            {
                throw ConfigError("channel \"" + c.name + "\" is not generated");
            }
        }
        for (const Channel& c : channels_)
        {
            if (c.generated)
            {
                continue;
            }
            const Channel& r = c.alias == kNone ? c : resolved(c.alias);
            if (r.index > layout::kChKeypadValid || r.mask == 0)
            {
                throw ConfigError("channel \"" + c.name + "\" has no value");
            }
        }
    }

    constexpr void check_limits() const
    {
        size_t alive = 0;
        for (const OutputPin& pin : c_.outputs.pins)
        {
            alive += pin.stay_alive ? 1 : 0;
            const uint32_t linked = pin.linked_output.raw;
            if (linked != 0 && std::ranges::none_of(c_.outputs.pins,
                                   [&](const OutputPin& other) { return other.pin + 1 == linked; }))
            {
                throw ConfigError("output pin " + decimal::integer(pin.pin + 1) + " is linked to pin " +
                                  decimal::integer(linked) + ", which is not configured");
            }
        }
        if (alive > 4)
        {
            throw ConfigError("more than 4 outputs are set to stay alive");
        }
        size_t leds = 0;
        for (const Keypad& keypad : c_.keypads)
        {
            for (const KeypadButton& button : keypad.buttons)
            {
                leds += static_cast<size_t>(
                    std::ranges::count_if(button.leds, [](const ChannelName& name) { return !name.empty(); }));
            }
        }
        if (leds > 120)
        {
            throw ConfigError("more than 120 keypad LED channels");
        }
    }

    // --- code --------------------------------------------------------------------

    constexpr routines::Source source(size_t id) const
    {
        if (id == kNone)
        {
            return {};
        }
        const Channel& c = resolved(id);
        return { .channel = c.index, .mask = c.mask, .failsafe = c.failsafe, .timeout_bit = timeout_bit(id) };
    }

    constexpr std::vector<uint8_t> routine(const Node& n, size_t number) const
    {
        using routines::Combine;
        using routines::Compare;
        const routines::Source left = source(n.left);
        const routines::Times times { .on = static_cast<uint16_t>(n.t_on.raw), .off = static_cast<uint16_t>(n.t_off.raw) };
        const uint8_t index = static_cast<uint8_t>(number); // below 200
        const uint16_t own = static_cast<uint16_t>(number + layout::kChLogic);
        const uint8_t k = static_cast<uint8_t>(n.k.raw);
        const uint8_t k_plus_1 = static_cast<uint8_t>(n.k.raw + 1);
        switch (n.op)
        {
        case Operator::IsTrue:
            return routines::compare(Compare::AtLeast, left, 1, times);
        case Operator::IsFalse:
            return routines::compare(Compare::Equal, left, 0, times);
        case Operator::Less:
            return routines::compare(Compare::Below, left, k, times);
        case Operator::Greater:
            return routines::compare(Compare::AtLeast, left, k_plus_1, times);
        case Operator::Equal:
            return routines::compare(Compare::Equal, left, k, times);
        case Operator::NotEqual:
            return routines::compare(Compare::NotEqual, left, k, times);
        case Operator::LessEqual:
        case Operator::GreaterEqual:
            break; // normalise() turned these into the two above
        case Operator::And:
            return routines::combine(Combine::And, left, source(n.right), times);
        case Operator::Or:
            return routines::combine(Combine::Or, left, source(n.right), times);
        case Operator::Xor:
            return routines::combine(Combine::Xor, left, source(n.right), times);
        case Operator::BitAnd:
            return routines::bit_and(left, k, times);
        case Operator::Toggle:
        {
            const routines::Overrides overrides { .on = source(n.override1), .off = source(n.override2) };
            const bool any = n.override1 != kNone || n.override2 != kNone;
            return routines::toggle(index, n.edge == Edge::Falling, left, any ? &overrides : nullptr);
        }
        case Operator::SetReset:
            return routines::set_reset(left, source(n.right), times);
        case Operator::Flash:
            return routines::flash(index, left, times);
        case Operator::Hysteresis:
            return routines::hysteresis(
                n.polarity == Polarity::ActiveHigh, left, k_plus_1, static_cast<uint8_t>(n.k2.raw), times);
        case Operator::Pulse:
            return routines::pulse(index, n.edge == Edge::Falling, left, times.on);
        case Operator::Divide:
        {
            const uint16_t first = left.channel;
            const uint16_t second = static_cast<uint16_t>(first + 1);
            return routines::divide(n.byte_swap ? second : first, n.byte_swap ? first : second, n.divide_mask, k, own);
        }
        case Operator::Counter:
            return routines::counter(index, own,
                { .up = left,
                    .up_falling = n.edge == Edge::Falling,
                    .up_wraps = n.wrap,
                    .down = source(n.right),
                    .down_falling = n.edge2 == Edge::Falling,
                    .down_wraps = n.wrap2,
                    .lowest = k,
                    .highest = static_cast<uint8_t>(n.k2.raw),
                    .override1 = source(n.override1),
                    .value1 = static_cast<uint8_t>(n.k3.raw),
                    .override2 = source(n.override2),
                    .value2 = static_cast<uint8_t>(n.k4.raw) });
        }
        throw ConfigError("unknown operator");
    }

    constexpr std::vector<uint8_t> generate_code()
    {
        std::vector<uint8_t> code;
        const auto append = [&](const std::vector<uint8_t>& routine) {
            code.insert(code.end(), routine.begin(), routine.end());
            // PDM Manager gives up with this much to spare.
            if (layout::kCompiledLogic - layout::kConfig + code.size() + 0x100 > layout::kConfigLimit)
            {
                throw ConfigError("the logic does not fit in the PDM");
            }
        };
        // Each length is what to step by BEFORE the call, so it is the previous
        // routine's. Past the last one is a routine that returns 0, and its
        // length stays 0: every channel from there on runs it.
        uint8_t previous = 0;
        for (size_t i = 0; i < nodes_.size(); ++i)
        {
            put8(layout::kLogicCodeLengths + i, previous);
            put8(layout::kLogicInvert + i, nodes_[i].invert ? 1 : 0);
            const std::vector<uint8_t> one = routine(nodes_[i], i);
            append(one);
            if (one.size() > 0xFF)
            {
                throw ConfigError("an operation's code is longer than the PDM can step over");
            }
            previous = static_cast<uint8_t>(one.size());
        }
        if (nodes_.size() < layout::kLogicChannels)
        {
            put8(layout::kLogicCodeLengths + nodes_.size(), previous);
            append(routines::unused());
        }
        for (const Keypad& keypad : c_.keypads)
        {
            if (!keypad.enabled)
            {
                continue;
            }
            put16(layout::kKeypads + layout::kKeypadBytes * keypad.index + 0x11, static_cast<uint16_t>(code.size()));
            std::vector<routines::Led> leds;
            for (const KeypadButton& button : keypad.buttons)
            {
                for (size_t colour = 0; colour < button.leds.size(); ++colour)
                {
                    if (!button.leds[colour].empty())
                    {
                        leds.push_back({ .source = source(channel(button.leds[colour])),
                            .number = static_cast<uint8_t>(button.index * 3 + colour) });
                    }
                }
            }
            append(routines::keypad(leds));
        }
        return code;
    }

    // --- tables ------------------------------------------------------------------

    constexpr void put8(size_t address, uint8_t value)
    {
        image_.at(address - layout::kConfig) = value;
    }
    constexpr void put16(size_t address, uint16_t value)
    {
        put8(address, static_cast<uint8_t>(value >> 8));
        put8(address + 1, static_cast<uint8_t>(value));
    }
    constexpr void put32(size_t address, uint32_t value)
    {
        put16(address, static_cast<uint16_t>(value >> 16));
        put16(address + 2, static_cast<uint16_t>(value));
    }

    // index hi, lo, mask
    constexpr void put_channel(size_t address, std::string_view name, uint8_t mask_of_none = 1)
    {
        const size_t id = channel(name);
        put16(address, id == kNone ? 0 : resolved(id).index);
        put8(address + 2, id == kNone ? mask_of_none : resolved(id).mask);
    }

    // The same, then the failsafe value and the message that has to be alive.
    constexpr void put_channel_failsafe(size_t address, size_t id)
    {
        const Channel& c = resolved(id);
        put16(address, c.index);
        put8(address + 2, c.mask);
        put8(address + 3, c.failsafe);
        put8(address + 4, c.timeout_mask == 0 ? 0x80 : c.timeout_mask);
    }

    // x 10 ms
    static constexpr uint8_t period(uint16_t rate_hz, uint16_t highest)
    {
        for (const int rate : { 1, 2, 5, 10, 20, 50 })
        {
            if (rate == rate_hz && rate <= highest)
            {
                return static_cast<uint8_t>(100 / rate);
            }
        }
        throw ConfigError("a CAN transfer rate is " + decimal::integer(rate_hz) + " Hz, not 1, 2, 5, 10, 20" +
                          (highest == 50 ? " or 50" : ""));
    }

    constexpr void fill_tables()
    {
        for (const InputPin& pin : c_.inputs)
        {
            const size_t id = channel(pin.output);
            put8(layout::kInputStateChannels + pin.pin, id == kNone ? 0 : static_cast<uint8_t>(resolved(id).index));
        }
        put8(layout::kInputCount, static_cast<uint8_t>(c_.inputs.size()));
        put_channel(layout::kCanTxEnableChannel, c_.can_outputs.condition.output);
        put_standard_messages();
        for (size_t i = 0; i < c_.can_outputs.messages.size(); ++i)
        {
            put_message(layout::kUserTxMsg0 + layout::kUserTxMsgBytes * i, c_.can_outputs.messages[i]);
        }
        put_can_inputs();
        for (const Keypad& keypad : c_.keypads)
        {
            put_keypad(keypad);
        }
        put16(layout::kUnknown225E, 15000);
        put_channel(layout::kFaultResetChannel, c_.outputs.master_retry);
        put_channel(layout::kOutputShedChannel, c_.outputs.master_shutdown);
        put32(layout::kCanFilter, filter_.value_or(0xFFFFFFFF));
        put32(layout::kCanFilter + 4, filter_mask_);
        for (const OutputPin& pin : c_.outputs.pins)
        {
            put_output(pin);
        }
    }

    constexpr void put_standard_messages()
    {
        const StandardMessages& s = c_.can_outputs.standard;
        const std::array<bool, 7> groups { s.input_state, s.output_current, s.output_load, s.output_voltage,
            s.output_state, s.input_voltage, s.device_info };
        uint8_t flags = 0;
        for (size_t i = 0; i < groups.size(); ++i)
        {
            flags = static_cast<uint8_t>(flags | ((groups[i] ? 1u : 0u) << i));
        }
        for (uint32_t i = 0; i < 6; ++i)
        {
            put32(layout::kStreamIdrs + 4 * i,
                flags == 0 ? kIdrDisabled
                           : identifier_registers(s.base.id.raw + i, s.base.type == CanIdType::Extended));
        }
        put8(layout::kStreamRate, flags == 0 ? 0 : period(s.rate_hz, 20));
        put8(layout::kStreamEnable, flags);
    }

    constexpr void put_message(size_t address, const CanMessage& message)
    {
        if (std::ranges::all_of(message.channels, [](const ChannelName& name) { return name.empty(); }))
        {
            return;
        }
        put8(address, period(message.rate_hz, 50));
        put32(address + 1, identifier_registers(message.id.id.raw, message.id.type == CanIdType::Extended));
        for (size_t i = 0; i < message.channels.size(); ++i)
        {
            if (!message.channels[i].empty())
            {
                put_channel_failsafe(address + 5 + 5 * i, channel(message.channels[i]));
            }
        }
    }

    // Widens the one acceptance filter to let an identifier through.
    constexpr void accept(uint32_t id, bool extended)
    {
        const uint32_t idr = identifier_registers(id, extended);
        uint32_t filter = filter_.value_or(idr);
        if (extended && !filter_extended_)
        {
            filter_extended_ = true;
            filter = (filter & 0xFFFF0000) | (idr & 0xFFFF);
        }
        filter_mask_ |= filter ^ idr;
        if (!extended)
        {
            filter_mask_ |= 0x70000;
        }
        filter_ = filter;
    }

    constexpr void put_can_inputs()
    {
        uint8_t enable = 0;
        for (const CanInput& input : c_.can_inputs.inputs)
        {
            enable = static_cast<uint8_t>(enable | (1u << input.message.raw));
        }
        for (size_t i = 0; i < c_.can_inputs.ids.size(); ++i)
        {
            const CanId& id = c_.can_inputs.ids[i];
            const bool extended = id.type == CanIdType::Extended;
            put32(layout::kCanRxDefs + 4 * i,
                id.type == CanIdType::Disabled ? kIdrDisabled : identifier_registers(id.id.raw, extended));
            if (id.type != CanIdType::Disabled)
            {
                accept(id.id.raw, extended);
            }
            put8(layout::kCanRxTimeouts + i, static_cast<uint8_t>(c_.can_inputs.timeouts[i].raw + 1));
        }
        put8(layout::kCanRxTimeoutEnable, enable);
    }

    constexpr void put_output(const OutputPin& pin)
    {
        const size_t address = layout::kOutputConfig + layout::kOutputConfigBytes * pin.pin;
        const bool high = pin.pin < layout::kHighCurrentOutputs;
        const size_t id = channel(pin.condition.empty() ? pin.input : pin.condition.output);
        if (id == kNone)
        {
            throw ConfigError("output pin " + decimal::integer(pin.pin + 1) + " is not configured");
        }
        const double amps = pin.max_current.value();
        // An undocumented setting of PDM Manager's, kept because its images have it.
        const bool slow = !high && amps == 10 && pin.retries.raw == 0 &&
                          decimal::fixed(pin.retry_delay.value(), 6) == "1234.000000";
        put_channel_failsafe(address, id);
        put16(address + layout::kOutI2tScaleHi,
            static_cast<uint16_t>(static_cast<uint32_t>(65536.0 / (amps / (high ? 0.5 : 0.2)))));
        put16(address + layout::kOutRetryDelayHi, static_cast<uint16_t>(pin.retry_delay.raw));
        put8(address + layout::kOutRetries, pin.always_retry ? 0xFF : static_cast<uint8_t>(pin.retries.raw));
        put16(address + layout::kOutRetries + 1, static_cast<uint16_t>((amps + 15.0) * (slow ? 13 : 10) / 16.0));
        put8(address + layout::kOutFlags,
            static_cast<uint8_t>((pin.master_shutdown ? 2 : 0) | (pin.stay_alive ? 1 : 0)));
        if (pin.pin == layout::kHighCurrentOutputs)
        {
            put8(layout::kOutput9Interlock, static_cast<uint8_t>(pin.linked_output.raw));
        }
    }

    constexpr void put_keypad(const Keypad& keypad)
    {
        const size_t address = layout::kKeypads + layout::kKeypadBytes * keypad.index;
        // IDR0 and IDR1, but little-endian: the firmware reads them back so.
        const auto put_id = [&](size_t offset, uint32_t id) {
            const uint32_t idr = (id << 13) | ((id & 0x7FF) >> 3);
            put8(address + offset, static_cast<uint8_t>(idr));
            put8(address + offset + 1, static_cast<uint8_t>(idr >> 8));
        };
        // Percent to a byte, halves to even.
        const auto level = [](const SteppedValue& percent) {
            const uint32_t scaled = percent.raw * 255;
            const uint32_t whole = scaled / 100;
            const uint32_t rest = scaled % 100;
            return static_cast<uint8_t>(whole + (rest > 50 || (rest == 50 && whole % 2 == 1) ? 1 : 0));
        };
        const uint32_t heartbeat = 0x700 + keypad.node.raw;
        put8(address, keypad.enabled ? 1 : 0);
        put8(address + 1, static_cast<uint8_t>(keypad.node.raw));
        put_id(2, heartbeat);
        put_id(4, keypad.buttons_address.raw);
        put_id(6, keypad.leds_address.raw);
        put_id(8, keypad.brightness_address.raw);
        put8(address + 10, level(keypad.brightness.brightness));
        put8(address + 11, level(keypad.brightness.backlight));
        put8(address + 12, level(keypad.alternate_brightness.brightness));
        put8(address + 13, level(keypad.alternate_brightness.backlight));
        put_channel(address + 14, keypad.alternate, 0);
        accept(keypad.buttons_address.raw, false);
        accept(heartbeat, false);
    }

    constexpr Compiled result()
    {
        Compiled out;
        out.type = c_.type;
        out.operations = nodes_.size();
        out.links_output_9 = image_[layout::kOutput9Interlock - layout::kConfig] != 0;
        out.problems = std::move(problems_);
        std::vector<size_t> order = named_;
        std::ranges::sort(order, [&](size_t a, size_t b) { return name_less(channels_[a].name, channels_[b].name); });
        for (const size_t id : order)
        {
            const Channel& c = resolved(id);
            out.channels.push_back({ .name = channels_[id].name,
                .index = c.index,
                .mask = c.mask,
                .step = c.step,
                .units = c.units,
                .decimals = c.decimals,
                .is_signed = c.is_signed });
        }
        out.image = std::move(image_);
        return out;
    }

    const Configuration& c_;
    std::vector<Channel> channels_;
    std::vector<size_t> named_; // by name, for channel()
    std::vector<size_t> generated_;
    std::vector<Node> nodes_;
    std::vector<uint8_t> image_;
    std::vector<std::string> problems_;
    std::optional<uint32_t> filter_;
    uint32_t filter_mask_ = 0;
    bool filter_extended_ = false;
};

// Outside the class because clang cannot evaluate a call to a nested class's member
// template from a body it parses before that class's.
constexpr Compiled Compiler::build()
{
    define_channels();
    ReferenceCollector collector(*this);
    schema::fields(collector, c_);
    check_limits();
    flatten();
    number_operations();
    check_channels();
    image_.assign(layout::kCompiledLogic - layout::kConfig, 0);
    // The code first: a keypad's record says where its routine is.
    std::vector<uint8_t> code = generate_code();
    fill_tables();
    image_.insert(image_.end(), code.begin(), code.end());
    const size_t total = image_.size() + 2;
    if (total > layout::kConfigLimit)
    {
        throw ConfigError("the logic does not fit in the PDM");
    }
    put16(layout::kConfig, layout::kConfigFormat);
    put16(layout::kConfig + 2, static_cast<uint16_t>(total));
    const uint16_t sum = crc::compute<crc::kCrc16CcittFalse>(image_);
    image_.push_back(static_cast<uint8_t>(sum >> 8));
    image_.push_back(static_cast<uint8_t>(sum));
    return result();
}

} // namespace detail

// Throws ConfigError if PDM Manager would not build it either.
constexpr Compiled compile(const Configuration& configuration)
{
    return detail::Compiler(configuration).build();
}

} // namespace pdm_config

#endif // PDM_CONFIG_COMPILER_H
