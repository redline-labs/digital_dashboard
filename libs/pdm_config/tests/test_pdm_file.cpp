// .pdm files: defaults, limits, the older schemas, and files that are wrong.
#include <functional>
#include <string>

#include "mctest/test.h"
#include "pdm_config/compiler.h"
#include "pdm_config/pdm_file.h"

using namespace pdm_config;

namespace
{

std::string document(int version, std::string_view inside)
{
    return "<Container ID=\"UserConfiguration\" Version=\"" + std::to_string(version) + "\">" + std::string(inside) +
           "</Container>";
}

std::string error_of(const std::string& text)
{
    try
    {
        (void)parse_pdm(text);
    }
    catch (const ConfigError& e)
    {
        return e.what();
    }
    return "";
}

// An empty file is the defaults, and they survive being written: in the compiler.
// Named objects, because GCC 15 cannot destroy a temporary of this size there.
constexpr bool defaults_round_trip()
{
    const Configuration defaults;
    const Configuration from_nothing = parse_pdm("<Container ID='UserConfiguration' Version='5'/>");
    const Configuration again = parse_pdm(write_pdm(defaults));
    return from_nothing == defaults && again == defaults;
}
static_assert(defaults_round_trip());

} // namespace

TEST(pdm_file_fills_in_what_is_missing)
{
    const Configuration c = parse_pdm(document(5,
        "<InputPins ID='InputPins'><InputPinsArray ID='Array'><InputPin PinIndex='2'>"
        "<ChannelReference ID='Output' Value='Switch'/></InputPin></InputPinsArray></InputPins>"
        "<OutputPins ID='OutputPins'><OutputPinsArray ID='Array'><OutputPin PinIndex='8'>"
        "<Condition ID='Output'><ChannelReference ID='Output' Value='Fan'/></Condition>"
        "</OutputPin></OutputPinsArray></OutputPins>"));
    CHECK_EQ(c.inputs.size(), 1);
    CHECK_EQ(c.inputs[0].pin, 2);
    CHECK(c.inputs[0].operation == InputPin {}.operation);
    CHECK_EQ(c.inputs[0].operation.constant.raw, 21); // 4.155 V
    CHECK_EQ(c.outputs.pins[0].max_current.raw, 5);
    CHECK_EQ(c.keypads.size(), 4);
    CHECK_EQ(c.keypads[3].buttons_address.raw, 1334);
    CHECK_EQ(c.can_outputs.standard.rate_hz, 20);
}

TEST(pdm_file_numbers_become_steps_within_their_limits)
{
    const auto output = [](std::string_view pin, std::string_view fields) {
        return parse_pdm(document(5, "<OutputPins ID='OutputPins'><OutputPinsArray ID='Array'><OutputPin PinIndex='" +
                                         std::string(pin) + "'>" + std::string(fields) +
                                         "</OutputPin></OutputPinsArray></OutputPins>"))
            .outputs.pins[0];
    };
    // The first eight are 20 A outputs, the rest 8 A ones.
    CHECK_EQ(output("7", "<SteppedValue ID='MaxCurrent' Value='99'/>").max_current.raw, 25);
    CHECK_EQ(output("8", "<SteppedValue ID='MaxCurrent' Value='99'/>").max_current.raw, 10);
    CHECK_EQ(output("8", "<SteppedValue ID='MaxCurrent' Value='0'/>").max_current.raw, 2);
    CHECK_EQ(output("0", "<SteppedValue ID='RetryDelay' Value='0.05'/>").retry_delay.raw, 5); // at least 0.1 s
    CHECK_EQ(output("0", "<SteppedValue ID='RetryDelay' Value='1e9'/>").retry_delay.raw, 65535);
    CHECK_EQ(output("0", "<SteppedValue ID='NumRetries' Value='255'/>").retries.raw, 254); // 255 means for ever
    CHECK_EQ(output("0", "<SteppedValue ID='NumRetries' Value='-3'/>").retries.raw, 0);
}

