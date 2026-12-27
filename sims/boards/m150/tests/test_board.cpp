// The M150 as the host takes it (top/spec.h), on an image of two instructions: which images it refuses, its signals,
// its three CAN ports, and what its console keeps.
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "host/hosted_board.h"
#include "m150/top/spec.h"
#include "m150/top/target.h"
#include "mctest/test.h"

using namespace sim;
using json = nlohmann::json;

namespace {

struct Image {
    std::string path;
    Image(const std::string& name, const std::vector<uint8_t>& bytes)
        : path((std::filesystem::temp_directory_path() / (std::to_string(::getpid()) + "_m150_" + name)).string()) {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }
    ~Image() {
        std::filesystem::remove(path);
    }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
};

// The reset configuration half word, the entry, and there `addi r3,r3,1; b .-4`.
const std::vector<uint8_t> kCounting{0x00, 0x5A, 0, 0, 0,    0,    0,    0x10, 0, 0, 0, 0, 0, 0, 0, 0,
                                     0x38, 0x63, 0, 1, 0x4B, 0xFF, 0xFF, 0xFC};

struct Served {
    Image image{"counting", kCounting};
    common::HostedBoard board{m150::kSpec, {.values = {{"image", image.path}}}};
    agent_control::Dispatcher dispatcher{"m150_sim"};
    Served() {
        board.register_methods(dispatcher, common::ServerHooks{});
    }
    json call(const std::string& method, const json& params = json::object()) {
        const json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(dispatcher.handleLine(request.dump()));
    }
    bool refused(const std::string& method, const json& params) {
        const json reply = call(method, params);
        return reply.contains("error") && reply["error"]["data"]["reason"] == "BAD_PARAMS";
    }
};

std::string refusal(const std::string& path) {
    try {
        common::HostedBoard board(m150::kSpec, {.values = {{"image", path}}});
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(m150_board_images_that_are_none) {
    const Image erased("erased", std::vector<uint8_t>(64, 0xFF));
    const Image empty("empty", {});
    const Image large("large", std::vector<uint8_t>((size_t{2} << 20) + 1, 0));
    for (const Image* image : {&erased, &empty, &large}) {
        CHECK(refusal(image->path).starts_with(image->path + ": "));
    }
    CHECK(refusal("/nonexistent/m150.bin").find("/nonexistent/m150.bin") != std::string::npos);
    CHECK(refusal("").starts_with("no image"));
}

TEST(m150_board_runs_and_resets) {
    Served s;
    CHECK(!s.call("run", {{"seconds", 0.001}}).contains("error"));
    const json status = s.call("status")["result"];
    CHECK_EQ(status["engine"].get<std::string>(), std::string("jit"));
    CHECK(status["waiting"] == false && status["interrupts"] == 0 && status.contains("msr"));
    CHECK(s.call("registers")["result"]["r3"].get<uint64_t>() > 100);
    s.call("reset");
    CHECK_EQ(s.call("registers")["result"]["r3"].get<uint64_t>(), uint64_t{0});
}

TEST(m150_board_firmware_by_its_hash) {
    Served s;
    m150::Board& b = dynamic_cast<m150::M150Board&>(s.board.board()).m150();
    // of all of the flash, erased (FFh) where the image has nothing
    const std::string hash = "7bfe161b84d0d042cd83a2ac9f702c39376f647f90975be584d69fc6cac7530e";
    CHECK_EQ(b.firmware_hash(), hash);
    m150::M150Target target(b, {});
    CHECK_EQ(target.firmware(), hash);
    b.soc.flash[0x1FFFFF] ^= 1;
    CHECK(target.firmware() != hash);
}

TEST(m150_board_signals_and_ports) {
    Served s;
    CHECK_EQ(s.call("io")["result"].size(), 11u);
    const json read = s.call("read", {{"names", {"can1.bit_rate", "can3.received", "waiting", "can0.sent", "can4.sent"}}});
    CHECK_EQ(read["result"]["values"]["can1.bit_rate"].get<double>(), 0.0);
    CHECK(read["result"]["errors"].contains("can0.sent") && read["result"]["errors"].contains("can4.sent"));
    CHECK_EQ(read["result"]["errors"].size(), 2u);

    const json can = s.call("status")["result"]["can"];
    CHECK(can.size() == 3 && can[0]["port"] == "CAN1" && can[2]["port"] == "CAN3");
    CHECK(!s.call("can.send", {{"id", 5}, {"port", "CAN3"}}).contains("error"));
    CHECK(s.refused("can.send", {{"id", 5}, {"port", "CAN4"}}));
    const json frames = s.call("can.recv")["result"]["frames"];
    CHECK(frames.size() == 1 && frames[0]["port"] == "CAN3" && frames[0]["from_device"] == false);
}

TEST(m150_board_console_is_the_first_serial_port) {
    Served s;
    auto& print = dynamic_cast<m150::M150Board&>(s.board.board()).m150().soc.esci_a->on_byte;
    for (const char c : std::string("one\r\ntwo\nthr")) {
        print(uint8_t(c));
    }
    CHECK(s.call("console")["result"]["lines"] == json::array({"one", "two"}));
    CHECK(s.call("console", {{"lines", 1}})["result"]["lines"] == json::array({"two"}));
    CHECK(s.refused("console", {{"lines", "x"}}));
}
