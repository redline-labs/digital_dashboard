// The compiler's own rules. Whether the bytes are PDM Manager's is test_pdm_manager.cpp.
#include <string>

#include "mctest/test.h"
#include "pdm_config/compiler.h"
#include "pdm_config/current_cal.h"
#include "pdm_config/image.h"

using namespace pdm_config;

namespace
{

Operation compare(std::string left, Operator op, uint32_t k = 0)
{
    return { .left = std::move(left), .op = op, .constant = { .raw = k } };
}
Condition named(std::string name, std::vector<Operation> operations, Operator inner = Operator::And)
{
    return { .output = std::move(name), .groups = { { .operations = std::move(operations), .op = inner } } };
}

std::string error_of(const Configuration& c)
{
    try
    {
        (void)compile(c);
    }
    catch (const ConfigError& e)
    {
        return e.what();
    }
    return "";
}

const NamedChannel& channel(const Compiled& compiled, std::string_view name)
{
    for (const NamedChannel& c : compiled.channels)
    {
        if (c.name == name)
        {
            return c;
        }
    }
    throw std::runtime_error("no channel " + std::string(name));
}

uint8_t byte(const Compiled& compiled, size_t address)
{
    return compiled.image.at(address - layout::kConfig);
}

// What a PDM32 holds after "new configuration" in PDM Manager, built by the C++
// compiler: 1187 bytes, and the CRC read back from a real unit.
constexpr bool empty_configuration_is_the_units()
{
    const Compiled compiled = compile(Configuration {});
    return compiled.image.size() == 1187 && split_image(compiled.image).stored.empty() &&
           compiled.image[1185] == 0x40 && compiled.image[1186] == 0xb1;
}
static_assert(empty_configuration_is_the_units());

// A limit, a masked read and a comparison, as PDM Manager emits them.
static_assert(routines::compare(routines::Compare::AtLeast, { .channel = 0x0D1, .mask = 0xFF }, 22, { .on = 5, .off = 260 }) ==
              std::vector<uint8_t> { 0xA5, 0x01, 0x27, 0x05, 0x45, 0x01, 0x04, 0x20, 0x03, 0x45, 0x00, 0x05, 0x35, 0x42, 0x0F,
                  0x48, 0x04, 0xA6, 0x00, 0x20, 0x07, 0x55, 0x40, 0xD6, 0x00, 0xD1, 0xA4, 0xFF, 0xB7, 0x49, 0xA1, 0x16, 0x25,
                  0x03, 0xA6, 0x01, 0x81, 0x4F, 0x81 });

} // namespace

TEST(compiler_shares_equal_operations)
{
    Configuration c;
    c.conditions.push_back(named("A", { compare("PDM.Temperature", Operator::Greater, 90) }));
    c.conditions.push_back(named("B", { compare("PDM.Temperature", Operator::Greater, 90) }));
    c.conditions.push_back(named("C", { compare("PDM.Temperature", Operator::GreaterEqual, 91) }));
    const Compiled compiled = compile(c);
    CHECK_EQ(compiled.operations, 1); // >= 91 is > 90
    CHECK_EQ(channel(compiled, "A").index, layout::kChLogic);
    CHECK_EQ(channel(compiled, "C").index, layout::kChLogic);
}

TEST(compiler_orders_a_symmetric_pair)
{
    Configuration c;
    c.conditions.push_back(named("X", { compare("PDM.Global Error", Operator::IsTrue), compare("PDM.Constants.True", Operator::IsTrue) }));
    c.conditions.push_back(named("Y", { compare("PDM.Constants.True", Operator::IsTrue), compare("PDM.Global Error", Operator::IsTrue) }));
    CHECK_EQ(compile(c).operations, 1);
}

TEST(compiler_needs_no_operation_for_a_plain_channel)
{
    Configuration c;
    c.conditions.push_back(named("A", { compare("PDM.Global Error", Operator::IsTrue) }));
    const Compiled compiled = compile(c);
    CHECK_EQ(compiled.operations, 0);
    CHECK_EQ(channel(compiled, "A").index, layout::kChAnyFault);

    // Unless a CAN message that can go missing carries it: then the failsafe
    // value has to be looked at.
    c.can_inputs.inputs.push_back({ .output = "Remote", .message = { .raw = 3 }, .mask = { .raw = 1 }, .has_timeout = true });
    c.conditions[0].groups[0].operations[0].left = "Remote";
    CHECK_EQ(compile(c).operations, 1);
}

TEST(compiler_sorts_names_by_utf16)
{
    // U+1F600 is above U+FF01, but its surrogates are below.
    CHECK(detail::name_less("\xF0\x9F\x98\x80", "\xEF\xBC\x81"));
    CHECK(!detail::name_less("\xEF\xBC\x81", "\xF0\x9F\x98\x80"));
    CHECK(detail::name_less("a", "ab"));
    CHECK(detail::name_less("Z", "a"));
    CHECK(!detail::name_less("a", "a"));
}