TEST(pdm_file_an_odd_current_limit_step_is_kept)
{
    const Configuration c = parse_pdm(document(5,
        "<OutputPins ID='OutputPins'><OutputPinsArray ID='Array'><OutputPin PinIndex='8'>"
        "<SteppedValue ID='MaxCurrent' Value='7.5' StepSize='0.5' Units='A&amp;B' DecimalPlaces='1'/>"
        "</OutputPin></OutputPinsArray></OutputPins>"));
    CHECK_EQ(c.outputs.pins[0].max_current.raw, 15);
    const std::string written = write_pdm(c);
    CHECK(written.contains("<SteppedValue ID=\"MaxCurrent\" Value=\"7.50000000000000000e+00\" "
                           "StepSize=\"5.00000000000000000e-01\" Units=\"A&amp;B\" ReservedBits=\"0\" DecimalPlaces=\"1\"/>"));
    CHECK(parse_pdm(written) == c);
}

TEST(pdm_file_names_an_outputs_channels_after_it)
{
    Configuration c;
    c.outputs.pins.push_back({ .pin = 0, .condition = { .output = "Fan" } });
    const std::string written = write_pdm(c);
    CHECK(written.contains("<ChannelReference ID=\"OverCurrent\" Value=\"Fan.Status.Over Current\"/>"));
    // Whatever a file says they are called.
    std::string renamed = written;
    renamed.replace(renamed.find("Fan.Status.Over Current"), 23, "Something else entirely");
    CHECK(parse_pdm(renamed) == c);
}

TEST(pdm_file_comments_survive)
{
    Configuration c;
    for (const char* comment : { "a\r\nb", "<&>\"", "ends ]]> inside ]]]]>", "\xC2\xB0" "C", "a\n\nb" })
    {
        c.comment = comment;
        mctest::check(parse_pdm(write_pdm(c)).comment == comment, comment);
    }
    c.comment = "x";
    CHECK(write_pdm(c).contains(" <Text ID=\"Comment\">\n<![CDATA[x]]>\n </Text>\n"));
    c.comment.clear();
    CHECK(write_pdm(c).contains(" <Text ID=\"Comment\"/>\n"));
}

TEST(pdm_file_drops_buttons_a_keypad_type_has_not_got)
{
    Configuration c;
    for (const size_t index : { size_t { 0 }, size_t { 7 }, size_t { 8 }, size_t { 14 } })
    {
        c.keypads[0].buttons.push_back({ .index = index });
    }
    CHECK_EQ(parse_pdm(write_pdm(c)).keypads[0].buttons.size(), 2);
    c.keypads[0].type = 3; // 15 buttons
    CHECK_EQ(parse_pdm(write_pdm(c)).keypads[0].buttons.size(), 4);
    c.keypads[0].type = 5;
    CHECK(error_of(write_pdm(c)).contains("unknown keypad type 5"));
}

TEST(pdm_file_a_16_bit_input_reads_its_own_bytes)
{
    Configuration c;
    c.can_inputs.inputs.push_back({ .output = "RPM", .message = { .raw = 2 }, .offset = { .raw = 4 }, .data_size = 1 });
    CHECK_EQ(parse_pdm(write_pdm(c)).can_inputs.inputs[0].operation.left, "PDM.CAN Inputs.Message 2.Byte 4");
}

// --- older schemas -------------------------------------------------------------

