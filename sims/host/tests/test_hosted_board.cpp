// What every board gets from its BoardSpec (host/board.h): complete settings, signals by name within their range, the
// agent methods for CAN and serial ports, and the serve config's keys. The board is made up here.
#include <any>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "agent_control/dispatcher.h"
#include "host/candump.h"
#include "host/hosted_board.h"
#include "mctest/test.h"

using namespace sim::common;

namespace {

constexpr uint64_t kHz = 8'000'000;

struct Device {
    double volts = 12;
    bool stuck = false;
    CanBus buses[2];
    std::vector<uint8_t> sent[2];      // by the device, not yet taken
    std::vector<uint8_t> received[2];  // from outside
};

using S = Signal<Device>;
constexpr S kVolts{.name = "supply.v",
                   .unit = "V",
                   .read = [](Device& d, size_t) { return d.volts; },
                   .write =
                       [](Device& d, size_t, double value) {
                           if (d.stuck) {
                               return std::string("it is stuck");
                           }
                           d.volts = value;
                           return std::string();
                       },
                   .low = 0,
                   .high = 20};
constexpr S kCount{.name = "count", .unit = "", .read = [](Device&, size_t which) { return double(which); }, .which = 7};
constexpr std::array kSignals{kVolts, kCount};

// ---- the tables are checked by the compiler
static_assert(signals_are_sound(kSignals));
static_assert(!signals_are_sound(std::array{kCount, kCount}), "a name twice");
static_assert(!signals_are_sound(std::array{S{}}), "no name");
static_assert(IndexedName("out[", 7, "].v").view() == "out[7].v" && IndexedName("key", 120).view() == "key120" &&
              IndexedName("", 0).view() == "0");
static_assert(indexed_names<3>("can", ".sent")[2].view() == "can3.sent" && joined(kSignals, std::array{kCount}).size() == 3);
static_assert(!signals_are_sound(std::array{S{.name = "x", .unit = ""}}), "cannot be read");
static_assert(!signals_are_sound(std::array{S{.name = "x", .unit = "", .read = kVolts.read, .write = kVolts.write}}),
              "can be set, to nothing");

class Target final : public DebugTarget {
   public:
    explicit Target(Device& device) {
        set_signals(Signals(device, kSignals));
    }
    uint64_t t = 0;
    int resets = 0;
    std::string cpu() const override { return "none"; }
    int address_digits() const override { return 4; }
    double seconds() const override { return double(t) / double(kHz); }
    uint64_t now() const override { return t; }
    uint64_t ticks(double s) const override { return uint64_t(s * double(kHz)); }
    uint64_t pc() const override { return 0x100; }
    uint64_t stack_pointer() const override { return 0; }
    json registers() const override { return json::object(); }
    std::optional<uint64_t> read_register(const std::string&) const override { return std::nullopt; }
    bool write_register(const std::string&, uint64_t) override { return false; }
    bool peek(uint64_t, uint8_t*, size_t) override { return false; }
    bool poke(uint64_t, const uint8_t*, size_t) override { return false; }
    Decoded decode(uint64_t) override { return {}; }
    void watch_pc(uint64_t, bool) override {}
    void skip_pc_once(uint64_t) override {}
    int add_data_watch(uint64_t, uint64_t, bool, bool, DataWatchFn) override { return 0; }
    void remove_data_watch(int) override {}
    TargetStop run_until(uint64_t tick) override {
        t = std::max(t, tick);
        return {};
    }
    TargetStop step_instruction(uint64_t) override { return {}; }
    bool stepped() const override { return true; }
    void clear_exit() override {}
    void reset() override { resets++; }
    std::vector<uint64_t> return_addresses() override { return {}; }
    std::any snapshot() override { return {}; }
    void restore(const std::any&) override {}
    const Symbols& symbols() const override { return symbols_; }

