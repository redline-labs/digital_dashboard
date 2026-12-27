// The BD992 as the host takes it (top/spec.h), on a container whose boot image is one instruction: what it refuses, and
// before it has written a file; its serial ports, each by its name; its CAN ports, signals and selected core.
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "bd992/top/spec.h"
#include "bd992/top/target.h"
#include "helpers/hex.h"
#include "host/hosted_board.h"
#include "mctest/test.h"
#include "timg/synthetic.h"
#include "zynq7000/boot_header.h"

using namespace sim;
using json = nlohmann::json;
namespace fs = std::filesystem;
namespace synthetic = sim::firmware::timg::synthetic;

namespace {

struct Scratch {
    fs::path dir = fs::temp_directory_path() / ("bd992_spec_" + std::to_string(::getpid()));
    Scratch() {
        fs::create_directories(dir);
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// A boot header the ROM accepts, then `b .`
std::vector<uint8_t> boot_image() {
    using namespace zynq7000;
    std::vector<uint8_t> f(boot::kHeaderSize + 4, 0);
    const auto put = [&f](size_t at, uint32_t value) { synthetic::le32(f, at, value); };
    put(0x20, boot::kWidthDetection);
    put(0x24, boot::kImageIdentification);
    put(0x30, boot::kHeaderSize);
    put(0x34, 4);
    put(0x40, 4);
    put(0x48, boot::checksum(f, 0));
    for (size_t k = 0; k < 256; ++k) {
        put(0xA0 + 8 * k, 0xFFFFFFFF);  // no register writes
    }
    put(boot::kHeaderSize, 0xEAFFFFFE);
    return f;
}

std::string write_timg(const Scratch& s, const std::string& name, std::vector<uint8_t> region_a) {
    synthetic::Parts parts = synthetic::default_parts();
    parts.region_a = std::move(region_a);
    const std::vector<uint8_t> bytes = synthetic::build(parts);
    std::ofstream(s.dir / name, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    return (s.dir / name).string();
}

std::string refusal(std::map<std::string, std::string> values) {
    try {
        common::HostedBoard board(bd992::kSpec, {.values = std::move(values)});
    } catch (const common::SettingsError& e) {
        return std::string("settings: ") + e.what();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

struct Served {
    Scratch scratch;
    common::HostedBoard board{bd992::kSpec, {.values = {{"timg", write_timg(scratch, "boots.timg", boot_image())}}}};
    agent_control::Dispatcher dispatcher{"bd992_sim"};
    Served() {
        board.register_methods(dispatcher, common::ServerHooks{});
    }
    bd992::Board& bd992() {
        return dynamic_cast<bd992::Bd992Board&>(board.board()).bd992();
    }
    json call(const std::string& method, const json& params = json::object()) {
        const json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(dispatcher.handleLine(request.dump()));
    }
    bool refused(const std::string& method, const json& params) {
        const json reply = call(method, params);
        return reply.contains("error") && reply["error"]["data"]["reason"] == "BAD_PARAMS";
    }
    bool set(const std::string& name, const json& value) {
        return call("set", {{"name", name}, {"value", value}}).contains("result");
    }
};

}  // namespace

TEST(bd992_spec_what_does_not_make_one) {
    const Scratch s;
    const std::string timg = write_timg(s, "boots.timg", boot_image());
    const std::string flash = (s.dir / "flash.bin").string();
    CHECK(refusal({}).starts_with("settings: no timg"));
    CHECK(refusal({{"timg", timg}, {"flash", flash}, {"forward", "x"}}).starts_with("settings: forward"));
    CHECK(!fs::exists(flash));
    CHECK(!refusal({{"timg", "/nonexistent.timg"}}).empty());
    CHECK(refusal({{"timg", write_timg(s, "unbootable.timg", std::vector<uint8_t>(0x1000, 0xA5))}})
              .starts_with("the BootROM refused the flash"));
}

TEST(bd992_spec_a_debugger_is_told_which_application) {
    Served s;
    bd992::Bd992Target target(s.bd992(), {});
    const std::string before = target.firmware();
    CHECK(!before.empty() && before == s.bd992().application_hash());
    s.bd992().flash_bytes[bd992::kRegionB + 0x100] ^= 1;
    CHECK(target.firmware() != before);
}

TEST(bd992_spec_each_serial_port_by_its_name) {
    Served s;
    bd992::Board& b = s.bd992();
    const std::map<std::string, std::function<void(uint8_t)>*> sends{
        {"uart0", &b.soc.uart[0]->on_transmit},      {"uart1", &b.soc.uart[1]->on_transmit},
        {"pl.uart0", &b.pl_uart[0]->on_transmit}, {"pl.uart1", &b.pl_uart[1]->on_transmit},
        {"pl.uart2", &b.pl_uart[2]->on_transmit}};
    for (const auto& [name, send] : sends) {
        for (const char c : name + "\n") {
            (*send)(uint8_t(c));
        }
    }
    const auto as_hex = [](const std::string& text) {
        return helpers::toHex(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()), {},
                              helpers::HexCase::kUpper);
    };
    for (const auto& [name, send] : sends) {
        const json got = s.call("serial", {{"port", name}})["result"];
        CHECK_EQ(got["data"].get<std::string>(), as_hex(name + "\n"));
        CHECK_EQ(s.call("status")["result"]["serial_bytes"][name].get<size_t>(), name.size() + 1);
    }
    // the receiver's own port when none is named
    CHECK_EQ(s.call("serial")["result"]["port"].get<std::string>(), std::string("uart1"));
    CHECK_EQ(s.call("console")["result"]["lines"].size(), sends.size());
    CHECK(s.call("console")["result"]["lines"][0] == "pl.uart0: pl.uart0");
    CHECK(s.refused("serial", {{"port", "uart2"}}) && s.refused("serial.send", {{"data", "zz"}}));
    CHECK(!s.call("serial.send", {{"port", "pl.uart2"}, {"data", "00"}}).contains("error"));
    // and bytes to one reach that one
    const auto state = [&b](size_t uart) {
        std::vector<uint8_t> out;
        b.soc.uart[uart]->save(out);
        return out;
    };
    for (const size_t uart : {size_t{0}, size_t{1}}) {
        const auto to = state(uart);
        const auto other = state(1 - uart);
        s.call("serial.send", {{"port", "uart" + std::to_string(uart)}, {"data", "41"}});
        CHECK(state(uart) != to && state(1 - uart) == other);
    }
}

TEST(bd992_spec_signals_ports_and_the_selected_core) {
    Served s;
    CHECK(!s.call("run", {{"seconds", 0.0001}}).contains("error"));
    const json status = s.call("status")["result"];
    CHECK(status["cores"].size() == 2 && status["selected_core"] == 0 && status["pl_configured"] == false);
    CHECK(status["can"].size() == 2 && status["can"][1]["port"] == "CAN2" && status["ethernet"]["sent"] == 0);
    CHECK_EQ(s.call("io")["result"].size(), 7u);
    const json read = s.call("read", {{"names", {"can0.sent", "can1.bit_rate", "can2.sent", "waiting"}}})["result"];
    CHECK(read["errors"].size() == 1 && read["errors"].contains("can2.sent"));

    CHECK(s.set("core", 1) && s.call("status")["result"]["selected_core"] == 1);
    CHECK(!s.set("core", 2) && !s.set("core", "x") && !s.set("core", -1) && !s.set("pl_configured", 1));
    CHECK(s.call("status")["result"]["selected_core"] == 1);
}