TEST(pdm_file_version_1)
{
    // One base address for four messages, offsets counted through all of them,
    // keypads and buttons counted from 1, a plain base address.
    const std::string inside = "<StaticChannels ID='StaticChannels'><Junk/></StaticChannels>"
                               "<CANInputs ID='CANInputs'><SteppedValue ID='BaseAddress' Value='1.00000000000000000e+03'/>"
                               "<CANInputsArray ID='Array'><CANInput><ChannelReference ID='Output' Value='A'/>"
                               "<SteppedValue ID='Offset' Value='21'/></CANInput></CANInputsArray></CANInputs>"
                               "<CANOutputs ID='CANOutputs'><StandardMessages ID='StandardMessages'>"
                               "<SteppedValue ID='BaseAddress' Value='1536'/><Frequency ID='TransferRate' Value='5'/>"
                               "<Bool ID='OutputLoad' Value='0'/></StandardMessages>"
                               "<CANMessage ID='Message1'><SteppedValue ID='Address' Value='77'/></CANMessage></CANOutputs>"
                               "<Keypads ID='Keypads'><KeypadsArray ID='Array'><Keypad Index='1'><KeypadArray ID='Array'>"
                               "<KeypadButton Number='3'><ChannelReference ID='LED1Channel' Value='A'/></KeypadButton>"
                               "</KeypadArray></Keypad><Keypad Index='2'/></KeypadsArray></Keypads>";
    const Configuration defaults;
    for (const std::string& text : { document(1, inside), "<Container ID='UserConfiguration'>" + inside + "</Container>" })
    {
        const Configuration c = parse_pdm(text);
        for (uint32_t i = 0; i < 4; ++i)
        {
            CHECK_EQ(c.can_inputs.ids[i].id.raw, 1000 + i);
            CHECK(c.can_inputs.ids[i].type == CanIdType::Standard);
        }
        CHECK(c.can_inputs.ids[4] == defaults.can_inputs.ids[4]); // these are newer
        CHECK_EQ(c.can_inputs.inputs[0].message.raw, 2);
        CHECK_EQ(c.can_inputs.inputs[0].offset.raw, 5);
        CHECK_EQ(c.can_outputs.messages[1].id.id.raw, 77);
        CHECK_EQ(c.can_outputs.messages[0].id.id.raw, 1312);
        CHECK_EQ(c.can_outputs.standard.base.id.raw, 1536);
        CHECK(c.can_outputs.standard.base.type == CanIdType::Standard);
        CHECK(!c.can_outputs.standard.device_info);
        CHECK(!c.can_outputs.standard.output_load);
        CHECK_EQ(c.can_outputs.standard.rate_hz, 20); // it was fixed
        CHECK_EQ(c.keypads.size(), 4);
        CHECK_EQ(c.keypads[0].index, 0);
        CHECK_EQ(c.keypads[0].buttons[0].index, 2);
        CHECK_EQ(c.keypads[1].index, 1);
        CHECK(c.keypads[2] == default_keypad(2));
        CHECK(c.keypads[3] == default_keypad(3));
        CHECK_EQ(compile(c).operations, 0);
    }
}

TEST(pdm_file_version_2)
{
    // Message indexes exist already; the keypads are still counted from 1.
    const Configuration c = parse_pdm(document(2,
        "<CANInputs ID='CANInputs'><CANInputsArray ID='Array'><CANInput><SteppedValue ID='MessageIndex' Value='6'/>"
        "<SteppedValue ID='Offset' Value='3'/></CANInput></CANInputsArray></CANInputs>"
        "<CANOutputs ID='CANOutputs'><StandardMessages ID='StandardMessages'/></CANOutputs>"
        "<Keypads ID='Keypads'><KeypadsArray ID='Array'><Keypad Index='2'><Bool ID='Enabled' Value='1'/>"
        "<KeypadArray ID='Array'><KeypadButton Number='1'/></KeypadArray></Keypad></KeypadsArray></Keypads>"));
    CHECK_EQ(c.can_inputs.inputs[0].message.raw, 6);
    CHECK_EQ(c.can_inputs.inputs[0].offset.raw, 3);
    CHECK_EQ(c.keypads.size(), 3);
    CHECK_EQ(c.keypads[0].index, 1);
    CHECK(c.keypads[0].enabled);
    CHECK_EQ(c.keypads[0].buttons[0].index, 0);
    CHECK(!c.can_outputs.standard.device_info);
}

