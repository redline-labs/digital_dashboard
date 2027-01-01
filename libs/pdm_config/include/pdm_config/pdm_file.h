// SPDX-License-Identifier: GPL-3.0-or-later
//
// .pdm files. Every value is an element whose tag is its type and whose ID
// attribute is its field name. Older schemas are upgraded while reading, a field
// that is missing takes its default, and writing gives byte for byte what PDM
// Manager saves, so that a file's history in git shows only real changes.
//
// The schema is written once, in the fields() functions: the reader, the writer
// and the compiler's search for channel references all walk them.
#ifndef PDM_CONFIG_PDM_FILE_H
#define PDM_CONFIG_PDM_FILE_H

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "pdm_config/decimal.h"
#include "pdm_config/error.h"
#include "pdm_config/model.h"
#include "pdm_config/xml.h"

namespace pdm_config
{

inline constexpr int kSchemaVersion = 5;

namespace schema
{

// What PDM Manager clamps a value to, in units, and how many bits it has.
struct Limits
{
    int bits = 8;
    double low = 0;
    double high = 1e12;
};

inline constexpr Limits k16Bits { .bits = 16 };
inline constexpr Limits kCanAddress { .bits = 16, .low = 1, .high = 2047 };
inline constexpr Limits kPercent { .low = 0, .high = 100 };
inline constexpr Limits kIdentifier { .bits = 29 };

template <class T, class U>
concept Of = std::same_as<std::remove_const_t<T>, U>;

// Where an operation stands. An input pin's has no left input: it is the pin.
enum class OperationRole
{
    InCondition,
    OfInputPin,
};

constexpr void fields(auto& v, Of<Operation> auto& o, OperationRole role)
{
    v.reference("Output", o.output);
    if (role == OperationRole::InCondition)
    {
        v.reference("LeftInput", o.left);
    }
    v.enumeration("Operator", "Operator", o.op, Operator::Counter);
    v.reference("RightInput", o.right);
    v.stepped("Constant", o.constant);
    v.stepped("Constant2", o.constant2);
    v.stepped("Constant3", o.constant3);
    v.stepped("Constant4", o.constant4);
    v.stepped("TimeOn", o.time_on, k16Bits);
    v.stepped("TimeOff", o.time_off, k16Bits);
    v.enumeration("Polarity", "Polarity", o.polarity, Polarity::ActiveHigh);
    v.boolean("InvertOutput", o.invert);
    v.enumeration("Edge", "Edge", o.edge, Edge::Falling);
    v.enumeration("Edge", "Edge2", o.edge2, Edge::Falling);
    v.boolean("ByteSwap", o.byte_swap);
    v.stepped("DivideMask", o.divide_mask, k16Bits);
    v.reference("Override", o.override1);
    v.reference("Override2", o.override2);
    v.boolean("WrapAround", o.wrap);
    v.boolean("WrapAround2", o.wrap2);
}

constexpr void fields(auto& v, Of<OperationGroup> auto& g)
{
    v.array("OperationGroupArray", "Operation", g.operations,
        [](auto& inner, auto& o) { fields(inner, o, OperationRole::InCondition); });
    v.enumeration("Operator", "Operator", g.op, Operator::Counter);
}

constexpr void fields(auto& v, Of<Condition> auto& c)
{
    v.reference("Output", c.output);
    v.array("ConditionArray", "OperationGroup", c.groups, [](auto& inner, auto& g) { fields(inner, g); });
    v.enumeration("Operator", "Operator", c.op, Operator::Counter);
    v.text("Comment", c.comment);
}

constexpr void fields(auto& v, Of<InputPin> auto& p)
{
    v.group("Operation", "Operation", [&] { fields(v, p.operation, OperationRole::OfInputPin); });
    v.reference("Output", p.output);
    v.reference("Voltage", p.voltage);
}

constexpr void fields(auto& v, Of<OutputPin> auto& p)
{
    v.enumeration("Polarity", "Polarity", p.polarity, Polarity::ActiveHigh);
    v.reference("Input", p.input);
    v.group("Condition", "Output", [&] { fields(v, p.condition); });
    for (const OutputChannel& channel : kOutputChannels)
    {
        v.derived_reference(channel.field,
            p.condition.output.empty() ? std::string() : p.condition.output + std::string(channel.suffix));
    }
    // The first 8 outputs are the 20 A ones.
    v.stepped("MaxCurrent", p.max_current,
        p.pin < 8 ? Limits { .bits = 8, .low = 5, .high = 25 } : Limits { .bits = 8, .low = 2, .high = 10 });
    v.stepped("RetryDelay", p.retry_delay, { .bits = 16, .low = 0.1 });
    v.stepped("NumRetries", p.retries, { .high = 254 });
    v.boolean("AlwaysRetry", p.always_retry);
    v.text("Comment", p.comment);
    v.stepped("LinkedOutput", p.linked_output);
    v.boolean("MasterShutdown", p.master_shutdown);
    v.boolean("StayAlive", p.stay_alive);
}

constexpr void fields(auto& v, Of<CanId> auto& c)
{
    v.enumeration("CANIdType", "Type", c.type, CanIdType::Extended);
    v.stepped("ID", c.id, kIdentifier);
}

constexpr void fields(auto& v, Of<CanInput> auto& c)
{
    v.reference("Output", c.output);
    v.stepped("MessageIndex", c.message, { .high = 6 });
    v.stepped("Offset", c.offset, { .high = 7 });
    v.integer("DataSize", "DataSize", c.data_size);
    v.integer("ByteOrder", "ByteOrder", c.byte_order);
    v.stepped("Mask", c.mask, { .low = 1, .high = 255 });
    v.group("Operation", "Operation", [&] { fields(v, c.operation, OperationRole::InCondition); });
    v.boolean("Timeout", c.has_timeout);
    v.stepped("TimeoutValue", c.timeout_value);
}

constexpr void fields(auto& v, Of<CanInputs> auto& c)
{
    v.array("CANInputsArray", "CANInput", c.inputs, [](auto& inner, auto& i) { fields(inner, i); });
    for (size_t i = 0; i < c.ids.size(); ++i)
    {
        v.group("CANId", "Message " + decimal::integer(i) + " Id", [&] { fields(v, c.ids[i]); });
    }
    for (size_t i = 0; i < c.timeouts.size(); ++i)
    {
        v.stepped("Message " + decimal::integer(i) + " Timeout", c.timeouts[i], { .low = 0.1, .high = 25 });
    }
}

constexpr void fields(auto& v, Of<StandardMessages> auto& s)
{
    v.group("CANId", "BaseAddress", [&] { fields(v, s.base); });
    v.boolean("InputState", s.input_state);
    v.boolean("OutputCurrent", s.output_current);
    v.boolean("OutputLoad", s.output_load);
    v.boolean("OutputVoltage", s.output_voltage);
    v.boolean("OutputState", s.output_state);
    v.boolean("InputVoltage", s.input_voltage);
    v.boolean("DeviceInfo", s.device_info);
    v.integer("Frequency", "TransferRate", s.rate_hz);
}

constexpr void fields(auto& v, Of<CanMessage> auto& m)
{
    v.group("CANId", "Message Id", [&] { fields(v, m.id); });
    for (size_t i = 0; i < m.channels.size(); ++i)
    {
        v.reference("Channel" + decimal::integer(i), m.channels[i]);
    }
    v.integer("Frequency", "TransferRate", m.rate_hz);
}

constexpr void fields(auto& v, Of<CanOutputs> auto& c)
{
    v.boolean("AlwaysTransmit", c.always_transmit);
    v.reference("Input", c.input);
    v.group("Condition", "Condition", [&] { fields(v, c.condition); });
    v.group("StandardMessages", "StandardMessages", [&] { fields(v, c.standard); });
    for (size_t i = 0; i < c.messages.size(); ++i)
    {
        v.group("CANMessage", "Message" + decimal::integer(i), [&] { fields(v, c.messages[i]); });
    }
}

constexpr void fields(auto& v, Of<LedBrightness> auto& b)
{
    v.stepped("Brightness", b.brightness, kPercent);
    v.stepped("Backlight", b.backlight, kPercent);
}

constexpr void fields(auto& v, Of<KeypadButton> auto& b)
{
    v.reference("ButtonChannel", b.button);
    for (size_t i = 0; i < b.leds.size(); ++i)
    {
        v.reference("LED" + decimal::integer(i + 1) + "Channel", b.leds[i]);
    }
}

constexpr void fields(auto& v, Of<Keypad> auto& k)
{
    v.boolean("Enabled", k.enabled);
    v.text("KeypadName", k.name);
    v.integer("KeypadType", "KeypadType", k.type);
    v.stepped("NodeID", k.node, { .low = 1, .high = 127 });
    v.stepped("ButtonsAddress", k.buttons_address, kCanAddress);
    v.stepped("LEDsAddress", k.leds_address, kCanAddress);
    v.stepped("BrightnessAddress", k.brightness_address, kCanAddress);
    v.group("LEDBrightness", "Brightness", [&] { fields(v, k.brightness); });
    v.reference("AlternateChannel", k.alternate);
    v.group("LEDBrightness", "AlternateBrightness", [&] { fields(v, k.alternate_brightness); });
    v.indexed_array("KeypadArray", "KeypadButton", "Index", &KeypadButton::index, k.buttons,
        [](auto& inner, auto& b) { fields(inner, b); });
}

constexpr void fields(auto& v, Of<Configuration> auto& c)
{
    v.stepped("SerialNumber", c.serial_number, k16Bits);
    v.group("StaticChannels", "StaticChannels", [&] {
        // Nothing a unit or this library reads, but PDM Manager writes them.
        v.empty("StaticChannelsArray", "InputADCArray");
        v.empty("StaticChannelsArray", "CANInputArray");
        v.empty("StaticChannelsArray", "KeypadTimeoutArray");
    });
    v.group("InputPins", "InputPins", [&] {
        v.indexed_array("InputPinsArray", "InputPin", "PinIndex", &InputPin::pin, c.inputs,
            [](auto& inner, auto& p) { fields(inner, p); });
    });
    v.group("OutputPins", "OutputPins", [&] {
        v.indexed_array("OutputPinsArray", "OutputPin", "PinIndex", &OutputPin::pin, c.outputs.pins,
            [](auto& inner, auto& p) { fields(inner, p); });
        v.reference("MasterRetry", c.outputs.master_retry);
        v.reference("MasterShutdown", c.outputs.master_shutdown);
    });
    v.group("Conditions", "Conditions", [&] {
        v.array("ConditionsArray", "Condition", c.conditions, [](auto& inner, auto& i) { fields(inner, i); });
    });
    v.group("CANInputs", "CANInputs", [&] { fields(v, c.can_inputs); });
    v.group("CANOutputs", "CANOutputs", [&] { fields(v, c.can_outputs); });
    v.group("Keypads", "Keypads", [&] {
        v.indexed_array("KeypadsArray", "Keypad", "Index", &Keypad::index, c.keypads,
            [](auto& inner, auto& k) { fields(inner, k); });
    });
    v.enumeration("PDMType", "PDMType", c.type, PdmType::Pdm32);
    v.text("Comment", c.comment);
    v.text("ConfigName", c.name);
}

// --- reading -----------------------------------------------------------------

constexpr double number(const xml::Element& element, std::string_view attribute)
{
    const std::string* text = element.attribute(attribute);
    const std::optional<double> value = text == nullptr ? std::nullopt : decimal::parse(*text);
    if (!value)
    {
        const std::string* id = element.attribute("ID");
        xml::fail(element.line, (id != nullptr ? *id : element.tag) + ": " + std::string(attribute) +
                                    (text == nullptr ? " is missing" : " is not a number: \"" + *text + "\""));
    }
    return *value;
}

constexpr uint32_t whole(const xml::Element& element, std::string_view attribute, uint32_t highest)
{
    const double value = number(element, attribute);
    if (!(value >= 0 && value < highest + 1.0))
    {
        xml::fail(element.line, std::string(attribute) + " is out of range: " + *element.attribute(attribute));
    }
    return static_cast<uint32_t>(value);
}

// The last child with this ID, or nothing.
constexpr const xml::Element* find(const xml::Element* parent, std::string_view id)
{
    const xml::Element* found = nullptr;
    if (parent != nullptr)
    {
        for (const xml::Element& child : parent->children)
        {
            const std::string* name = child.attribute("ID");
            if (name != nullptr && *name == id)
            {
                found = &child;
            }
        }
    }
    return found;
}

// Overwrites a default with whatever the element has.
class Reader
{
public:
    constexpr explicit Reader(const xml::Element& root) : at_(&root)
    {
    }