TEST(compiler_reports_comparisons_with_full_scale)
{
    for (const auto& [op, k, problems] : { std::tuple { Operator::Greater, 255u, 1u }, std::tuple { Operator::LessEqual, 255u, 1u },
             std::tuple { Operator::Greater, 254u, 0u }, std::tuple { Operator::Less, 255u, 0u },
             std::tuple { Operator::GreaterEqual, 255u, 0u }, std::tuple { Operator::GreaterEqual, 0u, 0u },
             std::tuple { Operator::Hysteresis, 255u, 1u } })
    {
        Configuration c;
        c.conditions.push_back(named("A", { compare("PDM.Temperature", op, k) }));
        c.conditions.push_back(named("B", { compare("PDM.Temperature", op, k) }));
        CHECK_EQ(compile(c).problems.size(), problems);
    }
}

TEST(compiler_refuses_bad_channels)
{
    Configuration c;
    c.conditions.push_back(named("A", { compare("Nobody", Operator::IsTrue) }));
    CHECK_EQ(error_of(c), "channel \"Nobody\" is not generated");

    c.conditions[0].groups[0].operations[0].left.clear();
    CHECK_EQ(error_of(c), "an operation (= true) has no input channel");
    c.conditions[0].groups[0].operations[0] = compare("PDM.Temperature", Operator::SetReset);
    CHECK_EQ(error_of(c), "an operation (set-reset) has no second channel");

    c.conditions = { named("A", { compare("PDM.Global Error", Operator::IsTrue) }), named("A", {}) };
    CHECK_EQ(error_of(c), "channel \"A\" is generated twice");

    c.conditions = { { .output = "A" } };
    CHECK_EQ(error_of(c), "channel \"A\" has no value");

    // Two outputs that follow each other have no value either.
    c.conditions.clear();
    c.outputs.pins = { { .pin = 0, .input = "Y", .condition = { .output = "X" } },
        { .pin = 1, .input = "X", .condition = { .output = "Y" } } };
    CHECK(error_of(c).contains("has no value"));

    c.outputs.pins = { { .pin = 0, .condition = { .output = "" } } };
    CHECK_EQ(error_of(c), "output pin 1 is not configured");

    c.outputs.pins.clear();
    c.conditions.push_back({ .output = "A", .groups = { {}, { .operations = { compare("PDM.Global Error", Operator::IsTrue) } } } });
    CHECK_EQ(error_of(c), "a condition has an empty group");
}

TEST(compiler_refuses_pins_a_model_has_not_got)
{
    Configuration c;
    for (const auto& [type, outputs] : { std::pair { PdmType::Pdm15, 15u }, std::pair { PdmType::Pdm16, 16u },
             std::pair { PdmType::Pdm30, 30u }, std::pair { PdmType::Pdm32, 32u } })
    {
        c.type = type;
        c.outputs.pins = { { .pin = outputs - 1, .input = "PDM.Constants.True", .condition = { .output = "Last" } } };
        CHECK_EQ(error_of(c), "");
        c.outputs.pins[0].pin = outputs;
        CHECK_EQ(error_of(c), "output pin " + std::to_string(outputs + 1) + " does not exist on a " + std::string(to_string(type)));
    }
    c.outputs.pins.clear();
    c.inputs = { { .pin = 23 } };
    CHECK_EQ(error_of(c), "input pin 24 does not exist");
    c.inputs = { { .pin = 4 }, { .pin = 4 } };
    CHECK_EQ(error_of(c), "input pin 5 is configured twice");
    c.inputs.clear();
    c.keypads[1].index = 4;
    CHECK_EQ(error_of(c), "keypad 5 does not exist");
}

TEST(compiler_refuses_too_much)
{
    Configuration c;
    for (size_t i = 0; i < 5; ++i)
    {
        c.outputs.pins.push_back({ .pin = i, .input = "PDM.Constants.True", .condition = { .output = "O" + std::to_string(i) }, .stay_alive = true });
    }
    CHECK_EQ(error_of(c), "more than 4 outputs are set to stay alive");
    c.outputs.pins.resize(4);
    CHECK_EQ(error_of(c), "");
    c.outputs.pins[0].linked_output.raw = 9;
    CHECK_EQ(error_of(c), "output pin 1 is linked to pin 9, which is not configured");
    c.outputs.pins.clear();

    for (uint32_t i = 0; i < 200; ++i)
    {
        c.conditions.push_back(named("C" + std::to_string(i), { compare("PDM.Battery Voltage", Operator::Greater, i) }));
    }
    const Compiled full = compile(c);
    CHECK_EQ(full.operations, 200);
    // All 200 are used, so there is no terminator to step to.
    CHECK_EQ(full.image.size(), 0x49F + 200 * 39 + 2);
    c.conditions.push_back(named("One more", { compare("PDM.Battery Voltage", Operator::Greater, 200) }));
    CHECK_EQ(error_of(c), "too many operations: 201 of 200");

    // 200 counters are 200 operations, but more code than there is flash for.
    c.conditions.clear();
    for (uint32_t i = 0; i < 200; ++i)
    {
        Operation counter = compare("PDM.Global Error", Operator::Counter, i);
        counter.constant2.raw = 255;
        c.conditions.push_back(named("C" + std::to_string(i), { counter }));
    }
    CHECK_EQ(error_of(c), "the logic does not fit in the PDM");

    c.conditions.clear();
    c.can_outputs.messages[2].channels[0] = "PDM.Temperature";
    c.can_outputs.messages[2].rate_hz = 3;
    CHECK(error_of(c).contains("transfer rate is 3 Hz"));
    c.can_outputs.messages[2].rate_hz = 50;
    CHECK_EQ(error_of(c), "");
    c.can_outputs.standard.rate_hz = 50; // only the user messages go that fast
    CHECK(error_of(c).contains("transfer rate is 50 Hz"));
}

