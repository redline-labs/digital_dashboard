// The verbs that work on files, run as command lines, with files that are wrong as well as right; and what a dump's
// checks and S-records say.
#include "crc/crc.h"
#include "mctest/test.h"
#include "pdm_config/compiler.h"
#include "pdm_config/pdm_file.h"
#include "pdmtool/dump.h"
#include "pdmtool/files.h"
#include "run_tool.h"

using namespace pdmtool;
using pdm_config::Operator;
using pdmtool::test::run_tool;
using pdmtool::test::Scratch;

namespace {

const std::string kExample = PDM_EXAMPLE;

pdm_config::Configuration over_temperature(uint32_t above) {
    pdm_config::Configuration c;
    c.conditions.push_back(
        {.output = "Hot",
         .groups = {{.operations = {{.left = "PDM.Temperature", .op = Operator::Greater, .constant = {.raw = above}}}}}});
    return c;
}

std::string error_of(const auto& call) {
    try {
        call();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(files_the_example_is_in_order) {
    CHECK_EQ(run_tool({"check", kExample}), 0);
    CHECK_EQ(run_tool({"format", "--check", kExample}), 0);
    const Loaded loaded = load_configuration(kExample);
    CHECK(loaded.problems.empty() && loaded.complete);
    CHECK(loaded.type == pdm_config::PdmType::Pdm32);
}

TEST(files_compile_and_unpack_are_inverse) {
    const Scratch dir;
    const std::string image = dir / "example.bin";
    const std::string back = dir / "back.pdm";
    CHECK_EQ(run_tool({"compile", kExample, "--out", image}), 0);
    CHECK_EQ(run_tool({"unpack", image, "--out", back}), 0);
    CHECK(read_text(back) == read_text(kExample));
    const Loaded direct = load_configuration(kExample);
    const Loaded again = load_configuration(image);
    CHECK(again.data == direct.data);
    CHECK_EQ(again.image_bytes, direct.image_bytes);
    CHECK(again.type == direct.type);  // from the file stored behind it

    // What a dump has behind it is not part of it.
    std::vector<uint8_t> longer = direct.data;
    longer.insert(longer.end(), 100, 0xFF);
    write_bytes(image, longer);
    CHECK(load_configuration(image).data == direct.data);
}

TEST(files_compile_refuses_what_cannot_work) {
    const Scratch dir;
    const std::string file = dir / "never.pdm";
    const std::string image = dir / "never.bin";
    write_text(file, pdm_config::write_pdm(over_temperature(255)));  // nothing is above 255
    CHECK_EQ(run_tool({"check", file}), 1);
    CHECK_EQ(run_tool({"compile", file, "--out", image}), 1);
    CHECK(!std::filesystem::exists(image));

    write_text(file, pdm_config::write_pdm(over_temperature(90)));
    CHECK_EQ(run_tool({"check", file}), 0);
    // One bad file among good ones is still a failure.
    write_text(dir / "broken.pdm", "<PDMConfiguration><");
    write_text(dir / "empty.pdm", "");
    for (const char* bad : {"broken.pdm", "empty.pdm", "missing.pdm"}) {
        CHECK_EQ(run_tool({"check", dir / bad, file}), 1);
        CHECK_EQ(run_tool({"format", dir / bad, file}), 1);
    }
}

TEST(files_format_rewrites_only_what_differs) {
    const Scratch dir;
    const std::string file = dir / "a.pdm";
    const std::string good = read_text(kExample);
    std::string untidy = good;
    untidy.append("\n\n");
    write_text(file, untidy);
    CHECK_EQ(run_tool({"format", "--check", file}), 1);
    CHECK(read_text(file) == untidy);
    CHECK_EQ(run_tool({"format", file}), 0);
    CHECK(read_text(file) == good);
    CHECK_EQ(run_tool({"format", "--check", file}), 0);
    CHECK(!std::filesystem::exists(dir / "a.pdm.tmp"));
}

TEST(files_an_image_alone_does_not_say_its_model) {
    const Scratch dir;
    const std::string file = dir / "config.bin";
    const std::vector<uint8_t> image = pdm_config::compile(over_temperature(90)).image;
    write_bytes(file, image);
    CHECK(!load_configuration(file).type);
    write_text(dir / "manifest.json", "not json");
    CHECK(!load_configuration(file).type);
    write_text(dir / "manifest.json", R"({"model": null})");
    CHECK(!load_configuration(file).type);
    write_text(dir / "manifest.json", R"({"model": "PDM16"})");
    CHECK(load_configuration(file).type == pdm_config::PdmType::Pdm16);
    CHECK_EQ(run_tool({"unpack", file}), 1);

    std::vector<uint8_t> damaged = image;
    damaged[200] ^= 1;
    write_bytes(file, damaged);
    CHECK(error_of([&] { (void)load_configuration(file); }) != "");
    write_bytes(file, std::span(image).first(3));
    CHECK(error_of([&] { (void)load_configuration(file); }) != "");
}

TEST(files_usage_errors_are_not_successes) {
    for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
             {"check"}, {"format"}, {"compile"}, {"unpack"}, {"cal-header"}, {"scan"}, {"status"}, {"verify"},
             {"flash", kExample}, {"flash", "--channel", "pcan:0"}, {"pull", "--channel", "pcan:0"},
             {"dump", "--channel", "pcan:0"}, {"status", "--channel", "pcan:0", "--serial", "65536"},
             {"dump", "--channel", "pcan:0", "--out", "x", "--range", "1E20"},
             {"dump", "--channel", "pcan:0", "--out", "x", "--range", "2000-1000"},
             {"dump", "--channel", "pcan:0", "--out", "x", "--range", "0000-0010"},  // device registers
             {"flash", kExample, "--channel", "pcan:0", "--type", "PDM31"},
             {"flash", kExample, "--channel", "zenoh:vehicle/can0", "--yes"}}) {
        mctest::check(run_tool(args) == 2, "usage: " + args.front() + " " + args.back());
    }
}

TEST(dump_blocks_and_srec) {
    Image image;
    // A format-1 block of 10 bytes at the calibration address with a good CRC, and no configuration.
    std::vector<uint8_t> cal{0, 1, 0, 10, 1, 2, 3, 4};
    const uint16_t sum = crc::compute<crc::kCrc16CcittFalse>(cal);
    cal.push_back(uint8_t(sum >> 8));
    cal.push_back(uint8_t(sum));
    for (uint32_t k = 0; k < cal.size(); ++k) {
        image[0x7B00 + k] = cal[k];
    }
    const BlockCheck good = check_block(image, 0x7B00, 1);
    CHECK(good.present && good.header_ok && good.crc_ok && good.bytes == cal);

    image[0x7B05] ^= 0xFF;
    CHECK(!check_block(image, 0x7B00, 1).crc_ok);
    CHECK(!check_block(image, 0x7B00, 9).header_ok);  // wrong format
    image.erase(0x7B08);
    CHECK(!check_block(image, 0x7B00, 1).header_ok);  // a byte missing
    CHECK(!check_block(image, 0x1E20, 9).present);

    Image small{{0x8000, 0xB0}, {0x8001, 0x00}, {0x9000, 0x42}};
    const std::string srec = to_srec(small, "t");
    CHECK(srec.find("S1058000B000") != std::string::npos);
    CHECK(srec.find("S104900042") != std::string::npos);
    CHECK(srec.find("S9030000FC") != std::string::npos);
}