    constexpr void reference(std::string_view id, std::string& out) const
    {
        if (const xml::Element* e = find(at_, id))
        {
            const std::string* value = e->attribute("Value");
            if (value != nullptr)
            {
                out = *value;
            }
        }
    }

    constexpr void derived_reference(std::string_view, const std::string&) const
    {
    }
    constexpr void empty(std::string_view, std::string_view) const
    {
    }

    constexpr void integer(std::string_view, std::string_view id, uint16_t& out) const
    {
        if (const xml::Element* e = find(at_, id))
        {
            out = static_cast<uint16_t>(whole(*e, "Value", 0xFFFF));
        }
    }

    template <class E>
    constexpr void enumeration(std::string_view, std::string_view id, E& out, E highest) const
    {
        if (const xml::Element* e = find(at_, id))
        {
            out = static_cast<E>(whole(*e, "Value", std::to_underlying(highest)));
        }
    }

    constexpr void boolean(std::string_view id, bool& out) const
    {
        if (const xml::Element* e = find(at_, id))
        {
            out = number(*e, "Value") != 0;
        }
    }

    constexpr void text(std::string_view id, std::string& out) const
    {
        if (const xml::Element* e = find(at_, id))
        {
            constexpr std::string_view kSpace = " \t\r\n\v\f";
            const size_t first = e->text.find_first_not_of(kSpace);
            out = first == std::string::npos ? "" : e->text.substr(first, e->text.find_last_not_of(kSpace) - first + 1);
        }
    }