TEST(compiler_checks_keypads)
{
    Configuration c;
    c.keypads[0].buttons.push_back({ .index = 0, .button = "B" });
    CHECK_EQ(error_of(c), "keypad 1 button 1: the keypad is disabled");
    c.keypads[0].enabled = true;
    CHECK_EQ(error_of(c), "");
    c.keypads[0].buttons[0].button.clear();
    CHECK_EQ(error_of(c), "keypad 1 button 1: no channel");
}

TEST(compiler_lays_out_an_output)
{
    Configuration c;
    c.inputs.push_back({ .pin = 1, .output = "Switch" });
    c.outputs.pins.push_back({ .pin = 8, .input = "Switch", .condition = { .output = "Fan" }, .max_current = { .raw = 10 },
        .retry_delay = { .raw = 300, .step = 0.02 }, .retries = { .raw = 4 }, .linked_output = { .raw = 9 }, .master_shutdown = true });
    const Compiled compiled = compile(c);
    const size_t at = layout::kOutputConfig + 8 * layout::kOutputConfigBytes;
    CHECK_EQ(byte(compiled, at + layout::kOutChannelLo), layout::kChLogic);
    CHECK_EQ(byte(compiled, at + layout::kOutMask), 1);
    CHECK_EQ(byte(compiled, at + layout::kOutTimeoutMask), 0x80);
    CHECK_EQ((byte(compiled, at + layout::kOutI2tScaleHi) << 8) | byte(compiled, at + layout::kOutI2tScaleLo), 1310); // 65536 / (10 A / 0.2)
    CHECK_EQ((byte(compiled, at + layout::kOutRetryDelayHi) << 8) | byte(compiled, at + layout::kOutRetryDelayLo), 300);
    CHECK_EQ(byte(compiled, at + layout::kOutRetries), 4);
    CHECK_EQ(byte(compiled, at + layout::kOutFlags), 2);
    CHECK_EQ(byte(compiled, layout::kInputCount), 1);
    CHECK_EQ(byte(compiled, layout::kInputStateChannels + 1), layout::kChLogic);
    CHECK_EQ(byte(compiled, layout::kOutput9Interlock), 9);
    CHECK(compiled.links_output_9);
    c.outputs.pins[0].always_retry = true;
    CHECK_EQ(byte(compile(c), at + layout::kOutRetries), 0xFF);
}

TEST(image_split_checks_what_it_is_given)
{
    std::vector<uint8_t> data = compile(Configuration {}).image;
    const size_t length = data.size();
    data.insert(data.end(), { 1, 2, 3 });
    CHECK_EQ(split_image(data).image.size(), length);
    CHECK_EQ(split_image(data).stored.size(), 3);

    const auto refuses = [](std::span<const uint8_t> bytes) {
        try
        {
            (void)split_image(bytes);
        }
        catch (const ConfigError&)
        {
            return true;
        }
        return false;
    };
    CHECK(refuses({}));
    CHECK(refuses(std::span(data).first(3)));
    CHECK(refuses(std::span(data).first(length - 1)));
    for (const size_t at : { size_t { 0 }, size_t { 1 }, size_t { 2 }, size_t { 3 }, size_t { 700 }, length - 1 })
    {
        std::vector<uint8_t> bad = data;
        bad[at] ^= 1;
        CHECK(refuses(bad));
    }
    CHECK_EQ(image_length(std::vector<uint8_t> { 0, 9, 0, 6 }), 0); // shorter than its own tables
    CHECK_EQ(image_length(std::vector<uint8_t> { 0, 9, 0x5C, 0x61 }), 0);
    CHECK_EQ(image_length(std::vector<uint8_t> { 0xFF, 0xFF, 0xFF, 0xFF }), 0);
}

TEST(current_cal_refuses_damage)
{
    const auto good = encode_current_cal(unity_current_cal());
    CHECK_EQ(good.size(), 0x486);
    const auto refuses = [](std::span<const uint8_t> bytes) {
        try
        {
            (void)decode_current_cal(bytes);
        }
        catch (const ConfigError&)
        {
            return true;
        }
        return false;
    };
    for (const size_t at : { size_t { 1 }, size_t { 3 }, size_t { 100 }, good.size() - 1 })
    {
        auto bad = good;
        bad[at] ^= 0x10;
        CHECK(refuses(bad));
    }
    CHECK(refuses(std::span(good).first(good.size() - 1)));
    CHECK(refuses({}));
}