   private:
    Symbols symbols_;
};

class MadeUp final : public Board {
   public:
    Device device;
    Target cpu{device};
    DebugTarget& target() override { return cpu; }
    Engine engine() const override { return Engine::Block; }
    void add_timed(std::shared_ptr<Timed>) override {}
    CanBus& can_bus(size_t port) override { return device.buses[port]; }
    CanStatus can_status(size_t port) const override {
        return port == 0 ? CanStatus{500'000, 1, 2, 3} : CanStatus{250'000, 4, 5, std::nullopt};
    }
    std::vector<uint8_t> take_serial(size_t port) override { return std::exchange(device.sent[port], {}); }
    void send_serial(size_t port, std::span<const uint8_t> bytes) override {
        device.received[port].insert(device.received[port].end(), bytes.begin(), bytes.end());
    }
    json status() const override { return {{"own", true}}; }
};

std::unique_ptr<Board> make_made_up(const BoardSettings& settings) {
    if (settings.value("image") == "bad") {
        throw std::runtime_error("bad: not an image");
    }
    return std::make_unique<MadeUp>();
}

constexpr std::array kOptions{BoardOption{"image", "The image", true}, BoardOption{"note", "Anything", false, "none"}};
constexpr std::array kPorts{BoardCanPort{"CAN1", "can0"}, BoardCanPort{"CAN2", ""}};
constexpr std::array<std::string_view, 2> kSerial{"A", "B"};
constexpr auto kInfos = signal_infos(kSignals);
constexpr BoardSpec kTwoPorts{"madeup", "A board made up here", kOptions, kPorts, kSerial, kInfos, make_made_up, "Made up."};
constexpr BoardSpec kOnePort{"single", "One with less on it", kOptions, std::span(kPorts).first(1), {}, {}, make_made_up};
static_assert(board_is_sound(kTwoPorts) && board_is_sound(kOnePort));

constexpr BoardSpec with_options(std::span<const BoardOption> options) {
    BoardSpec spec = kTwoPorts;
    spec.options = options;
    return spec;
}
constexpr std::array kTwice{BoardOption{"image", ""}, BoardOption{"image", ""}};
constexpr std::array kPointlessDefault{BoardOption{"image", "", true, "x"}};
constexpr std::array kOnlyOptional{BoardOption{"extra", "Not needed"}};
constexpr std::array kHostsOwn{BoardOption{"engine", ""}};
static_assert(!board_is_sound(with_options(kPointlessDefault)), "required, and has a default");
static_assert(!board_is_sound(with_options(kTwice)) && !board_is_sound(with_options(kHostsOwn)) &&
              !board_is_sound(with_options({})));

struct Hosted {
    HostedBoard board;
    agent_control::Dispatcher dispatcher{"madeup_sim"};
    explicit Hosted(const BoardSpec& spec = kTwoPorts) : board(spec, {.values = {{"image", "x"}}}) {
        board.register_methods(dispatcher, ServerHooks{});
    }
    MadeUp& made_up() {
        return dynamic_cast<MadeUp&>(board.board());
    }
    json call(const std::string& method, const json& params = json::object()) {
        const json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(dispatcher.handleLine(request.dump()));
    }
    json result(const std::string& method, const json& params = json::object()) {
        return call(method, params).value("result", json());
    }
    bool refused(const std::string& method, const json& params) {
        const json reply = call(method, params);
        return reply.contains("error") && reply["error"]["data"].value("reason", "") == "BAD_PARAMS";
    }
};

template <class Error>
std::string refusal(const std::map<std::string, std::string>& values) {
    try {
        make_board(kTwoPorts, {.values = values});
    } catch (const Error& e) {
        return e.what();
    } catch (const std::exception& e) {
        return std::string("another kind: ") + e.what();
    }
    return {};
}

CanFrame frame(uint32_t id) {
    CanFrame f{};
    f.id = id;
    f.len = 1;
    f.data[0] = 0xAB;
    return f;
}

// The device's side of a bus.
struct Node final : CanNode {
    std::vector<CanFrame> got;
    bool receive(const CanFrame& f, const CanNode&, uint64_t) override {
        got.push_back(f);
        return true;
    }
};

}  // namespace