    constexpr void stepped(std::string_view id, SteppedValue& out, Limits limits = {}) const
    {
        const xml::Element* e = find(at_, id);
        if (e == nullptr)
        {
            return;
        }
        double value = out.value();
        if (e->attribute("Value") != nullptr)
        {
            value = number(*e, "Value");
        }
        if (e->attribute("StepSize") != nullptr)
        {
            out.step = number(*e, "StepSize");
            if (!(out.step >= 1e-9 && out.step <= 1e6))
            {
                xml::fail(e->line, std::string(id) + ": StepSize is out of range");
            }
        }
        if (const std::string* units = e->attribute("Units"))
        {
            out.units = *units;
        }
        if (e->attribute("ReservedBits") != nullptr)
        {
            out.reserved = whole(*e, "ReservedBits", 0xFFFFFFFF);
        }
        if (e->attribute("DecimalPlaces") != nullptr)
        {
            out.decimals = static_cast<int>(whole(*e, "DecimalPlaces", 6));
        }
        const uint32_t top = (uint32_t { 1 } << limits.bits) - 1;
        value = std::min({ std::max(value, limits.low), limits.high, top * out.step });
        out.raw = static_cast<uint32_t>(value / out.step + 0.5) & top & ~out.reserved;
    }

    constexpr void group(std::string_view, std::string_view id, const auto& inside)
    {
        const xml::Element* outer = std::exchange(at_, find(at_, id));
        inside();
        at_ = outer;
    }

