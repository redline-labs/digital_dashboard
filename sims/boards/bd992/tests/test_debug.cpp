// The BD992 under the shared debugger (host/debug), through its agent methods as an agent would call them, on the
// vendor's .timg: a breakpoint at the application's entry (taken from the container), the registers and disassembly
// of the core that stopped, a step; a data watch that stops on the boot monitor's first write to a PL UART's line
// control register, read back in the target's byte order; and a snapshot that replays the same. Skipped without
// BD992_TIMG.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "bd992/top/served.h"
#include "mctest/test.h"
#include "timg/timg.h"

using json = nlohmann::json;

namespace {

struct Fixture {
    std::unique_ptr<sim::bd992::Bd992Served> device;
    agent_control::Dispatcher dispatcher{"bd992_sim"};
    uint32_t entry = 0;
    int id = 0;

    bool open() {
        const char* timg = std::getenv("BD992_TIMG");
        if (!timg || !*timg) {
            return false;
        }
        std::ifstream in(timg, std::ios::binary);
        const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), {});
        sim::firmware::timg::Image image;
        if (sim::firmware::timg::parse(file, &image) != sim::firmware::timg::Error::None) {
            return false;
        }
        entry = image.sub.entry;
        sim::bd992::Bd992Options o;
        o.timg = timg;
        o.allow_write = true;
        device = std::make_unique<sim::bd992::Bd992Served>(o);
        device->register_methods(dispatcher, sim::common::ServerHooks{});  // stepped: run is the agent's
        return true;
    }

    json call(const std::string& method, json params = json::object()) {
        const json request{{"jsonrpc", "2.0"}, {"id", ++id}, {"method", method}, {"params", params}};
        const json reply = json::parse(dispatcher.handleLine(request.dump()));
        if (reply.contains("error")) {
            std::fprintf(stderr, "%s: %s\n", method.c_str(), reply["error"].dump().c_str());
        }
        return reply.value("result", json());
    }
};

#define NEED_TIMG(f)                           \
    Fixture f;                                 \
    if (!f.open()) {                           \
        mctest::skip("BD992_TIMG not set");    \
        return;                                \
    }

std::string hex(uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%x", v);
    return text;
}

}  // namespace

TEST(bd992_debug_break_at_the_application_entry_and_step) {
    NEED_TIMG(f);
    CHECK(f.call("hello")["cpu"] == "armv7");
    const json b = f.call("break", {{"pc", hex(f.entry)}});
    CHECK(b.contains("id"));
    const json r = f.call("run", {{"seconds", 3.0}});
    CHECK(r["reason"] == "break");
    CHECK_EQ(r["pc"].get<uint64_t>(), uint64_t(f.entry));
    const json regs = f.call("registers");
    CHECK_EQ(regs["pc"].get<uint64_t>(), uint64_t(f.entry));
    CHECK_EQ(regs["core"].get<unsigned>(), 0u);  // core 0 starts the application; core 1 waits for it
    const json dis = f.call("disasm", {{"count", 2}});
    CHECK(dis.is_array() && dis.size() == 2 && dis[0]["text"].get<std::string>() != "??");
    f.call("clear", {{"all", true}});
    const json s = f.call("step", {{"count", 1}});
    CHECK(s["reason"] == "step");
    CHECK(f.call("registers")["pc"].get<uint64_t>() != uint64_t(f.entry));
}

TEST(bd992_debug_watch_stops_on_the_monitors_uart_write) {
    NEED_TIMG(f);
    // PL UART 1's line control register: the monitor sets DLAB to program its divisor
    const json w = f.call("watch", {{"name", "0x83C1000C"}, {"on", "write"}});
    CHECK(w.contains("id"));
    const json r = f.call("run", {{"seconds", 1.0}});
    CHECK(r["reason"] == "watch");
    CHECK_EQ(r.value("id", -1), w.value("id", -2));
    const json v = f.call("read", {{"names", {"0x83C1000C", "pl_configured", "core"}}});
    CHECK_EQ(v["values"]["0x83C1000C"].get<double>(), 128.0);
    CHECK_EQ(v["values"]["pl_configured"].get<double>(), 1.0);  // the bitstream went first
    // a 32-bit name reads little-endian: the DDR word at the vector table is what the bytes say
    f.call("set", {{"name", "0x00001000.l"}, {"value", 0x11223344}});
    const json bytes = f.call("read", {{"names", {"0x00001000", "0x00001003", "0x00001000.l"}}});
    CHECK_EQ(bytes["values"]["0x00001000"].get<double>(), double(0x44));
    CHECK_EQ(bytes["values"]["0x00001003"].get<double>(), double(0x11));
    CHECK_EQ(bytes["values"]["0x00001000.l"].get<double>(), double(0x11223344));
}

TEST(bd992_debug_snapshot_restore_replays_the_same) {
    NEED_TIMG(f);
    f.call("run", {{"seconds", 0.2}});
    f.call("snapshot", {{"name", "a"}});
    f.call("run", {{"seconds", 0.1}});
    const json first = f.call("read", {{"names", {"pc", "r0", "sp", "t"}}});
    CHECK(f.call("restore", {{"name", "a"}}).is_object());
    f.call("run", {{"seconds", 0.1}});
    const json second = f.call("read", {{"names", {"pc", "r0", "sp", "t"}}});
    CHECK(first["values"] == second["values"]);
}