TEST(settings_that_make_no_board) {
    CHECK(refusal<SettingsError>({}).starts_with("no image: --image"));
    CHECK(refusal<SettingsError>({{"image", ""}}).starts_with("no image"));
    CHECK(refusal<SettingsError>({{"image", "x"}, {"engine", "steam"}}).starts_with("engine:"));
    CHECK_EQ(refusal<SettingsError>({{"image", "bad"}}), "another kind: bad: not an image");
    for (const char* engine : {"", "interp", "interpreter", "block", "jit"}) {
        CHECK_EQ(refusal<SettingsError>({{"image", "x"}, {"engine", engine}}), "");
    }
    make_board(with_options(kOnlyOptional), {});  // throws if it were needed
}

TEST(the_config_takes_the_options_as_keys) {
    const ServeSchema schema = serve_schema(kTwoPorts);
    CHECK_EQ(schema.app, "madeup_sim");
    const auto config = parse_serve_config(schema, "image: x\nnote: y\nengine: jit\nsymbols: a,b\ncan: {CAN2: {name: can1}}\n");
    CHECK(config && config->device_value("image") == "x" && config->device_value("symbols") == "a,b");
    CHECK(config && config->can.size() == 2 && config->can[1].enabled);
    CHECK(!default_serve_config(schema).can[1].enabled);
    CHECK(!parse_serve_config(schema, "imgae: x\n"));
}

TEST(signals_within_their_range) {
    Hosted h;
    const Signals& s = h.board.board().target().signals();
    CHECK(s.read("supply.v") == 12.0);
    CHECK(s.read("count") == 7.0);
    CHECK(!s.read("nothing"));
    CHECK(s.write("supply.v", 0) == "" && s.write("supply.v", 20) == "" && s.read("supply.v") == 20.0);
    CHECK(s.write("supply.v", 20.001) == "supply.v: 0 to 20 V");
    CHECK(s.write("supply.v", -0.001) == "supply.v: 0 to 20 V");
    CHECK(s.write("supply.v", std::numeric_limits<double>::quiet_NaN()) == "supply.v: 0 to 20 V");
    CHECK(s.write("supply.v", "12") == "" && s.read("supply.v") == 12.0 && s.write("supply.v", 20) == "");
    CHECK(s.write("supply.v", "12 V") == "supply.v: a number" && s.write("supply.v", "") == "supply.v: a number");
    CHECK(s.write("supply.v", nullptr) == "supply.v: a number");
    CHECK(s.write("count", 1) == "count: can only be read" && !s.write("nothing", 1));
    CHECK(s.read("supply.v") == 20.0);
    h.made_up().device.stuck = true;
    CHECK(s.write("supply.v", 5) == "supply.v: it is stuck");

    const json io = h.result("io");
    CHECK_EQ(io.size(), 2u);
    CHECK_EQ(io[0], (json{{"name", "supply.v"}, {"unit", "V"}, {"value", 20.0}, {"settable", true}, {"low", 0.0}, {"high", 20.0}}));
    CHECK(io[1]["settable"] == false && !io[1].contains("low"));
    CHECK_EQ(s.inputs(), (json{{"supply.v", 20.0}}));
    // the debugger's names are the same ones
    CHECK_EQ(h.result("read", {{"names", {"supply.v", "count"}}})["values"], (json{{"supply.v", 20.0}, {"count", 7.0}}));
}

TEST(a_signal_only_some_have) {
    Device with;
    Device without;
    without.volts = 0;
    constexpr S kSome{.name = "some", .unit = "", .read = kVolts.read,
                      .present = [](const Device& d, size_t) { return d.volts > 0; }};
    const std::array table{kSome, kCount};
    CHECK(Signals(with, table).read("some") == 12.0);
    const Signals none(without, table);
    CHECK(!none.read("some") && none.list().size() == 1 && none.read("count") == 7.0);
}

TEST(a_switch_is_set_with_true_or_false) {
    Hosted h;
    const Signals& s = h.board.board().target().signals();
    CHECK(s.write("supply.v", true) == "" && s.read("supply.v") == 1.0);
    CHECK(s.write("supply.v", false) == "" && s.read("supply.v") == 0.0);
}