    template <class T>
    constexpr void array(std::string_view, std::string_view tag, std::vector<T>& out, const auto& each) const
    {
        items(tag, out, [&](const xml::Element& e, T& item) {
            Reader inner(e);
            each(inner, item);
        });
    }

    template <class T>
    constexpr void indexed_array(std::string_view, std::string_view tag, std::string_view key, size_t T::*index,
        std::vector<T>& out, const auto& each) const
    {
        items(tag, out, [&](const xml::Element& e, T& item) {
            item.*index = whole(e, key, 255);
            Reader inner(e);
            each(inner, item);
        });
    }

private:
    template <class T>
    constexpr void items(std::string_view tag, std::vector<T>& out, const auto& read) const
    {
        const xml::Element* e = find(at_, "Array");
        if (e == nullptr)
        {
            return;
        }
        out.clear();
        for (const xml::Element& child : e->children)
        {
            if (child.tag == tag)
            {
                out.emplace_back();
                read(child, out.back());
            }
        }
    }

    const xml::Element* at_; // nothing: all of it takes its defaults
};

// --- older schemas -------------------------------------------------------------
//
// The rules of the pdm_config_v1tov2.xsl ... v4tov5.xsl inside PDM Manager.
// Only what differs from a default has to be spelled out.

constexpr xml::Element field(std::string_view tag, std::string_view id, std::string value)
{
    xml::Element out;
    out.tag = std::string(tag);
    out.set("ID", std::string(id));
    out.set("Value", std::move(value));
    return out;
}

constexpr xml::Element can_id_field(std::string_view id, std::string value, size_t line)
{
    xml::Element out;
    out.tag = "CANId";
    out.line = line;
    out.set("ID", std::string(id));
    out.children = { field("CANIdType", "Type", "1"), field("SteppedValue", "ID", std::move(value)) };
    out.children[1].line = line;
    return out;
}

constexpr void each_child(xml::Element& parent, std::string_view tag, const auto& visit)
{
    for (xml::Element& child : parent.children)
    {
        if (child.tag == tag)
        {
            visit(child);
        }
    }
}

// Takes the child with this ID out of its parent.
constexpr std::optional<xml::Element> take(xml::Element& parent, std::string_view id)
{
    const xml::Element* found = find(&parent, id);
    if (found == nullptr)
    {
        return std::nullopt;
    }
    xml::Element out = *found;
    parent.children.erase(parent.children.begin() + (found - parent.children.data()));
    return out;
}

constexpr void upgrade_1_to_2(xml::Element& root)
{
    each_child(root, "CANInputs", [](xml::Element& inputs) {
        if (const auto base = take(inputs, "BaseAddress"))
        {
            const double first = number(*base, "Value");
            for (size_t i = 0; i < 4; ++i)
            {
                inputs.children.push_back(can_id_field("Message " + decimal::integer(i) + " Id",
                    decimal::exponential(first + static_cast<double>(i)), base->line));
            }
        }
        each_child(inputs, "CANInputsArray", [](xml::Element& array) {
            each_child(array, "CANInput", [](xml::Element& input) {
                if (const auto offset = take(input, "Offset"))
                {
                    // One offset counted through all the messages.
                    const uint32_t at = whole(*offset, "Value", 255);
                    input.children.push_back(field("SteppedValue", "MessageIndex", decimal::integer(at / 8)));
                    input.children.push_back(field("SteppedValue", "Offset", decimal::integer(at % 8)));
                }
            });
        });
    });
    each_child(root, "CANOutputs", [](xml::Element& outputs) {
        each_child(outputs, "CANMessage", [](xml::Element& message) {
            if (const auto address = take(message, "Address"))
            {
                message.children.push_back(
                    can_id_field("Message Id", decimal::exponential(number(*address, "Value")), address->line));
            }
        });
    });
}

constexpr void upgrade_2_to_3(xml::Element& root)
{
    // Keypads and buttons counted from 1, and there were two keypads.
    const auto from_zero = [](xml::Element& e, std::string_view old) {
        const uint32_t n = whole(e, old, 255);
        if (n == 0)
        {
            xml::fail(e.line, std::string(old) + " counts from 1 in this version");
        }
        e.set("Index", decimal::integer(n - 1));
    };
    each_child(root, "Keypads", [&](xml::Element& keypads) {
        each_child(keypads, "KeypadsArray", [&](xml::Element& array) {
            each_child(array, "Keypad", [&](xml::Element& keypad) {
                from_zero(keypad, "Index");
                each_child(keypad, "KeypadArray", [&](xml::Element& buttons) {
                    each_child(buttons, "KeypadButton", [&](xml::Element& button) { from_zero(button, "Number"); });
                });
            });
            for (const size_t index : { size_t { 2 }, size_t { 3 } })
            {
                const Keypad k = default_keypad(index);
                xml::Element added;
                added.tag = "Keypad";
                added.set("Index", decimal::integer(index));
                added.children = {
                    field("Text", "KeypadName", ""),
                    field("SteppedValue", "NodeID", decimal::integer(k.node.raw)),
                    field("SteppedValue", "ButtonsAddress", decimal::integer(k.buttons_address.raw)),
                    field("SteppedValue", "LEDsAddress", decimal::integer(k.leds_address.raw)),
                    field("SteppedValue", "BrightnessAddress", decimal::integer(k.brightness_address.raw)),
                };
                added.children[0].text = k.name;
                array.children.push_back(std::move(added));
            }
        });
    });
}

constexpr void upgrade_4_to_5(xml::Element& root)
{
    each_child(root, "CANOutputs", [](xml::Element& outputs) {
        each_child(outputs, "StandardMessages", [](xml::Element& messages) {
            const xml::Element* base = find(&messages, "BaseAddress");
            if (base != nullptr && base->tag == "SteppedValue")
            {
                const xml::Element old = *take(messages, "BaseAddress");
                messages.children.push_back(
                    can_id_field("BaseAddress", decimal::exponential(number(old, "Value")), old.line));
            }
            // The rate was fixed, and the device information message new.
            std::erase_if(messages.children, [](const xml::Element& e) { return e.tag == "Frequency"; });
            messages.children.push_back(field("Bool", "DeviceInfo", "0"));
        });
    });
}

constexpr void upgrade(xml::Element& root)
{
    const uint32_t version = root.attribute("Version") == nullptr ? 1 : whole(root, "Version", 1000);
    if (version == 0 || version > kSchemaVersion)
    {
        throw ConfigError("schema version " + decimal::integer(version) + " is not one of 1 to " +
                          decimal::integer(kSchemaVersion));
    }
    if (version <= 1)
    {
        upgrade_1_to_2(root);
    }
    if (version <= 2)
    {
        upgrade_2_to_3(root);
    }
    // 3 to 4 changed nothing but what an old PDM Manager would open.
    if (version <= 4)
    {
        upgrade_4_to_5(root);
    }
}

// --- writing -----------------------------------------------------------------

class Writer
{
public:
    constexpr void reference(std::string_view id, const std::string& value)
    {
        leaf("ChannelReference", id, value);
    }
    constexpr void derived_reference(std::string_view id, const std::string& value)
    {
        reference(id, value);
    }
    constexpr void empty(std::string_view tag, std::string_view id)
    {
        line("<" + std::string(tag) + " ID=\"" + std::string(id) + "\"/>");
    }
    constexpr void integer(std::string_view tag, std::string_view id, uint16_t value)
    {
        leaf(tag, id, decimal::integer(value));
    }
    template <class E>
    constexpr void enumeration(std::string_view tag, std::string_view id, E value, E)
    {
        leaf(tag, id, decimal::integer(std::to_underlying(value)));
    }
    constexpr void boolean(std::string_view id, bool value)
    {
        leaf("Bool", id, value ? "1" : "0");
    }

