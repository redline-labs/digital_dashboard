// `sim serve mk60e5` in-process, on a real zenoh session: the unit's frames and its neighbours' on PT-CAN's rx topic,
// an ECU that is switched off and then comes from the tx topic, and the driver by the methods. Skips without --image or
// a zenoh session.
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "can_frame.capnp.h"
#include "host/hosted_board.h"
#include "host/server.h"
#include "images.h"
#include "mk60e5/top/spec.h"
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
    namespace can_id = sim::mk60e5::can_id;
    constexpr uint32_t kWheelSpeeds = 0x0CE;  // the unit's
    spdlog::set_level(spdlog::level::warn);
    const auto others = mctest::parse_options(argc, argv);
    if (!others || !others->empty()) {
        return 2;
    }
    const std::string& image = sim::mk60e5::test::kImage.value();
    if (image.empty()) {
        std::fprintf(stderr, "SKIP: no --image\n");
        return PROJECT_TEST_SKIP_CODE;
    }
    if (!pub_sub::SessionManager::getOrCreate()) {
        std::fprintf(stderr, "SKIP: no zenoh session could be opened on this host\n");
        return PROJECT_TEST_SKIP_CODE;
    }

    const std::string prefix = "test/mk60e5_sim/p" + std::to_string(::getpid());
    using namespace sim::common;
    ServeOptions options;
    options.schema = serve_schema(sim::mk60e5::kSpec);
    options.config = default_serve_config(options.schema);
    check(options.config.can[0].enabled && !options.config.can[1].enabled, "PT-CAN is on by default, F-CAN off");
    options.config.can[0].bridge.rxKey = prefix + "/rx";
    options.config.can[0].bridge.txKey = prefix + "/tx";

    std::mutex mutex;
    std::map<uint32_t, int> count;
    pub_sub::ZenohTypedSubscriber<::CanFrame> subscriber(options.config.can[0].bridge.rxKey, [&](::CanFrame::Reader m) {
        const std::lock_guard<std::mutex> lock(mutex);
        count[m.getId()]++;
    });
    const auto seen = [&](uint32_t id) {
        const std::lock_guard<std::mutex> lock(mutex);
        return count[id];
    };

    BoardServer server(options,
                       std::make_unique<HostedBoard>(sim::mk60e5::kSpec, BoardSettings{.values = {{"image", image}}}));
    std::atomic<bool> ready{false};
    std::thread loop([&] { server.run([&] { ready = true; }); });
    check(wait_for([&] { return ready.load(); }, 5), "the server comes up");
    check(wait_for([&] { return seen(kWheelSpeeds) > 20; }, 10), "the unit's frames are on the rx topic");
    check(seen(can_id::kEngineTorque) > 20, "and its neighbours'");

    const auto call = [&](const std::string& method, const nlohmann::json& params) {
        const nlohmann::json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return nlohmann::json::parse(server.dispatcher().handleLine(request.dump()));
    };
    const auto set = [&](const std::string& name, double value) {
        const auto answer = call("set", {{"name", name}, {"value", value}});
        check(!answer.contains("error"), name + " is set: " + answer.dump());
    };
    const auto speed = [&] {
        return call("status", nlohmann::json::object())["result"]["car"]["speed_kmh"].get<double>();
    };
    set("driver.cruise", 30);
    check(wait_for([&] { return speed() > 10; }, 20), "the driver drives off");
    set("driver.cruise", 0);
    set("driver.brake", 0.3);
    check(wait_for([&] { return speed() < 1; }, 10), "and stops");

    set("send.dme", 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int before = seen(can_id::kEngineTorque);
    const auto received = [&] {
        return call("status", nlohmann::json::object())["result"]["can"][0]["received"].get<uint64_t>();
    };
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    check(seen(can_id::kEngineTorque) == before, "the DME is silent once it is switched off");

    pub_sub::ZenohPublisher<::CanFrame> publisher(options.config.can[0].bridge.txKey);
    set("send.gearbox", 0);
    set("send.cas", 0);
    set("send.others", 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const uint64_t quiet = received();
    helpers::CanFrame frame{};
    frame.id = can_id::kEngineTorque;
    frame.len = 8;
    const bool reached = wait_for(
        [&] {
            pub_sub::toCapnp(frame, publisher.fields());
            publisher.put();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return received() > quiet + 5;
        },
        5);
    check(reached, "a DME on the tx topic reaches the unit");

    server.stop();
    loop.join();
    std::fprintf(stderr, "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