TEST(a_console_has_the_last_lines) {
    Console console("madeup");
    const auto print = [&](const std::string& port, std::string_view text) {
        for (const char c : text) {
            console.put(port, uint8_t(c));
        }
    };
    using Lines = std::vector<std::string>;
    print("", "one\r\n\n\x01two\nthr");
    CHECK(console.last(50) == (Lines{"one", "two"}));
    print("uart1", "x\n");
    print("", "ee\n");
    CHECK(console.last(2) == (Lines{"uart1: x", "three"}));
    CHECK(console.last(0).empty());
    print("", std::string(5000, '.'));  // never ends
    CHECK_EQ(console.last(1)[0].size(), 4096u);
    for (int k = 0; k < 300; k++) {
        print("", "a\n");
    }
    CHECK_EQ(console.last(1000).size(), 200u);
}

// A controller that models bus time asks the sender how its frames wait: a host's are an adapter's, none replaced.
TEST(a_hosts_frames_wait_in_order) {
    struct Asking final : CanNode {
        bool in_order = false;
        bool one_transmitter = false;
        bool receive(const CanFrame& f, const CanNode& from, uint64_t) override {
            in_order = from.sender_queue() == CanSenderQueue::InOrder;
            one_transmitter = from.transmitter_of(f).kind == CanTransmitter::Kind::Node;
            return true;
        }
    };
    Hosted h;
    Asking port;
    h.made_up().device.buses[0].attach(port);
    h.board.can_send(0, frame(1));
    CHECK(port.in_order && port.one_transmitter);

    CanBus bus;
    Asking replayed;
    bus.attach(replayed);
    CanInjector injector({&bus}, {{0, 0, frame(1)}});
    injector.sync(0);
    CHECK(replayed.in_order && replayed.one_transmitter);
}

TEST(frames_on_the_right_port) {
    Hosted h;
    Node one;
    Node two;
    h.made_up().device.buses[0].attach(one);
    h.made_up().device.buses[1].attach(two);
    CHECK(h.result("can.send", {{"id", 0x10}, {"data", "01"}})["ok"] == true);
    CHECK(h.result("can.send", {{"id", 0x800}, {"port", "CAN2"}})["ok"] == true);
    CHECK(one.got.size() == 1 && one.got[0].id == 0x10 && !one.got[0].isExtended);
    CHECK(two.got.size() == 1 && two.got[0].isExtended);
    h.board.can_send(2, frame(1));  // there is none

    std::vector<uint64_t> at;
    h.board.set_can_sink(1, [&](const CanFrame&, uint64_t us) { at.push_back(us); });
    h.board.set_can_sink(2, {});
    // a month on, where ticks times a million no longer fit
    const uint64_t month = 30ull * 86'400 * kHz + kHz / 2;
    h.made_up().device.buses[1].send(two, frame(0x20), month);
    CHECK(at.size() == 1 && at[0] == 30ull * 86'400 * 1'000'000 + 500'000);

    const json all = h.result("can.recv");
    CHECK_EQ(all["next"], 3);
    CHECK_EQ(all["frames"].size(), 3u);
    CHECK(all["frames"][0]["from_device"] == false && all["frames"][0]["port"] == "CAN1");
    CHECK(all["frames"][2]["from_device"] == true && all["frames"][2]["port"] == "CAN2" && all["frames"][2]["data"] == "AB");
    CHECK_EQ(h.result("can.recv", {{"port", "CAN2"}})["frames"].size(), 2u);
    CHECK_EQ(h.result("can.recv", {{"id", 0x20}})["frames"].size(), 1u);
    CHECK_EQ(h.result("can.recv", {{"since", 1}, {"limit", 1}})["frames"][0]["index"], 1);
    CHECK_EQ(h.result("can.recv", {{"since", 99}})["frames"].size(), 0u);
}