    constexpr void text(std::string_view id, const std::string& value)
    {
        if (value.empty())
        {
            empty("Text", id);
            return;
        }
        line("<Text ID=\"" + std::string(id) + "\">");
        out += "<![CDATA[";
        for (std::string_view rest = value;;)
        {
            // "]]>" would end the section, so it is split between two.
            const size_t end = rest.find("]]>");
            out += rest.substr(0, end == std::string_view::npos ? end : end + 2);
            if (end == std::string_view::npos)
            {
                break;
            }
            out += "]]><![CDATA[";
            rest.remove_prefix(end + 2);
        }
        out += "]]>\n";
        line("</Text>");
    }

    constexpr void stepped(std::string_view id, const SteppedValue& v, Limits = {})
    {
        line("<SteppedValue ID=\"" + std::string(id) + "\" Value=\"" + decimal::exponential(v.value()) +
             "\" StepSize=\"" + decimal::exponential(v.step) + "\" Units=\"" + xml::escape(v.units) +
             "\" ReservedBits=\"" + decimal::integer(v.reserved) + "\" DecimalPlaces=\"" + decimal::integer(static_cast<uint64_t>(v.decimals)) +
             "\"/>");
    }

    constexpr void group(std::string_view tag, std::string_view id, const auto& inside)
    {
        open(tag, "ID", id);
        inside();
        close(tag);
    }

