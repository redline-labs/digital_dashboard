// The debugger over a firmware's C: stopping at its lines, stepping by them, and its variables by name. The CPU is made up
// here, so that where every line begins and what every register holds is known.
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "host/debug/methods.h"
#include "host/debug/names.h"
#include "host/debug/session.h"
#include "mctest/test.h"

using namespace sim::common;
using json = nlohmann::json;

namespace {

// Every instruction is two bytes long and takes a tick.
struct Op {
    enum class Kind : uint8_t { Nop, Set, Add, Store, Call, Return, Jump, IfZero } kind = Kind::Nop;
    size_t reg = 0;
    uint32_t value = 0;  // or an address
};

constexpr uint32_t kRam = 0x1000;
constexpr uint32_t kHandler = 0x300;

class Target final : public DebugTarget {
   public:
    using K = Op::Kind;
    std::map<uint64_t, Op> code{
        // main
        {0x100, {K::Set, 1, 5}},
        {0x102, {K::Store, 1, kRam}},  // x = 5;
        {0x104, {K::Set, 0, 2}},
        {0x106, {K::Call, 0, 0x200}},
        {0x108, {K::Nop}},             // down(2);
        {0x10A, {K::IfZero, 1, 0x112}},
        {0x10C, {K::IfZero, 0, 0x110}},  // if (x != 0 && y != 0) {
        {0x10E, {K::Nop}},
        {0x110, {K::Set, 2, 7}},       // z = 7;
        {0x112, {K::Return}},
        // down
        {0x200, {K::IfZero, 0, 0x208}},  // if (n != 0) {
        {0x202, {K::Add, 0, 0xFFFF}},
        {0x204, {K::Call, 0, 0x200}},    // down(n - 1);
        {0x206, {K::Nop}},
        {0x208, {K::Return}},
        // an interrupt's
        {kHandler, {K::Add, 3, 1}},
        {kHandler + 2, {K::Return}},
        // nobody's
        {0x400, {K::Call, 0, 0x100}},
        {0x402, {K::Jump, 0, 0x402}},
    };
    std::vector<uint8_t> ram = std::vector<uint8_t>(64);
    std::vector<uint32_t> r = std::vector<uint32_t>(4);
    std::vector<uint64_t> stack;
    uint64_t at = 0x400;
    uint64_t time = 0;
    std::set<uint64_t> interrupt_at;  // before the instruction there, once
    std::set<uint64_t> watched;