TEST(frames_that_are_none) {
    Hosted h;
    for (const json& params : {json{{"data", "00"}}, json{{"id", 0x2000'0000}}, json{{"id", 0x800}, {"extended", false}},
                               json{{"id", 1ull << 40}}, json{{"id", 1}, {"data", "0"}}, json{{"id", 1}, {"data", "zz"}},
                               json{{"id", 1}, {"data", "001122334455667788"}}, json{{"id", 1}, {"port", "CAN3"}}}) {
        CHECK(h.refused("can.send", params));
    }
    CHECK(h.refused("can.recv", {{"port", "can1"}}));
    CHECK_EQ(h.result("can.recv")["next"], 0);
}

TEST(a_serial_port_from_any_place) {
    Hosted h;
    h.made_up().device.sent[1] = {1, 2, 3};
    CHECK_EQ(h.result("serial", {{"port", "B"}}), (json{{"port", "B"}, {"data", "010203"}, {"next", 3}}));
    h.made_up().device.sent[1] = {4};
    CHECK_EQ(h.result("serial", {{"port", "B"}, {"since", 2}})["data"], "0304");
    CHECK_EQ(h.result("serial", {{"port", "B"}, {"since", 9}}), (json{{"port", "B"}, {"data", ""}, {"next", 4}}));
    CHECK_EQ(h.result("serial")["next"], 0);
    CHECK_EQ(h.result("serial.send", {{"data", "5001"}})["bytes"], 2);
    CHECK(h.made_up().device.received[0] == (std::vector<uint8_t>{0x50, 0x01}) && h.made_up().device.received[1].empty());
    CHECK_EQ(h.result("status")["serial_bytes"], (json{{"A", 0}, {"B", 4}}));
    // taken from the board after every slice of time, asked for or not; and `status` counts what a step sent
    h.made_up().device.sent[0] = {5};
    h.board.run_until(0.001);
    CHECK(h.made_up().device.sent[0].empty());
    h.made_up().device.sent[0] = {6};
    CHECK_EQ(h.result("status")["serial_bytes"]["A"], 2);
    CHECK(h.refused("serial", {{"port", "C"}}));
    CHECK(h.refused("serial.send", {{"port", "C"}, {"data", "00"}}));
    CHECK(h.refused("serial.send", {{"data", ""}}) && h.refused("serial.send", {{"data", "5"}}) &&
          h.refused("serial.send", {{"data", std::string(2 * 65537, '0')}}));
}

TEST(a_full_log_forgets_the_oldest) {
    ByteLog log(3);
    for (uint8_t k = 0; k < 5; k++) {
        log.push(k);
    }
    CHECK_EQ(log.total(), 5u);
    CHECK(log.since(0) == (std::vector<uint8_t>{2, 3, 4}));
    CHECK(log.since(4) == (std::vector<uint8_t>{4}));
    CHECK(log.since(5).empty() && log.since(100).empty());
}

TEST(status_and_what_it_runs) {
    Hosted two;
    const json status = two.result("status");
    CHECK_EQ(status["can"], (json::array({{{"port", "CAN1"}, {"bit_rate", 500'000}, {"sent", 1}, {"received", 2}, {"missed", 3}},
                                         {{"port", "CAN2"}, {"bit_rate", 250'000}, {"sent", 4}, {"received", 5}}})));
    CHECK(status["own"] == true && status["engine"] == "block");
    CHECK_EQ(two.board.info(), (json{{"image", "x"}, {"note", "none"}, {"engine", "block"}, {"symbol_files", json::array()}}));
    CHECK(two.board.can_bitrate(1) == 250'000 && two.board.can_bitrate(2) == 0);
    two.call("reset");
    CHECK_EQ(two.made_up().cpu.resets, 1);

    // a board with one port has it flat; what a board has not, has no methods
    Hosted one(kOnePort);
    CHECK_EQ(one.result("status")["can"]["received"], 2);
    CHECK(one.call("serial").contains("error") && one.call("io").contains("error"));
}

TEST(the_list_says_what_a_board_takes) {
    const json spec = to_json(kTwoPorts);
    CHECK_EQ(spec["app"], "madeup_sim");
    CHECK_EQ(spec["options"][0], (json{{"key", "image"}, {"help", "The image"}, {"required", true}}));
    CHECK_EQ(spec["can"][1], (json{{"port", "CAN2"}, {"bus", ""}}));
    CHECK_EQ(spec["signals"][0]["high"], 20.0);
    CHECK_EQ(spec["notes"], "Made up.");
}