    template <class T>
    constexpr void array(std::string_view tag, std::string_view item, const std::vector<T>& values, const auto& each)
    {
        items(tag, values, [&](const T& value) {
            line("<" + std::string(item) + ">");
            ++depth_;
            each(*this, value);
            close(item);
        });
    }

    template <class T>
    constexpr void indexed_array(std::string_view tag, std::string_view item, std::string_view key, size_t T::*index,
        const std::vector<T>& values, const auto& each)
    {
        items(tag, values, [&](const T& value) {
            open(item, key, decimal::integer(value.*index));
            each(*this, value);
            close(item);
        });
    }

    constexpr void line(std::string_view text)
    {
        out.append(depth_, ' ');
        out += text;
        out += '\n';
    }
    constexpr void open(std::string_view tag, std::string_view key, std::string_view value)
    {
        line("<" + std::string(tag) + " " + std::string(key) + "=\"" + std::string(value) + "\">");
        ++depth_;
    }
    constexpr void close(std::string_view tag)
    {
        --depth_;
        line("</" + std::string(tag) + ">");
    }
    constexpr void indent()
    {
        ++depth_;
    }

    std::string out;

private:
    constexpr void leaf(std::string_view tag, std::string_view id, std::string_view value)
    {
        line("<" + std::string(tag) + " ID=\"" + std::string(id) + "\" Value=\"" + xml::escape(value) + "\"/>");
    }