    std::string cpu() const override { return "none"; }
    int address_digits() const override { return 4; }
    bool little_endian() const override { return true; }
    double seconds() const override { return double(time) / 1e3; }
    uint64_t now() const override { return time; }
    uint64_t ticks(double s) const override { return uint64_t(s * 1e3); }
    uint64_t pc() const override { return at; }
    uint64_t stack_pointer() const override { return kRam + 0x100 - 2 * stack.size(); }
    json registers() const override { return json::object(); }
    std::optional<uint64_t> read_register(const std::string& name) const override {
        if (name == "sp") {
            return kRam + 0x20;
        }
        return name.size() == 2 && name[0] == 'r' && name[1] >= '0' && name[1] < '4' ? std::optional<uint64_t>(r[size_t(name[1] - '0')])
                                                                                    : std::nullopt;
    }
    bool write_register(const std::string&, uint64_t) override { return false; }
    bool peek(uint64_t address, uint8_t* out, size_t size) override {
        if (address < kRam || address + size > kRam + ram.size()) {
            return false;
        }
        std::copy_n(ram.begin() + ptrdiff_t(address - kRam), size, out);
        return true;
    }
    bool poke(uint64_t address, const uint8_t* in, size_t size) override {
        if (address < kRam || address + size > kRam + ram.size()) {
            return false;
        }
        std::copy_n(in, size, ram.begin() + ptrdiff_t(address - kRam));
        return true;
    }
    Decoded decode(uint64_t address) override {
        const auto it = code.find(address);
        Decoded out;
        out.length = 2;
        out.valid = it != code.end();
        out.call = out.valid && it->second.kind == K::Call;
        out.ret = out.valid && it->second.kind == K::Return;
        return out;
    }
    void watch_pc(uint64_t pc, bool on) override {
        if (on) {
            watched.insert(pc);
        } else {
            watched.erase(pc);
        }
    }
    void skip_pc_once(uint64_t pc) override { skip_ = pc; }
    int add_data_watch(uint64_t, uint64_t, bool, bool, DataWatchFn) override { return 1; }
    void remove_data_watch(int) override {}
    TargetStop run_until(uint64_t tick) override {
        while (time < tick) {
            if (watched.contains(at) && skip_ != at) {
                return {TargetStopKind::PcWatch, at};
            }
            step_instruction(1);
        }
        return {TargetStopKind::Time, at};
    }
    TargetStop step_instruction(uint64_t) override {
        skip_.reset();
        time++;
        interrupted_ = interrupt_at.erase(at) != 0;
        if (interrupted_) {
            stack.push_back(at);
            at = kHandler;
            return {TargetStopKind::Time, at};
        }
        const Op op = code.at(at);
        uint64_t next = at + 2;
        switch (op.kind) {
            case K::Nop: break;
            case K::Set: r[op.reg] = op.value; break;
            case K::Add: r[op.reg] = (r[op.reg] + op.value) & 0xFFFF; break;
            case K::Store:
                ram[op.value - kRam] = uint8_t(r[op.reg]);
                ram[op.value - kRam + 1] = uint8_t(r[op.reg] >> 8);
                break;
            case K::Call:
                stack.push_back(next);
                next = op.value;
                break;
            case K::Return:
                next = stack.back();
                stack.pop_back();
                break;
            case K::Jump: next = op.value; break;
            case K::IfZero: next = r[op.reg] == 0 ? op.value : next; break;
        }
        at = next;
        return {TargetStopKind::Time, at};
    }
    bool stepped() const override { return true; }
    bool interrupted() const override { return interrupted_; }
    void clear_exit() override {}
    void reset() override {}
    std::vector<uint64_t> return_addresses() override { return {}; }
    std::any snapshot() override { return {}; }
    void restore(const std::any&) override {}
    const Symbols& symbols() const override { return symbols_; }
    std::string firmware() const override { return "mine"; }

   private:
    Symbols symbols_;
    std::optional<uint64_t> skip_;
    bool interrupted_ = false;
};

const json kSource = json::parse(R"json({
  "firmware": "mine",
  "functions": [
    {"address": 256, "name": "main", "code": [[256, 275]],
     "c": "void main(void) {\n  x = 5;\n  down(2);\n  if (x != 0 && y != 0) {\n    z = 7;\n  }\n  return;\n}",
     "statements": [[256, 259, 2, true], [260, 265, 3, true], [266, 267, 4, true], [268, 271, 4, false], [272, 273, 5, true],
                    [274, 275, 7, true]],
     "variables": [
       {"name": "y", "type": "int16_t", "holders": [{"code": [[256, 265]], "registers": ["R0"]}]},
       {"name": "x", "type": "uint8_t", "holders": [{"code": [[274, 275]], "registers": ["r1"]}]},
       {"name": "wide", "type": "uint32_t", "holders": [{"code": [[256, 275]], "registers": ["r2", "r3"]}]},
       {"name": "kept", "type": "int16_t", "holders": [{"code": [[256, 275]], "stack": "sp", "offset": -2}]}]},
    {"address": 512, "name": "down", "code": [[512, 521]],
     "c": "void down(int16_t n) {\n  if (n != 0) {\n    down(n - 1);\n  }\n  return;\n}",
     "statements": [[512, 513, 2, true], [514, 519, 3, true], [520, 521, 5, true]], "variables": []},
    {"address": 768, "name": "tick", "code": [[768, 771]], "c": "void tick(void) {\n  ticks++;\n}",
     "statements": [[768, 769, 2, true], [770, 771, 3, true]], "variables": []}],
  "data": [[4096, "x", "int16_t"], [4098, "mode", "MODE"], [4100, "both", "both_t"], [4108, "where", "both_t *"],
           [4112, "ratio", "float"]],
  "types": {
    "int16_t": {"kind": "signed", "size": 2}, "uint8_t": {"kind": "unsigned", "size": 1},
    "uint32_t": {"kind": "unsigned", "size": 4}, "float": {"kind": "float", "size": 4},
    "MODE": {"kind": "enum", "size": 2, "values": [["OFF", 0], ["FAST", 1], ["LOUD", 4]]},
    "int16_t [3]": {"kind": "array", "size": 6, "of": "int16_t", "count": 3},
    "both_t": {"kind": "struct", "size": 8, "members": [["low", "uint8_t", 0], ["list", "int16_t [3]", 2]]},
    "both_t *": {"kind": "pointer", "size": 2, "of": "both_t"}}
})json");

