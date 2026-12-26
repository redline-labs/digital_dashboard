// `sim serve grayhill3k` in-process, on a real zenoh session: the keypad's frames arrive on its rx topic, an NMT start
// published on its tx topic makes it operational, and a key pressed through the agent methods comes out as a button
// report, in real time. Skips without --flash and --eeprom or a zenoh session.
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

#include "can_frame.capnp.h"
#include "grayhill3k/top/spec.h"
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
    const std::string& flash = sim::grayhill3k::test::kFlash.value();
    const std::string& eeprom = sim::grayhill3k::test::kEeprom.value();
    if (flash.empty() || eeprom.empty()) {
        std::fprintf(stderr, "SKIP: no --flash or no --eeprom\n");
        return PROJECT_TEST_SKIP_CODE;
    }
    if (!pub_sub::SessionManager::getOrCreate()) {
        std::fprintf(stderr, "SKIP: no zenoh session could be opened on this host\n");
        return PROJECT_TEST_SKIP_CODE;
    }

    const std::string prefix = "test/grayhill3k_sim/p" + std::to_string(::getpid());
    using namespace sim::common;
    ServeOptions options;
    options.schema = serve_schema(sim::grayhill3k::kSpec);
    options.config = default_serve_config(options.schema);
    check(options.config.can.size() == 1 && options.config.can[0].enabled, "the CAN port is on by default");
    options.config.can[0].bridge.rxKey = prefix + "/rx";
    options.config.can[0].bridge.txKey = prefix + "/tx";

    std::mutex mutex;
    std::map<uint32_t, std::vector<uint8_t>> last;  // by identifier
    pub_sub::ZenohTypedSubscriber<::CanFrame> subscriber(options.config.can[0].bridge.rxKey, [&](::CanFrame::Reader m) {
        const auto data = m.getData();
        std::vector<uint8_t> bytes;
        for (const uint8_t b : data) {
            bytes.push_back(b);
        }
        const std::lock_guard<std::mutex> lock(mutex);
        last[m.getId()] = std::move(bytes);
    });
    const auto got = [&](uint32_t id, const std::vector<uint8_t>& data) {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto it = last.find(id);
        return it != last.end() && it->second == data;
    };
    // the keypad's node: whichever sends a heartbeat (or its boot-up message)
    const auto node = [&]() -> uint32_t {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto it = last.lower_bound(0x701);
        return it != last.end() && it->first < 0x780 ? it->first - 0x700 : 0;
    };

    BoardServer server(options, std::make_unique<HostedBoard>(
                                    sim::grayhill3k::kSpec,
                                    BoardSettings{.values = {{"flash", flash}, {"eeprom", eeprom}}}));
    std::atomic<bool> ready{false};
    std::thread loop([&] { server.run([&] { ready = true; }); });
    check(wait_for([&] { return ready.load(); }, 5), "the server comes up");
    check(wait_for([&] { return node() != 0; }, 5), "the keypad says it is there on the rx topic");

    const auto call = [&](const std::string& method, const nlohmann::json& params) {
        const nlohmann::json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return nlohmann::json::parse(server.dispatcher().handleLine(request.dump()));
    };
    if (const uint32_t id = node()) {
        pub_sub::ZenohPublisher<::CanFrame> publisher(options.config.can[0].bridge.txKey);
        const bool operational = wait_for(
            [&] {
                helpers::CanFrame start{};
                start.len = 2;
                start.data[0] = 0x01;
                start.data[1] = uint8_t(id);
                pub_sub::toCapnp(start, publisher.fields());
                publisher.put();  // again until a peer is there to get it
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                return got(0x700 + id, {0x05});
            },
            5);
        check(operational, "an NMT start on the tx topic makes it operational");
        check(call("key.set", {{"key", 2}, {"pressed", true}})["result"]["pressed"] == nlohmann::json::array({2}),
              "a key goes down");
        check(wait_for([&] { return got(0x180 + id, {0x02, 0x00, 0x00}); }, 2), "and is reported");
        call("key.set", {{"key", 2}, {"pressed", false}});
        check(wait_for([&] { return got(0x180 + id, {0x00, 0x00, 0x00}); }, 2), "and is let go of");
    }
    check(call("run", {{"seconds", 1}})["error"]["data"]["reason"] == "WRONG_MODE", "run is refused in real time");

    server.stop();
    loop.join();
    std::fprintf(stderr, "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