    template <class T>
    constexpr void items(std::string_view tag, const std::vector<T>& values, const auto& write)
    {
        if (values.empty())
        {
            empty(tag, "Array");
            return;
        }
        open(tag, "ID", "Array");
        for (const T& value : values)
        {
            write(value);
        }
        close(tag);
    }

    size_t depth_ = 0;
};

} // namespace schema

// Throws ConfigError, with the line, if `text` is not a configuration.
constexpr Configuration parse_pdm(std::string_view text)
{
    xml::Element root = xml::parse(text);
    const std::string* id = root.attribute("ID");
    if (root.tag != "Container" || id == nullptr || *id != "UserConfiguration")
    {
        throw ConfigError("not a PDM configuration");
    }
    schema::upgrade(root);

    Configuration out;
    schema::Reader reader(root);
    schema::fields(reader, out);

    for (CanInput& input : out.can_inputs.inputs)
    {
        if (input.data_size != 0)
        {
            input.operation.left = can_byte_channel(input.message.raw, input.offset.raw);
        }
    }
    for (Keypad& keypad : out.keypads)
    {
        if (keypad.type >= kKeypadButtons.size())
        {
            throw ConfigError("unknown keypad type " + decimal::integer(keypad.type));
        }
        // PDM Manager keeps the buttons of a larger type that was selected once.
        std::erase_if(
            keypad.buttons, [&](const KeypadButton& b) { return b.index >= kKeypadButtons[keypad.type]; });
    }
    return out;
}

// The file as PDM Manager saves it.
constexpr std::string write_pdm(const Configuration& configuration)
{
    schema::Writer writer;
    writer.line("<?xml version=\"1.0\"?>");
    // The locale is who saved the file; PDM Manager ignores it.
    writer.line("<Container Locale=\"English_United States.1252\" DefaultLocale=\"C\" ID=\"UserConfiguration\" "
                "Version=\"" +
                decimal::integer(kSchemaVersion) + "\">");
    writer.indent();
    schema::fields(writer, configuration);
    writer.close("Container");
    return writer.out;
}

} // namespace pdm_config

#endif // PDM_CONFIG_PDM_FILE_H
