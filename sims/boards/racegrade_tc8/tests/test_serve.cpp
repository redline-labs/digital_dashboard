// `sim serve racegrade_tc8` in-process, on a real zenoh session: the TC8's frames arrive on its rx topic in real time,
// a temperature set through the agent methods comes out in them, and the maker's messages on the tx topic are taken.
// Skips without --flash or a zenoh session.
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "can_frame.capnp.h"
#include "dbc_motec_e888_rev1_parser.h"
#include "host/hosted_board.h"
#include "host/server.h"
#include "images.h"
#include "pub_sub/can_frame.h"
#include "pub_sub/session_manager.h"
#include "pub_sub/zenoh_publisher.h"
#include "pub_sub/zenoh_subscriber.h"
#include "racegrade_tc8/top/spec.h"

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

bool wait_for(const std::function<bool()>& condition, double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return condition();
}

}  // namespace

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::warn);
    const auto others = mctest::parse_options(argc, argv);
    if (!others || !others->empty()) {
        return 2;
    }
    const std::string& flash = sim::racegrade_tc8::test::kFlash.value();
    if (flash.empty()) {
        std::fprintf(stderr, "SKIP: no --flash\n");
        return PROJECT_TEST_SKIP_CODE;
    }
    if (!pub_sub::SessionManager::getOrCreate()) {
        std::fprintf(stderr, "SKIP: no zenoh session could be opened on this host\n");
        return PROJECT_TEST_SKIP_CODE;
    }

    const std::string prefix = "test/racegrade_tc8_sim/p" + std::to_string(::getpid());
    using namespace sim::common;
    ServeOptions options;
    options.schema = serve_schema(sim::racegrade_tc8::kSpec);
    options.config = default_serve_config(options.schema);
    check(options.config.can.size() == 1 && options.config.can[0].enabled, "the CAN port is on by default");
    options.config.can[0].bridge.rxKey = prefix + "/rx";
    options.config.can[0].bridge.txKey = prefix + "/tx";

    std::mutex mutex;
    double third = 0;
    dbc_motec_e888_rev1::dbc_motec_e888_rev1_parser parser;
    parser.on_Inputs([&](const auto& m) { third = double(m.TC3); });
    pub_sub::ZenohTypedSubscriber<::CanFrame> subscriber(options.config.can[0].bridge.rxKey, [&](::CanFrame::Reader m) {
        std::vector<uint8_t> bytes;
        for (const uint8_t b : m.getData()) {
            bytes.push_back(b);
        }
        const std::lock_guard<std::mutex> lock(mutex);
        parser.handle_can_frame(m.getId(), bytes);
    });
    const auto reads = [&](double celsius) {
        const std::lock_guard<std::mutex> lock(mutex);
        return std::abs(third - celsius) <= 10;
    };

    BoardServer server(options, std::make_unique<HostedBoard>(sim::racegrade_tc8::kSpec, BoardSettings{.values = {{"flash", flash}}}));
    std::atomic<bool> ready{false};
    std::thread loop([&] { server.run([&] { ready = true; }); });
    check(wait_for([&] { return ready.load(); }, 5), "the server comes up");
    check(wait_for([&] { return reads(20); }, 5), "the frames on the rx topic say what an input starts at");

    const auto call = [&](const std::string& method, const nlohmann::json& params) {
        const nlohmann::json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return nlohmann::json::parse(server.dispatcher().handleLine(request.dump()));
    };
    const auto set = call("set", {{"name", "tc[3].c"}, {"value", 456}});
    check(!set.contains("error"), "a temperature is set: " + set.dump());
    check(wait_for([&] { return reads(456); }, 2), "and is in the frames");

    pub_sub::ZenohPublisher<::CanFrame> publisher(options.config.can[0].bridge.txKey);
    const auto send = [&](std::initializer_list<uint8_t> data) {
        helpers::CanFrame f{};
        f.id = 0x008;
        f.len = uint8_t(data.size());
        std::ranges::copy(data, f.data.begin());
        pub_sub::toCapnp(f, publisher.fields());
        publisher.put();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    };
    const bool programmed = wait_for(
        [&] {
            send({0x01, 'R', 'G', 'T', 'C', '8', 0x05, 0x00});
            send({0x02, 'M', 'S', 'G', 'F', 'T', 0x04, 0x00});
            send({0x03, 'C', 'A', 'N', 'I', 'D', 0x03, 0x45});
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            return call("status", nlohmann::json::object())["result"]["sectors_erased"].get<int>() > 0;
        },
        5);
    check(programmed, "the maker's messages on the tx topic are stored");
    check(call("run", {{"seconds", 1}})["error"]["data"]["reason"] == "WRONG_MODE", "run is refused in real time");

    server.stop();
    loop.join();
    std::fprintf(stderr, "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
