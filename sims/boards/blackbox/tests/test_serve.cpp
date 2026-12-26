// `sim serve blackbox` in-process, on a real zenoh session, in real time: the box's frames arrive on its rx topic at the rate the
// real one sends them, and a target published on its tx topic is received. Skips without --dump or a zenoh session.
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "blackbox/top/spec.h"
#include "can_frame.capnp.h"
#include "host/hosted_board.h"
#include "host/server.h"
#include "images.h"
#include "pub_sub/can_frame.h"
#include "pub_sub/session_manager.h"
#include "pub_sub/zenoh_publisher.h"
#include "pub_sub/zenoh_subscriber.h"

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
    const std::string& dump = sim::blackbox::test::kDump.value();
    if (dump.empty()) {
        std::fprintf(stderr, "SKIP: no --dump\n");
        return PROJECT_TEST_SKIP_CODE;
    }
    if (!pub_sub::SessionManager::getOrCreate()) {
        std::fprintf(stderr, "SKIP: no zenoh session could be opened on this host\n");
        return PROJECT_TEST_SKIP_CODE;
    }

    const std::string prefix = "test/blackbox_sim/p" + std::to_string(::getpid());
    using namespace sim::common;
    ServeOptions options;
    options.schema = serve_schema(sim::blackbox::kSpec);
    options.config = default_serve_config(options.schema);
    check(options.config.can.size() == 1 && options.config.can[0].enabled, "the CAN port is on by default");
    options.config.can[0].bridge.rxKey = prefix + "/rx";
    options.config.can[0].bridge.txKey = prefix + "/tx";

    std::mutex mutex;
    std::map<uint32_t, uint64_t> count;  // by identifier
    pub_sub::ZenohTypedSubscriber<::CanFrame> subscriber(options.config.can[0].bridge.rxKey, [&](::CanFrame::Reader m) {
        const std::lock_guard<std::mutex> lock(mutex);
        count[m.getId()]++;
    });
    const auto got = [&](uint32_t id) {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto it = count.find(id);
        return it == count.end() ? uint64_t{0} : it->second;
    };

    BoardServer server(options, std::make_unique<HostedBoard>(sim::blackbox::kSpec, BoardSettings{.values = {{"dump", dump}}}));
    std::atomic<bool> ready{false};
    std::thread loop([&] { server.run([&] { ready = true; }); });
    check(wait_for([&] { return ready.load(); }, 5), "the server comes up");
    check(wait_for([&] { return got(0x100) >= 10 && got(0x106) >= 10; }, 5), "the box's frames are on the rx topic");
    // real time: 100 a second, no more
    const uint64_t before = got(0x100);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const uint64_t second = got(0x100) - before;
    check(second >= 80 && second <= 120, "at the rate of the real one, not " + std::to_string(second) + " a second");

    const auto call = [&](const std::string& method, const nlohmann::json& params) {
        const nlohmann::json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return nlohmann::json::parse(server.dispatcher().handleLine(request.dump()));
    };
    pub_sub::ZenohPublisher<::CanFrame> publisher(options.config.can[0].bridge.txKey);
    const bool received = wait_for(
        [&] {
            helpers::CanFrame target{};
            target.id = 0x110;
            target.len = 8;
            target.data[0] = 0x01;
            target.data[1] = 0xF4;
            pub_sub::toCapnp(target, publisher.fields());
            publisher.put();  // again until a peer is there to get it
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return call("status", nlohmann::json::object())["result"]["can"]["received"].get<uint64_t>() > 0;
        },
        5);
    check(received, "a frame on the tx topic reaches the box's CAN controller, and an object there takes it");

    call("serial.send", {{"data", "5001"}});
    check(wait_for([&] { return call("serial", nlohmann::json::object())["result"]["data"].get<std::string>().starts_with("500105"); },
                   2),
          "it answers a ping on the serial port");
    check(call("run", {{"seconds", 1}})["error"]["data"]["reason"] == "WRONG_MODE", "run is refused in real time");

    server.stop();
    loop.join();
    std::fprintf(stderr, "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
