// SPDX-License-Identifier: GPL-3.0-or-later
//
// A PDM configuration, schema version 5: what is in a .pdm file, with PDM
// Manager's defaults as the member initialisers. pdm_file.h reads and writes it
// and compiler.h turns it into what the unit runs.
#ifndef PDM_CONFIG_MODEL_H
#define PDM_CONFIG_MODEL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pdm_config
{

// The values are the file's.
enum class PdmType : uint16_t
{
    Pdm15 = 0,
    Pdm16 = 1,
    Pdm30 = 2,
    Pdm32 = 3,
};

constexpr std::string_view to_string(PdmType type)
{
    switch (type)
    {
    case PdmType::Pdm15:
        return "PDM15";
    case PdmType::Pdm16:
        return "PDM16";
    case PdmType::Pdm30:
        return "PDM30";
    case PdmType::Pdm32:
        return "PDM32";
    }
    return "unknown model";
}

constexpr size_t output_count(PdmType type)
{
    switch (type)
    {
    case PdmType::Pdm15:
        return 15;
    case PdmType::Pdm16:
        return 16;
    case PdmType::Pdm30:
        return 30;
    case PdmType::Pdm32:
        return 32;
    }
    return 0;
}

enum class Operator : uint16_t
{
    IsTrue = 0,
    IsFalse = 1,
    Less = 2,
    Greater = 3,
    LessEqual = 4,
    GreaterEqual = 5,
    Equal = 6,
    NotEqual = 7,
    And = 8,
    Or = 9,
    BitAnd = 10,
    Toggle = 11,
    SetReset = 12,
    Flash = 13,
    Hysteresis = 14,
    Pulse = 15,
    Xor = 16,
    Divide = 17,
    Counter = 18,
};

enum class Edge : uint16_t
{
    Rising = 0,
    Falling = 1,
};

enum class Polarity : uint16_t
{
    ActiveLow = 0,
    ActiveHigh = 1,
};

enum class CanIdType : uint16_t
{
    Disabled = 0,
    Standard = 1,
    Extended = 2,
};

// A number the PDM holds as an integer: `raw` steps of `step` `units`.
struct SteppedValue
{
    uint32_t raw = 0;
    double step = 1.0;
    std::string units {};
    int decimals = 0;
    uint32_t reserved = 0; // bits of `raw` that are always 0

    constexpr double value() const
    {
        return raw * step;
    }
    constexpr bool operator==(const SteppedValue&) const = default;
};

// A channel is referred to by its name everywhere; empty is none. The {} on a
// member without a default is for -Wmissing-designated-field-initializers.
using ChannelName = std::string;

struct Operation
{
    ChannelName output {};
    ChannelName left {};
    Operator op = Operator::IsTrue;
    ChannelName right {};
    SteppedValue constant {};
    SteppedValue constant2 {};
    SteppedValue constant3 {};
    SteppedValue constant4 {};
    SteppedValue time_on { .step = 0.02, .units = "s", .decimals = 2 };
    SteppedValue time_off { .step = 0.02, .units = "s", .decimals = 2 };
    Polarity polarity = Polarity::ActiveLow;
    bool invert = false;
    Edge edge = Edge::Rising;
    Edge edge2 = Edge::Rising;
    bool byte_swap = false;
    SteppedValue divide_mask {};
    ChannelName override1 {};
    ChannelName override2 {};
    bool wrap = true;
    bool wrap2 = true;

    constexpr bool operator==(const Operation&) const = default;
};

struct OperationGroup
{
    std::vector<Operation> operations {};
    Operator op = Operator::And; // between the operations

    constexpr bool operator==(const OperationGroup&) const = default;
};

struct Condition
{
    ChannelName output {};
    std::vector<OperationGroup> groups {};
    Operator op = Operator::Or; // between the groups
    std::string comment {};

    constexpr bool empty() const
    {
        for (const OperationGroup& group : groups)
        {
            if (!group.operations.empty())
            {
                return false;
            }
        }
        return true;
    }
    constexpr bool operator==(const Condition&) const = default;
};

constexpr SteppedValue input_volts(uint32_t raw)
{
    return { .raw = raw, .step = 0.1978609, .units = "V", .decimals = 1 };
}

struct InputPin
{
    size_t pin = 0; // from 0
    Operation operation {
        .op = Operator::Hysteresis,
        .constant = input_volts(21),
        .constant2 = input_volts(18),
        .constant3 = input_volts(0),
        .constant4 = input_volts(0),
        .time_on = { .raw = 5, .step = 0.02, .units = "s", .decimals = 2 },
        .time_off = { .raw = 5, .step = 0.02, .units = "s", .decimals = 2 },
    };
    ChannelName output {};
    ChannelName voltage {};

    constexpr bool operator==(const InputPin&) const = default;
};

struct OutputPin
{
    size_t pin = 0; // from 0
    Polarity polarity = Polarity::ActiveLow;
    ChannelName input {};   // what drives it, if the condition is empty
    Condition condition {}; // its output names the pin
    SteppedValue max_current { .raw = 5, .units = "A" };
    SteppedValue retry_delay { .raw = 50, .step = 0.02, .units = "s", .decimals = 2 };
    SteppedValue retries {};
    bool always_retry = false;
    std::string comment {};
    SteppedValue linked_output {}; // from 1; 0 for none
    bool master_shutdown = false;
    bool stay_alive = false;

    constexpr bool operator==(const OutputPin&) const = default;
};

struct OutputPins
{
    std::vector<OutputPin> pins {};
    ChannelName master_retry {};
    ChannelName master_shutdown {};

    constexpr bool operator==(const OutputPins&) const = default;
};

struct CanId
{
    CanIdType type = CanIdType::Disabled;
    SteppedValue id { .reserved = 0xE0000000 };

    constexpr bool operator==(const CanId&) const = default;
};

struct CanInput
{
    ChannelName output {};
    SteppedValue message {};
    SteppedValue offset {};
    uint16_t data_size = 0; // 0: one byte, masked; else 16 bits through `operation`
    uint16_t byte_order = 0;
    SteppedValue mask { .raw = 255 };
    Operation operation { .op = Operator::Divide };
    bool has_timeout = false;
    SteppedValue timeout_value {};

    constexpr bool operator==(const CanInput&) const = default;
};

struct CanInputs
{
    std::vector<CanInput> inputs {};
    std::array<CanId, 7> ids = default_ids();
    std::array<SteppedValue, 7> timeouts = default_timeouts();

    static constexpr std::array<CanId, 7> default_ids()
    {
        std::array<CanId, 7> out;
        for (uint32_t i = 0; i < out.size(); ++i)
        {
            out[i].id.raw = 280 + i;
        }
        return out;
    }
    static constexpr std::array<SteppedValue, 7> default_timeouts()
    {
        std::array<SteppedValue, 7> out;
        out.fill({ .raw = 10, .step = 0.1, .units = "s", .decimals = 1 });
        return out;
    }
    constexpr bool operator==(const CanInputs&) const = default;
};

struct StandardMessages
{
    CanId base { .type = CanIdType::Standard, .id = { .raw = 1280, .reserved = 7 } };
    bool input_state = true;
    bool output_current = true;
    bool output_load = true;
    bool output_voltage = true;
    bool output_state = true;
    bool input_voltage = true;
    bool device_info = true;
    uint16_t rate_hz = 20;

    constexpr bool operator==(const StandardMessages&) const = default;
};

struct CanMessage
{
    CanId id { .type = CanIdType::Standard, .id = { .reserved = 0xE0000000 } };
    std::array<ChannelName, 8> channels {};
    uint16_t rate_hz = 50;

    constexpr bool operator==(const CanMessage&) const = default;
};

struct CanOutputs
{
    bool always_transmit = true;
    ChannelName input {};
    Condition condition { .output = "PDM.CAN Outputs.Active" };
    StandardMessages standard;
    std::array<CanMessage, 4> messages = default_messages();

    static constexpr std::array<CanMessage, 4> default_messages()
    {
        std::array<CanMessage, 4> out;
        for (uint32_t i = 0; i < out.size(); ++i)
        {
            out[i].id.id.raw = 1312 + i;
        }
        return out;
    }
    constexpr bool operator==(const CanOutputs&) const = default;
};

struct KeypadButton
{
    size_t index = 0;
    ChannelName button {};
    std::array<ChannelName, 3> leds {};

    constexpr bool operator==(const KeypadButton&) const = default;
};

struct LedBrightness
{
    SteppedValue brightness {};
    SteppedValue backlight {};

    constexpr bool operator==(const LedBrightness&) const = default;
};

constexpr LedBrightness percent(uint32_t both)
{
    return { { .raw = both, .units = "%" }, { .raw = both, .units = "%" } };
}

struct Keypad
{
    size_t index = 0;
    bool enabled = false;
    std::string name = "Keypad 1";
    uint16_t type = 0; // an index into kKeypadButtons
    SteppedValue node { .raw = 10 };
    SteppedValue buttons_address { .raw = 1286 };
    SteppedValue leds_address { .raw = 1287 };
    SteppedValue brightness_address { .raw = 1288 };
    LedBrightness brightness = percent(100);
    ChannelName alternate {};
    LedBrightness alternate_brightness = percent(5);
    std::vector<KeypadButton> buttons {};

    constexpr bool operator==(const Keypad&) const = default;
};

// The number of buttons of each keypad type.
inline constexpr std::array<size_t, 5> kKeypadButtons { 8, 8, 12, 15, 20 };

constexpr Keypad default_keypad(size_t index)
{
    const uint32_t i = static_cast<uint32_t>(index);
    Keypad out;
    out.index = index;
    out.name = "Keypad " + std::string(1, static_cast<char>('1' + i));
    out.node.raw += i;
    out.buttons_address.raw += 16 * i;
    out.leds_address.raw += 16 * i;
    out.brightness_address.raw += 16 * i;
    return out;
}

// What PDM Manager builds from an empty file.
struct Configuration
{
    SteppedValue serial_number {};
    std::vector<InputPin> inputs {};
    OutputPins outputs;
    std::vector<Condition> conditions {};
    CanInputs can_inputs;
    CanOutputs can_outputs;
    std::vector<Keypad> keypads = { default_keypad(0), default_keypad(1), default_keypad(2), default_keypad(3) };
    PdmType type = PdmType::Pdm32;
    std::string comment {};
    std::string name {};

    constexpr bool operator==(const Configuration&) const = default;
};

// The channel a 16-bit CAN input reads.
constexpr std::string can_byte_channel(uint32_t message, uint32_t byte)
{
    return "PDM.CAN Inputs.Message " + std::string(1, static_cast<char>('0' + message)) + ".Byte " +
           std::string(1, static_cast<char>('0' + byte));
}

// Channels that exist because an output does, named after it.
struct OutputChannel
{
    std::string_view field; // in the file
    std::string_view suffix;
};
inline constexpr std::array<OutputChannel, 8> kOutputChannels { {
    { "Active", ".Status.Active" },
    { "Current", ".Current" },
    { "Voltage", ".Voltage" },
    { "Load", ".Load" },
    { "Status", ".Status" },
    { "OverCurrent", ".Status.Over Current" },
    { "Fault", ".Status.Fault" },
    { "RetriesDone", ".Status.Retries Done" },
} };

} // namespace pdm_config

#endif // PDM_CONFIG_MODEL_H