int stop(Debugger& debugger, const std::string& at, const std::string& condition = "") {
    return debugger.add_break(at, condition, Debugger::Action::Stop, {}, 0);
}

struct Debugging {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("test-source-" + std::to_string(::getpid()) + ".json");
    Target target;
    DebugSession session{target};

    explicit Debugging(const json& source = kSource) {
        write(source);
        load_source(target, {path.string()});
    }
    ~Debugging() {
        std::filesystem::remove(path);
    }
    Debugging(const Debugging&) = delete;
    Debugging& operator=(const Debugging&) = delete;

    void write(const json& source) const {
        std::ofstream(path) << source;
    }
    std::string stop_at(const std::string& what) {
        const int id = stop(session.debugger(), what);
        const RunResult r = session.run_for(1);
        session.debugger().clear(id);
        return r.reason + " " + r.where;
    }
    std::string step(bool over, int count = 1) {
        const RunResult r = session.step_lines(count, over);
        return r.reason + " " + r.where;
    }
    // A value as C has it, or why there is none
    std::string value(const std::string& name) {
        std::string error;
        const auto v = target.source()->evaluate(target, name, error);
        return v ? target.source()->show(target, *v).dump() : "none: " + error;
    }
};

std::string refusal(const auto& f) {
    try {
        f();
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(a_breakpoint_at_a_line) {
    Debugging d;
    CHECK_EQ(d.stop_at("main:5"), "break main:5");
    CHECK_EQ(d.target.at, 0x110U);
    CHECK(d.target.watched.empty());
    // a line without code is the next that has some
    Debugger& debugger = d.session.debugger();
    CHECK_EQ(debugger.where_of(stop(debugger, "main:6")), "main:7");
    CHECK_EQ(debugger.where_of(stop(debugger, "main:1")), "main:2");
    CHECK(refusal([&] { stop(debugger, "main:8"); }).contains("no code"));
    CHECK(refusal([&] { stop(debugger, "nothing:2"); }).contains("nothing"));
    // both parts of a line may be watched for, but it is stopped at once
    CHECK_EQ(debugger.where_of(stop(debugger, "main:4")), "main:4");
    CHECK(d.target.watched.contains(0x10A) && !d.target.watched.contains(0x10C));
}

TEST(a_line_that_begins_in_two_places_stops_at_both) {
    json source = kSource;
    source["functions"][0]["statements"][3][3] = true;
    Debugging d(source);
    Debugger& debugger = d.session.debugger();
    const int line = stop(debugger, "main:4");
    const int second = stop(debugger, "0x10C");
    CHECK(d.target.watched == (std::set<uint64_t>{0x10A, 0x10C}));
    debugger.clear(line);
    CHECK(d.target.watched == (std::set<uint64_t>{0x10C}));  // the other's still
    debugger.clear(second);
    CHECK(d.target.watched.empty());
}

TEST(stepping_over_a_call) {
    Debugging d;
    CHECK_EQ(d.stop_at("main"), "break main:2");
    CHECK_EQ(d.step(true), "step main:3");
    CHECK_EQ(d.target.ram[0], 5U);  // the line before is done
    CHECK_EQ(d.step(true), "step main:4");
    CHECK_EQ(d.target.stack.size(), 1U);
    CHECK_EQ(d.step(true), "step main:5");  // not at the second half of the condition
    CHECK_EQ(d.step(true, 1), "step main:7");
}

TEST(stepping_into_a_call_and_out_of_it) {
    Debugging d;
    d.stop_at("main:3");
    CHECK_EQ(d.step(false), "step down:2");
    CHECK_EQ(d.step(false), "step down:3");
    CHECK_EQ(d.step(false), "step down:2");  // it calls itself
    CHECK_EQ(d.target.stack.size(), 3U);
    CHECK_EQ(d.step(false, 2), "step down:2");
    CHECK_EQ(d.step(false), "step down:5");
    CHECK_EQ(d.step(false), "step down:5");  // of the one that called: the rest of line 3 is no new line
    CHECK_EQ(d.target.stack.size(), 3U);
    CHECK_EQ(d.step(false, 2), "step main:4");
}

TEST(stepping_over_a_call_of_itself_ends_in_the_same_one) {
    Debugging d;
    d.stop_at("down:3");
    CHECK_EQ(d.step(true), "step down:5");
    CHECK_EQ(d.target.stack.size(), 2U);
    d.target.at = 0x204;
    d.target.r[0] = 2;
    CHECK_EQ(d.session.step(1, true).pc, 0x206U);  // by instructions as well
    CHECK_EQ(d.target.stack.size(), 2U);
}

TEST(an_interrupt_is_not_stepped_into) {
    Debugging d;
    d.stop_at("main");
    d.target.interrupt_at = {0x102, 0x202};
    CHECK_EQ(d.step(true), "step main:3");
    CHECK_EQ(d.target.r[3], 1U);
    CHECK_EQ(d.step(true), "step main:4");
    CHECK_EQ(d.target.r[3], 2U);
}

TEST(a_breakpoint_inside_what_is_stepped_over_stops) {
    Debugging d;
    d.stop_at("main:3");
    stop(d.session.debugger(), "down:5");
    CHECK_EQ(d.step(true), "break down:5");
    d.target.interrupt_at = {d.target.at};
    d.session.debugger().clear_all();
    stop(d.session.debugger(), "tick:3");
    CHECK_EQ(d.step(true), "break tick:3");
}

TEST(a_breakpoint_where_a_call_returns_to_stops_and_stays) {
    Debugging d;
    d.stop_at("main:3");
    const int id = stop(d.session.debugger(), "0x108");
    const RunResult r = d.session.step_lines(1, true);
    CHECK(r.reason == "break" && r.id == id && r.pc == 0x108);
    CHECK(d.target.watched == (std::set<uint64_t>{0x108}));
    CHECK_EQ(d.step(true), "step main:4");
}

TEST(values_as_their_types_have_them) {
    Debugging d;
    const std::vector<uint8_t> bytes{0xFE, 0xFF, 5, 0, 200, 0, 1, 0, 0xFF, 0xFF, 3, 0, 4, 0x10, 0, 0, 0, 0, 0xC0, 0x3F};
    d.target.poke(kRam, bytes.data(), bytes.size());
    CHECK_EQ(d.value("x"), "-2");
    CHECK_EQ(d.value("mode"), "\"FAST|LOUD\"");
    CHECK_EQ(d.value("both"), R"({"list":[1,-1,3],"low":200})");
    CHECK_EQ(d.value("both.list[1]"), "-1");
    CHECK_EQ(d.value("where"), "\"0x1004 both\"");
    CHECK_EQ(d.value("where->list[2]"), "3");
    CHECK_EQ(d.value("where[0].low"), "200");
    CHECK_EQ(d.value("*where"), d.value("both"));
    CHECK_EQ(d.value("ratio"), "1.5");
    CHECK(d.value("both.list[3]").contains("3 elements"));
    CHECK(d.value("both.nothing").contains("no member nothing"));
    CHECK(d.value("x->low").contains("for a pointer"));
    CHECK_EQ(d.value("nothing"), "none: ");
    for (const char* const no_name : {"", "3", "both.", "both[", "both[x]", "both.list[1", "where->", "a b", "both.list[99999999999]"}) {
        CHECK_EQ(d.value(no_name), "none: ");
    }
    const uint8_t other[] = {9, 0};
    d.target.poke(kRam + 2, other, 2);
    CHECK_EQ(d.value("mode"), "\"FAST|0x8\"");
}

TEST(a_variable_where_something_holds_it) {
    Debugging d;
    d.stop_at("main:3");
    d.target.r = {0xFFFF, 0x105, 0x5678, 0x1234};
    CHECK_EQ(d.value("y"), "-1");
    CHECK_EQ(d.value("wide"), std::to_string(0x12345678));
    const uint8_t kept[] = {0xF0, 0xFF};
    d.target.poke(kRam + 0x1E, kept, 2);
    CHECK_EQ(d.value("kept"), "-16");
    CHECK(d.value("x").contains("nothing holds it"));  // main's own, which goes before the global one
    d.target.at = 0x112;
    CHECK_EQ(d.value("x"), "5");  // the register's low byte
    CHECK(d.value("y").contains("nothing holds it"));
    const json all = d.target.source()->variables(d.target);
    CHECK_EQ(all["x"]["value"], 5);
    CHECK(all["y"].contains("unavailable") && !all["y"].contains("value"));
    d.target.at = 0x200;
    CHECK_EQ(d.value("wide"), "none: ");
}

TEST(c_names_in_conditions_and_writes) {
    Debugging d;
    std::string error;
    CHECK_EQ(set_name(d.target, "both.list[1]", -7, true), "");
    CHECK_EQ(read_name(d.target, "both.list[1]", error).value_or(0), -7.0);
    CHECK(set_name(d.target, "both.list[1]", 40000, true).contains("fits"));
    CHECK(set_name(d.target, "both.list[1]", 1, false).contains("--allow-write"));
    CHECK(!read_name(d.target, "both", error) && error.contains("not a number"));
    const auto extent = memory_extent(d.target, "both.list");
    CHECK(extent && extent->begin == kRam + 6 && extent->end == kRam + 12);

    // a variable of the function it is in, which has no value yet
    stop(d.session.debugger(), "main:3", "y == 0 && both.low == 0 && x == 5");
    stop(d.session.debugger(), "main:3", "y == 1");
    CHECK(refusal([&] { stop(d.session.debugger(), "down:2", "y > 0"); }).contains("unknown name"));
    const RunResult r = d.session.run_for(1);
    CHECK_EQ(r.reason, "time");  // its own x, which nothing holds there, is not the global one
    d.target.at = 0x400;
    d.target.stack.clear();
    const uint8_t where[] = {4, 0x10};
    d.target.poke(kRam + 12, where, 2);
    const int id = stop(d.session.debugger(), "main:3", "where->list[1] == -7 && y == 0");
    CHECK_EQ(d.session.run_for(1).id.value_or(0), id);
}

TEST(a_file_that_is_not_this_firmwares) {
    Debugging d;
    json source = kSource;
    source["firmware"] = "another";
    d.write(source);
    CHECK(refusal([&] { load_source(d.target, {d.path.string()}); }).contains("another firmware"));
    source = kSource;
    source["functions"][0]["statements"][0][2] = 99;
    d.write(source);
    CHECK(refusal([&] { load_source(d.target, {d.path.string()}); }).contains("no line 99"));
    source = kSource;
    source["functions"][0]["variables"][0]["holders"][0].erase("registers");
    d.write(source);
    CHECK(refusal([&] { load_source(d.target, {d.path.string()}); }) != "");
    d.write(json{{"functions", 3}});
    CHECK(refusal([&] { load_source(d.target, {d.path.string()}); }) != "");
    CHECK_EQ(d.target.source()->size(), 3U);  // what was loaded stays
    d.write(json{{"symbols", json::array()}});  // only names is no error
    load_source(d.target, {d.path.string()});
}