TEST(pdm_file_versions_3_and_4)
{
    for (const int version : { 3, 4 })
    {
        const Configuration c = parse_pdm(document(version,
            "<CANOutputs ID='CANOutputs'><StandardMessages ID='StandardMessages'><CANId ID='BaseAddress'>"
            "<CANIdType ID='Type' Value='2'/><SteppedValue ID='ID' Value='4096'/></CANId></StandardMessages></CANOutputs>"
            "<Keypads ID='Keypads'><KeypadsArray ID='Array'><Keypad Index='0'><KeypadArray ID='Array'>"
            "<KeypadButton Index='5'/></KeypadArray></Keypad></KeypadsArray></Keypads>"));
        CHECK(c.can_outputs.standard.base.type == CanIdType::Extended); // already in the new form: left alone
        CHECK_EQ(c.can_outputs.standard.base.id.raw, 4096);
        CHECK(!c.can_outputs.standard.device_info);
        CHECK_EQ(c.keypads.size(), 1);
        CHECK_EQ(c.keypads[0].buttons[0].index, 5);
    }
}

// --- files that are wrong --------------------------------------------------------

TEST(pdm_file_refuses_other_documents)
{
    CHECK_EQ(error_of("<Container ID='Other' Version='5'/>"), "not a PDM configuration");
    CHECK_EQ(error_of("<Container/>"), "not a PDM configuration");
    CHECK_EQ(error_of("<Config ID='UserConfiguration'/>"), "not a PDM configuration");
    CHECK(error_of(document(6, "")).contains("schema version 6"));
    CHECK(error_of(document(0, "")).contains("schema version 0"));
    CHECK(error_of("<Container ID='UserConfiguration' Version='five'/>").contains("Version is not a number"));
}

TEST(pdm_file_refuses_values_that_are_wrong)
{
    const auto pin = [](std::string_view attributes, std::string_view fields) {
        return document(5, "\n<OutputPins ID='OutputPins'><OutputPinsArray ID='Array'>\n<OutputPin " + std::string(attributes) +
                               ">" + std::string(fields) + "</OutputPin></OutputPinsArray></OutputPins>");
    };
    CHECK_EQ(error_of(pin("", "")), "line 3: OutputPin: PinIndex is missing");
    CHECK_EQ(error_of(pin("PinIndex='-1'", "")), "line 3: PinIndex is out of range: -1");
    CHECK_EQ(error_of(pin("PinIndex='0'", "<SteppedValue ID='MaxCurrent' Value='ten'/>")),
        "line 3: MaxCurrent: Value is not a number: \"ten\"");
    CHECK(error_of(pin("PinIndex='0'", "<SteppedValue ID='MaxCurrent' Value='5' StepSize='0'/>")).contains("StepSize"));
    CHECK(error_of(pin("PinIndex='0'", "<SteppedValue ID='MaxCurrent' Value='5' StepSize='-1'/>")).contains("StepSize"));
    CHECK(error_of(pin("PinIndex='0'", "<Polarity ID='Polarity' Value='2'/>")).contains("out of range"));
    CHECK(error_of(pin("PinIndex='0'", "<Bool ID='StayAlive' Value=''/>")).contains("StayAlive"));
    CHECK(error_of(pin("PinIndex='0'", "<Condition ID='Output'><Operator ID='Operator' Value='19'/></Condition>"))
              .contains("out of range"));
    CHECK(error_of(document(2, "<Keypads><KeypadsArray><Keypad Index='0'/></KeypadsArray></Keypads>"))
              .contains("counts from 1"));
}

// Cutting or damaging a real file may give an error or another configuration,
// but nothing else. Under a sanitizer this is the interesting one.
TEST(pdm_file_damage_is_an_error_or_a_configuration)
{
    Configuration c;
    c.inputs.push_back({ .pin = 0, .output = "Switch" });
    c.outputs.pins.push_back({ .pin = 0, .input = "Switch", .condition = { .output = "Fan" } });
    c.comment = "x";
    const std::string good = write_pdm(c);
    size_t refused = 0;
    for (size_t at = 0; at < good.size(); at += 37)
    {
        for (const char replacement : { '<', '"', '\0', '9', '-' })
        {
            std::string bad = good;
            bad[at] = replacement;
            try
            {
                (void)compile(parse_pdm(bad));
            }
            catch (const ConfigError&)
            {
                ++refused;
            }
        }
    }
    CHECK(refused > 100);
}
