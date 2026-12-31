// The study's methods, asked as an agent asks them, over a small C166 program assembled here.
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "agent_control/dispatcher.h"
#include "annotations/store.h"
#include "c166/language.h"
#include "c166/program.h"
#include "mctest/test.h"
#include "study/methods.h"
#include "study/study.h"

using namespace sim;
using study::json;

namespace {

constexpr std::array<decompile::Range, 1> kRegisters{{{0xF000, 0xF1FF}}};
constexpr c166::LiftContext kPages{.dpp = {0, 0x304, 3, 3}, .near_page = 3, .ext_value = std::nullopt};
constexpr auto kPagePointers = c166::page_pointers(kPages);
constexpr decompile::Language kLanguage = c166::keil_language("test", kRegisters, kPagePointers);
constexpr std::array<decompile::ChipRegister, 2> kNamed{{{"COUNT", 0xF0C0, 2}, {"MODE", 0xF0C2, 1}}};
constexpr decompile::Language kWithNames = [] {
    decompile::Language l = kLanguage;
    l.chip_registers = kNamed;
    return l;
}();

constexpr uint32_t kTask = 0xC0'1000;    // called by nothing
constexpr uint32_t kHelper = 0xC0'1020;  // by the task
constexpr uint32_t kChoice = 0xC0'1040;  // by nothing that is known
constexpr uint32_t kPasses = 0xC0'1080;  // likewise
constexpr uint32_t kTick = 0xC0'10A0;    // by the hardware
constexpr uint32_t kHandsOn = 0xC0'10C0;  // likewise
constexpr uint32_t kRing = 0xC0'10D0;     // by itself
constexpr uint32_t kThrough = 0xC0'10E0;  // by nothing that is known, and what it calls is in a register
constexpr uint32_t kHidden = 0xC0'1100;   // by that, in the simulator
constexpr uint32_t kPushed = 0xC0'1120;   // likewise, by returning to it
constexpr uint32_t kCounts = 0xC0'1130;   // by nothing that is known; it has R7 outlast a call
constexpr uint32_t kLoses = 0xC0'1140;    // likewise
constexpr uint32_t kBetween = 0xC0'1150;  // by that
constexpr uint32_t kChanges = 0xC0'1160;  // by the one between
constexpr uint32_t kLeaps = 0xC0'1170;    // by nothing that is known
constexpr uint32_t kCalls = 0xC0'1180;    // likewise
constexpr uint32_t kLanding = 0xC0'1190;  // by that, and the one before jumps to it
constexpr uint32_t kBoth = 0xC0'11B0;     // by nothing that is known
constexpr uint32_t kTwice = 0xC0'11C0;    // by that, which jumps to it too
constexpr uint32_t kGives = 0xC0'11D0;    // by nothing that is known; it calls the one that calls what is in a register
constexpr uint32_t kStops = 0xC0'11E0;    // by the next, and never comes back
constexpr uint32_t kFails = 0xC0'11F0;    // by that, and by the next
constexpr uint32_t kChecks = 0xC0'1200;   // by nothing that is known; it ends with that call
constexpr uint32_t kAfter = 0xC0'1204;    // likewise, and right behind it
constexpr uint32_t kRunsOn = 0xC0'1210;   // likewise; it ends with a call that does come back
constexpr uint32_t kInto = 0xC0'1214;     // likewise, and right behind that
constexpr uint32_t kUpper = 0xC0'1220;    // by the next, and calls the one between
constexpr uint32_t kUppermost = 0xC0'1230;  // by nothing that is known
constexpr uint32_t kShared = 0xC0'1240;     // by the next, and ends in the one that calls itself
constexpr uint32_t kShares = 0xC0'1250;     // by nothing that is known
const std::map<uint32_t, std::vector<uint16_t>> kCode{
    {kShared, {0xC0FA, 0x10D0}},          // JMPS ring
    {kShares, {0xC0DA, 0x1240, 0x00DB}},  // CALLS shared; RETS
    {kStops, {0x022D, 0xC0DA, 0x11F0, 0xFF0D}},  // JMPR cc_Z, +2; CALLS fails; JMPR to itself
    {kFails, {0xC0DA, 0x11E0, 0x00DB}},          // CALLS stops; RETS
    {kChecks, {0xC0DA, 0x11F0}},                 // CALLS fails
    {kAfter, {0x54E0, 0x00DB}},                  // MOV R4, #5; RETS
    {kRunsOn, {0xC0DA, 0x11C0}},                 // CALLS twice
    {kInto, {0x54E0, 0x00DB}},
    {kUpper, {0xC0DA, 0x1150, 0x00DB}},
    {kUppermost, {0xC0DA, 0x1220, 0x00DB}},
    {kGives, {0xC0DA, 0x10E0, 0x00DB}},         // CALLS through; RETS
    {kBoth, {0xC0DA, 0x11C0, 0xC0FA, 0x11C0}},  // CALLS twice; JMPS twice
    {kTwice, {0xF8F6, 0x8866, 0x00DB}},         // MOV 8866h, R8; RETS
    // MOV R8, #3; JMPS landing
    {kLeaps, {0x38E0, 0xC0FA, 0x1190}},
    {kCalls, {0xC0DA, 0x1190, 0x00DB}},         // CALLS landing; RETS
    {kLanding, {0xF8F6, 0x8866, 0x54E0, 0x00DB}},  // MOV 8866h, R8; MOV R4, #5; RETS
    // MOV R8, 885Ch; CALLS helper; MOV 8866h, R4; RETS
    {kTask, {0xF8F2, 0x885C, 0xC0DA, 0x1020, 0xF4F6, 0x8866, 0x00DB}},
    // MOV R4, F0C0h; ADD R4, R8; RETS
    {kHelper, {0xF4F2, 0xF0C0, 0x4800, 0x00DB}},
    // if (R8 < 4) jump into a table of four at 1050h; each returns another number
    {kChoice, {0xF846, 0x0004, 0x119D, 0x48F0, 0x145C, 0xF406, 0x1050, 0x049C, 0x030D, 0x040D, 0x050D,
               0x060D, 0x54E0, 0x00DB, 0x34E0, 0x00DB, 0x74E0, 0x00DB, 0x24E0, 0x00DB, 0x94E0, 0x00DB}},
    // MOV R8, #C2Ah; MOV R9, #3; CALLS helper; RETS
    {kPasses, {0xF8E6, 0x0C2A, 0x39E0, 0xC0DA, 0x1020, 0x00DB}},
    // CALLS helper; RETS: what it was given in R8 goes on to the helper, and nothing here shows it
    {kHandsOn, {0xC0DA, 0x1020, 0x00DB}},
    // CMP R8, #0; JMPR cc_Z, +3; SUB R8, #1; CALLS itself; RETS
    {kRing, {0x8048, 0x032D, 0x8128, 0xC0DA, 0x10D0, 0x00DB}},
    // CALLI cc_UC, [R8]; MOV R4, [R9]; PUSH R10; PUSH R11; RETS
    {kThrough, {0x08AB, 0x49A8, 0xFAEC, 0xFBEC, 0x00DB}},
    {kHidden, {0x14E0, 0x00CB}},  // MOV R4, #1; RET
    {kPushed, {0x24E0, 0x00DB}},  // MOV R4, #2; RETS
    // MOV R7, R8; CALLS helper; MOV R4, R7; RETS
    {kCounts, {0x78F0, 0xC0DA, 0x1020, 0x47F0, 0x00DB}},
    {kLoses, {0x78F0, 0xC0DA, 0x1150, 0x47F0, 0x00DB}},
    {kBetween, {0xC0DA, 0x1160, 0x00DB}},
    {kChanges, {0x17E0, 0x00DB}},  // MOV R7, #1; RETS
    // PUSH R4; MOV R4, F0C0h; MOV 8866h, R4; POP R4; RETS
    {kTick, {0xF4EC, 0xF4F2, 0xF0C0, 0xF4F6, 0x8866, 0xF4FC, 0x00DB}},
};
bool read(uint32_t address, uint8_t& value) {
    auto it = kCode.upper_bound(address);
    if (it == kCode.begin()) {
        return false;
    }
    --it;
    const uint32_t k = address - it->first;
    if (k / 2 >= it->second.size()) {
        return false;
    }
    value = uint8_t(it->second[k / 2] >> (8 * (k & 1)));
    return true;
}

const annotations::Firmware kFirmware{"box", std::string(64, 'a')};

struct Scratch {
    std::filesystem::path directory;
    Scratch() {
        std::string pattern = (std::filesystem::temp_directory_path() / "study-XXXXXX").string();
        directory = mkdtemp(pattern.data());
    }
    ~Scratch() {
        std::filesystem::remove_all(directory);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// One agent's: a process of its own, as far as the file can tell.
struct Session {
    c166::Program program;
    annotations::Store store;
    study::Study study;
    agent_control::Dispatcher dispatcher{"test"};

    explicit Session(const std::filesystem::path& file, std::vector<uint32_t> roots = {kTask},
                     const decompile::Language& language = kLanguage)
        : program(language, kPages, read), store(file, kFirmware), study(program, {.roots = std::move(roots)}, store) {
        study::register_methods(dispatcher, study);
    }
    json reply(const std::string& method, const json& params) {
        return json::parse(dispatcher.handleLine(
            json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}}.dump()));
    }
    json operator()(const std::string& method, const json& params = json::object()) {
        const json r = reply(method, params);
        if (!r.contains("result")) {
            mctest::check(false, method + ": " + r.dump());
            return json::object();
        }
        return r["result"];
    }
    std::string refusal(const std::string& method, const json& params) {
        const json r = reply(method, params);
        return r.contains("error") ? r["error"].value("message", "?") : "";
    }
    // one edit, or a list of them
    static json batch(const json& edits) {
        return {{"author", "tester"}, {"edits", edits.is_array() ? edits : json::array({edits})}};
    }
    json annotate(const json& edits) {
        return (*this)("annotate", batch(edits));
    }
    std::string refused(const json& edits) {
        return refusal("annotate", batch(edits));
    }
    std::string c(const std::string& at) {
        return (*this)("function", {{"at", at}}).value("c", "");
    }
};
struct Fixture : Scratch, Session {
    Fixture() : Session(directory / "a.db") {}
    std::string file(const char* name) const {
        return (directory / name).string();
    }
};

void says(const std::string& text, const std::string& what) {
    mctest::check(text.contains(what), "\"" + what + "\" in " + text);
}
void silent(const std::string& text, const std::string& what) {
    mctest::check(!text.contains(what), "no \"" + what + "\" in " + text);
}
std::string slurp(const std::string& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

const json kNameHelper{{"kind", "function"}, {"at", "C01020"}, {"name", "scaled"}, {"prototype", "uint16_t scaled(uint16_t offset)"}};
const json kNameInput{{"kind", "data"}, {"at", "C85C"}, {"name", "input"}, {"type", "uint16_t"}};

}  // namespace

TEST(functions_are_found_from_what_calls_them) {
    Fixture s;
    const json status = s("status");
    CHECK_EQ(status["functions"]["found"], 2);
    CHECK_EQ(status["functions"]["named"], 0);
    const json f = s("function", {{"at", "C01020"}, {"disassembly", true}});
    CHECK_EQ(f["called_by"].size(), 1U);
    CHECK_EQ(f["called_by"][0]["at"], "C01000");
    says(f["disassembly"], "C01024  ADD R4, R8");
    // an annotation leads to one that nothing calls
    s.annotate({{{"kind", "function"}, {"at", "C01040"}, {"name", "choice"}}});
    CHECK_EQ(s("status")["functions"]["found"], 3);
}

TEST(what_the_hardware_calls_returns_nothing) {
    const Scratch scratch;
    Session told(scratch.directory / "a.db", {kTick});
    says(told.c("C010A0"), "void func_0x00c010a0(void)");
    Session not_told(scratch.directory / "a.db");
    says(not_told.c("C010A0"), "in_r4");  // it is a guess otherwise
}

TEST(a_register_of_the_chip_has_its_name_until_it_is_given_another) {
    Scratch scratch;
    Session s(scratch.directory / "a.db", {kTask}, kWithNames);
    CHECK(s("function", {{"at", "C01020"}})["c"].get<std::string>().contains("COUNT"));
    CHECK_EQ(s("xrefs", {{"at", "COUNT"}})["count"], 1);
    CHECK_EQ(s("status")["data"], 0);  // nobody has said anything
    s.annotate({{"kind", "data"}, {"at", "F0C0"}, {"name", "speed_timer"}, {"type", "uint16_t"}});
    const std::string c = s("function", {{"at", "C01020"}})["c"];
    CHECK(c.contains("speed_timer") && !c.contains("COUNT"));
    CHECK(s.refusal("xrefs", {{"at", "COUNT"}}).contains("COUNT"));
    // over both of them
    s.annotate({{"kind", "data"}, {"at", "F0C0"}, {"name", "both"}, {"type", "uint32_t"}});
    CHECK(s.refusal("xrefs", {{"at", "MODE"}}).contains("MODE"));
    for (const int change : {2, 1}) {
        s("undo", {{"change", change}, {"author", "tester"}});
    }
    CHECK_EQ(s("xrefs", {{"at", "COUNT"}})["count"], 1);
}

TEST(an_argument_that_is_only_handed_on) {
    Fixture t;
    t.annotate({{"kind", "function"}, {"at", "C010C0"}, {"name", "hands_on"}});
    says(t.c("hands_on"), "hands_on(int16_t param_1)");
    says(t.c("hands_on"), "func_0x00c01020(param_1)");
    // what the callee is said to take goes before what was found
    t.annotate({{"kind", "function"}, {"at", "C01020"}, {"prototype", "uint16_t f(uint16_t a, uint16_t b)"}});
    says(t.c("hands_on"), "func_0x00c01020(param_1,param_2)");
    t("undo", {{"change", 2}, {"author", "tester"}});
    says(t.c("hands_on"), "func_0x00c01020(param_1)");
    // a name does not have everything looked at again, and what was found is still known
    t.annotate({{"kind", "function"}, {"at", "C01020"}, {"name", "scaled"}});
    says(t.c("hands_on"), "scaled(param_1)");
}

// The first look at it shows no function that it calls, and there is no second: its callers need what that one found.
TEST(an_argument_for_one_that_calls_through_a_pointer) {
    Fixture t;
    t.annotate({{"kind", "function"}, {"at", "C011D0"}, {"name", "gives"}});
    const std::string c = t.c("gives");
    says(c, "gives(uint16_t param_1,undefined2 param_2)");
    says(c, "func_0x00c010e0(param_1,param_2);");
}

TEST(a_function_that_calls_itself) {
    Fixture s;
    s.annotate({{"kind", "function"}, {"at", "C010D0"}, {"name", "ring"}});
    const std::string c = s.c("ring");
    says(c, "param_1 + -1");
    CHECK_EQ(s.c("ring"), c);
}

TEST(a_jump_to_a_function_that_is_found_later) {
    Fixture s;
    s.annotate({{"kind", "function"}, {"at", "C01170"}, {"name", "leaps"}});
    const std::string alone = s.c("leaps");
    silent(alone, "func_0x00c01190");
    s.annotate({{"kind", "function"}, {"at", "C01180"}, {"name", "calls"}});
    const std::string knows = s.c("leaps");
    says(knows, "func_0x00c01190(3)");
    CHECK_EQ(s("function", {{"at", "C01190"}})["called_by"].size(), 2U);
    // the same to one that comes to it with all of it said
    CHECK_EQ(Session(s.directory / "a.db").c("leaps"), knows);
    // nor does it forget over a change that is about something else
    s.annotate(kNameInput);
    CHECK_EQ(s.c("leaps"), knows);
    s("undo", {{"change", 2}, {"author", "tester"}});
    CHECK_EQ(s.c("leaps"), alone);
    CHECK_EQ(Session(s.directory / "a.db").c("leaps"), alone);
}

TEST(a_function_that_one_calls_and_jumps_to) {
    Fixture s;
    s.annotate({{"kind", "function"}, {"at", "C011B0"}, {"name", "both"}});
    const std::string c = s.c("both");
    const size_t first = c.find("func_0x00c011c0(");
    CHECK(first != std::string::npos && c.find("func_0x00c011c0(", first + 1) != std::string::npos);
    silent(c, "WARNING");
    CHECK_EQ(s("function", {{"at", "C011C0"}})["called_by"].size(), 1U);
}

// Where one ends with a call and another starts, it goes on in that only if what it calls comes back.
TEST(a_call_right_before_another_function) {
    const Scratch scratch;
    Session s(scratch.directory / "a.db", {kChecks, kAfter, kRunsOn, kInto});
    says(s.c("C01210"), "func_0x00c01214(");
    says(s.c("C01200"), "func_0x00c011f0(");
    says(s.c("C01200"), "does not return");  // it is in a circle, and none of it does
    silent(s.c("C01210"), "does not return");
    silent(s.c("C01200"), "func_0x00c01204(");
}

TEST(one_comes_back_if_all_do_that_it_leads_to) {
    const Scratch scratch;
    Session s(scratch.directory / "a.db", {kUppermost});
    says(s.c("C01230"), "func_0x00c01220(");
    silent(s.c("C01230"), "does not return");
    silent(s.c("C01220"), "does not return");
}

TEST(what_a_register_holds_after_a_call) {
    Fixture s;
    s.annotate({{{"kind", "function"}, {"at", "C01130"}, {"name", "counts"}}, {{"kind", "function"}, {"at", "C01140"}, {"name", "loses"}}});
    says(s.c("counts"), "return param_1;");
    says(s.c("loses"), "extraout_r7");  // for what is called by what it calls
    // what a function is said to take says nothing about what it leaves alone
    s.annotate({{"kind", "function"}, {"at", "C01150"}, {"prototype", "void between(void)"}});
    says(s.c("loses"), "extraout_r7");
    s.annotate({{"kind", "function"}, {"at", "C01020"}, {"prototype", "uint16_t helper(uint16_t a)"}});
    says(s.c("counts"), "return param_1;");
}

// What the simulator would have written: the task and the helper ran, the helper's result was never negative.
std::string recording(const std::string& firmware = kFirmware.hash) {
    common::Profile p;
    p.board = kFirmware.board;
    p.firmware = firmware;
    p.instructions = {{kTask, 5, false, 0},   {kTask + 4, 5, false, 0}, {kTask + 8, 5, false, 0}, {kTask + 12, 5, false, 0},
                      {kHelper, 5, false, 0}, {kThrough, 2, false, 0},  {kThrough + 2, 2, false, 0}, {kHidden, 2, false, 0}};
    p.branches = {{common::Profile::Way::Call, kThrough, kHidden, 2}, {common::Profile::Way::Return, kThrough + 8, kPushed, 2}};
    p.accesses = {{kTask, 0xC85C, 2, false, 5},
                  {kThrough + 2, 0xD000, 2, false, 1},
                  {kThrough + 2, 0xD002, 2, false, 1},
                  {kThrough + 2, 0xD100, 2, false, 1}};
    p.moves = {{0xE040, 0xC85C, 2, 9}};
    return common::to_text(p);
}
void write(const std::string& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}

TEST(what_the_simulator_saw) {
    Fixture s;
    s.annotate({{"kind", "function"}, {"at", "C010E0"}, {"name", "through"}});
    const auto before = s("status")["functions"]["found"].get<int>();
    CHECK(!s("function", {{"at", "through"}}).contains("runs"));
    write(s.file("r"), recording());
    CHECK_EQ(s("runs.add", {{"name", "on the bench"}, {"path", s.file("r")}})["replaced"], false);
    CHECK_EQ(s("status")["runs"], json::array({"on the bench"}));

    // two more functions, which only a register and the stack led to
    CHECK_EQ(s("status")["functions"]["found"].get<int>(), before + 2);
    const json through = s("function", {{"at", "through"}});
    const json calls{{{"at", "C01100"}, {"through", "a pointer"}}, {{"at", "C01120"}, {"through", "a pointer"}}};
    CHECK_EQ(through["calls"], calls);
    CHECK_EQ(s("function", {{"at", "C01100"}})["called_by"][0]["name"], "through");
    // where its pointer went: one array, and another place
    const json data{{{"at", "00D000"}, {"to", "00D002"}, {"use", json::array()}, {"seen", {"read"}}},
                    {{"at", "00D100"}, {"use", json::array()}, {"seen", {"read"}}}};
    CHECK_EQ(through["data"], data);

    const json task = s("function", {{"at", "C01000"}});
    CHECK_EQ(task["runs"]["ran_in"], json::array({"on the bench"}));
    CHECK_EQ(task["runs"]["times"], 5);
    CHECK_EQ(task["runs"]["never_ran"], json::array());
    CHECK_EQ(s("function", {{"at", "C01040"}})["runs"]["ran_in"], json::array());
    CHECK_EQ(through["runs"]["never_ran"], json::array({"C010E4-C010E8"}));

    // a read that was seen, and a copy that no instruction makes
    const json uses = s("xrefs", {{"at", "C85C"}})["references"];
    CHECK_EQ(uses.size(), size_t(2));
    CHECK(uses[0]["from"] == "C01000" && uses[0]["seen"] == 5 && !uses[0].contains("through"));
    CHECK(uses[1]["kind"] == "write" && uses[1]["from"] == "00E040" && uses[1]["seen"] == 9 && uses[1].contains("by"));
    const json written = s("xrefs", {{"at", "C866"}})["references"];
    CHECK(written.size() == 1 && written[0]["seen"] == 0);  // it ran, and yet nothing was seen to be written
    const json pointer = s("xrefs", {{"at", "D002"}})["references"];
    CHECK(pointer.size() == 1 && pointer[0]["through"] == "a pointer" && pointer[0]["name"] == "through");

    const json idle = s("worklist", {{"what", "never_ran"}});
    CHECK(std::ranges::none_of(idle["items"], [](const json& i) { return i["at"] == "C01000" || i["at"] == "C01100"; }));
    CHECK(std::ranges::any_of(idle["items"], [](const json& i) { return i["at"] == "C01120"; }));
}

TEST(runs_come_and_go) {
    Fixture s;
    says(s.refusal("worklist", {{"what", "never_ran"}}), "no runs yet");
    write(s.file("a"), recording());
    common::Profile more = common::profile_from_text(recording());
    more.instructions = {{kTask, 1, false, 0}};
    more.branches.clear();
    write(s.file("b"), common::to_text(more));
    s("runs.add", {{"name", "a"}, {"path", s.file("a")}});
    s("runs.add", {{"name", "b"}, {"path", s.file("b")}});
    CHECK_EQ(s("function", {{"at", "C01000"}})["runs"]["times"], 6);
    const json only = s("runs", {{"only_in", "a"}})["functions"];
    CHECK(std::ranges::any_of(only, [](const json& f) { return f["at"] == "C01020"; }));
    CHECK(std::ranges::none_of(only, [](const json& f) { return f["at"] == "C01000"; }));
    says(s.refusal("runs", {{"only_in", "c"}}), "no run \"c\"");

    // a jump that the C of the function does not have
    CHECK_EQ(s("worklist", {{"what", "problems"}})["left"], 0);
    more.branches = {{common::Profile::Way::Jump, kTask + 4, 0xC0'1200, 1}, {common::Profile::Way::Jump, kTask + 4, kTask + 8, 1}};
    write(s.file("b"), common::to_text(more));
    s("runs.add", {{"name", "b"}, {"path", s.file("b")}});
    const json jumps{{{"from", "C01004"}, {"to", "C01200"}}};
    CHECK_EQ(s("function", {{"at", "C01000"}})["runs"]["not_in_the_c"], jumps);
    CHECK_EQ(s("worklist", {{"what", "problems"}})["items"][0]["seen_to_jump"], jumps);

    // another process sees them, and that one is gone
    Session other(s.directory / "a.db");
    CHECK_EQ(other("runs")["runs"].size(), size_t(2));
    CHECK_EQ(s("runs.add", {{"name", "a"}, {"path", s.file("b")}})["replaced"], true);
    CHECK_EQ(other("function", {{"at", "C01000"}})["runs"]["times"], 2);
    s("runs.remove", {{"name", "a"}});
    CHECK_EQ(other("runs")["runs"].size(), size_t(1));
    CHECK(!other.reply("function", {{"at", "C01100"}}).dump().contains("through"));

    says(s.refusal("runs.remove", {{"name", "a"}}), "no run");
    says(s.refusal("runs.add", {{"name", "../a"}, {"path", s.file("a")}}), "a run's name");
    says(s.refusal("runs.add", {{"name", ""}, {"path", s.file("a")}}), "a run's name");
    says(s.refusal("runs.add", {{"name", "x"}, {"path", s.file("none")}}), "cannot read");
    write(s.file("c"), recording(std::string(64, 'b')));
    says(s.refusal("runs.add", {{"name", "x"}, {"path", s.file("c")}}), "another firmware");
    write(s.file("d"), "nonsense\n");
    says(s.refusal("runs.add", {{"name", "x"}, {"path", s.file("d")}}), "not a profile");
    CHECK_EQ(s("runs")["runs"].size(), size_t(1));
}

TEST(a_prototype_changes_what_its_callers_refer_to) {
    Fixture s;
    s.annotate({{"kind", "function"}, {"at", "C01080"}, {"name", "passes"}});
    CHECK_EQ(s("xrefs", {{"at", "CC2A"}})["count"], 0);  // two numbers, so far
    s.annotate({{"kind", "function"}, {"at", "C01020"}, {"prototype", "uint16_t f(uint16_t *p)"}});
    CHECK_EQ(s("xrefs", {{"at", "CC2A"}})["count"], 1);
}

TEST(a_name_and_a_prototype_show_wherever_it_is_used) {
    Fixture s;
    const json done = s.annotate({kNameHelper, kNameInput});
    CHECK_EQ(done["change"], 1);
    CHECK_EQ(done["edits"], 4);
    says(s.c("scaled"), "uint16_t scaled(uint16_t offset)");
    const json task = s("function", {{"at", "C01000"}});
    says(task["c"], "scaled(input)");
    CHECK_EQ(task["calls"][0]["name"], "scaled");
    CHECK_EQ(task["data"][0]["name"], "input");
    CHECK_EQ(task["data"][0]["use"], json::array({"read"}));
    // the word it has no name for is found by the one the C shows
    CHECK_EQ(s("xrefs", {{"at", "uRam0000c866"}})["at"], "00C866");
}

TEST(the_history_of_one_thing_leaves_out_the_rest_of_its_changes) {
    Fixture s;
    s.annotate({kNameHelper, kNameInput});
    CHECK_EQ(s("history")["changes"][0]["edits"].size(), 4U);
    CHECK(!s("history")["changes"][0].contains("other_edits"));
    const json of_one = s("history", {{"at", "input"}})["changes"][0];
    CHECK_EQ(of_one["edits"].size(), 2U);
    CHECK_EQ(of_one["edits"][0]["key"], "00C85C");
    CHECK_EQ(of_one["other_edits"], 2);
}

TEST(undo_puts_it_back) {
    Fixture s;
    const std::string before = s.c("C01000");
    s.annotate({kNameHelper, kNameInput});
    CHECK(s.c("C01000") != before);
    s("undo", {{"change", 1}, {"author", "tester"}});
    CHECK_EQ(s.c("C01000"), before);
    CHECK_EQ(s("history")["changes"].size(), 2U);
    CHECK_EQ(s("history")["changes"][0]["undoes"], 1);
}

TEST(one_bad_edit_and_nothing_is_changed) {
    Fixture s;
    const std::string before = s.c("C01000");
    const auto with = [](const json& bad) { return json::array({kNameHelper, bad}); };
    says(s.refused(with({{"kind", "data"}, {"at", "C85C"}, {"type", "missing_t"}})), "missing_t");
    says(s.refused(with({{"kind", "function"}, {"at", "C01000"}, {"prototype", "void f(,)"}})), "C01000");
    says(s.refused(with({{"kind", "function"}, {"at", "C02000"}, {"name", "nowhere"}})), "no instruction");
    says(s.refused(with({{"kind", "data"}, {"at", "C85C"}, {"nmae", "x"}})), "nmae");
    says(s.refused(with({{"kind", "data"}, {"at", "C85C"}})), "says nothing");
    says(s.refused(with({{"kind", "thing"}, {"at", "C85C"}, {"name", "x"}})), "thing");
    says(s.refused(with({{"kind", "data"}, {"at", "nonsense"}, {"name", "x"}})), "nonsense");
    says(s.refused(with(5)), "object");
    // what overlaps
    says(s.refused({{{"kind", "data"}, {"at", "C85C"}, {"name", "table"}, {"type", "uint16_t[6]"}},
                    {{"kind", "data"}, {"at", "C866"}, {"name", "last"}, {"type", "uint16_t"}}}), "overlap");
    CHECK_EQ(s("status")["change"], 0);
    CHECK_EQ(s.c("C01000"), before);
}

TEST(what_is_confirmed_is_not_replaced_by_a_guess) {
    Fixture s;
    json confirmed = kNameInput;
    confirmed["status"] = "confirmed";
    CHECK(!s.refused({confirmed}).empty());  // from what?
    confirmed["evidence"] = "it follows the pin";
    s.annotate({confirmed});
    const json other{{"kind", "data"}, {"at", "C85C"}, {"name", "output"}};
    says(s.refused({other}), "confirmed");
    says(s.c("C01000"), "input");
}

TEST(a_local_variable_by_the_name_the_c_shows) {
    Fixture s;
    s.annotate({kNameHelper});
    const json locals = s("function", {{"at", "scaled"}})["locals"];
    const auto local = std::ranges::find_if(locals, [](const json& l) { return !l.contains("parameter"); });
    CHECK(local != locals.end());
    const std::string shown = (*local)["name"];
    const std::string place = (*local)["place"];

    json edit{{"kind", "local"}, {"function", "scaled"}, {"at", shown}, {"name", "reading"}, {"type", "int16_t"}};
    CHECK(!s.annotate({edit}).contains("not_found"));
    says(s.c("scaled"), "int16_t reading;");
    silent(s.c("scaled"), shown + ";");
    // and now by that one
    edit["at"] = "reading";
    edit["name"] = "sample";
    edit.erase("type");
    s.annotate({edit});
    says(s.c("scaled"), "int16_t sample;");
    s("undo", {{"change", 3}, {"author", "tester"}});
    says(s.c("scaled"), "int16_t reading;");

    says(s.refused({{{"kind", "local"}, {"function", "scaled"}, {"at", "offset"}, {"name", "x"}}}), "parameter");
    says(s.refused({{{"kind", "local"}, {"function", "scaled"}, {"at", "nobody"}, {"name", "x"}}}), "nobody");
}

TEST(a_local_variable_that_is_not_there_is_reported_and_kept) {
    Fixture s;
    const json lost{{"kind", "local"}, {"function", "C01020"}, {"at", "register:C@C01024:2"}, {"name", "ghost"}};
    const json done = s.annotate({lost});
    CHECK_EQ(done.value("not_found", json::array()), json::array({{{"function", "C01020"}, {"place", "register:C@C01024:2"}}}));
    CHECK_EQ(s("status")["locals"], 1);
    CHECK_EQ(s("function", {{"at", "C01020"}})["not_found"].size(), 1U);
    const json problems = s("worklist", {{"what", "problems"}});
    CHECK_EQ(problems["items"][0]["at"], "C01020");
}

TEST(an_inline_function_is_still_one) {
    Fixture s;
    // The answer to the first change already knows that the ring, which branches, is a function and not more of this one.
    const json done = s.annotate({{{"kind", "function"}, {"at", "C010D0"}, {"name", "ring"}},
                                  {{"kind", "function"}, {"at", "C01240"}, {"name", "shared"}, {"prototype", "inline void shared(void)"}},
                                  {{"kind", "function"}, {"at", "C01250"}, {"name", "shares"}},
                                  {{"kind", "local"}, {"function", "C01250"}, {"at", "register:C@C01252:2"}, {"name", "ghost"}}});
    CHECK_EQ(done["not_found"].size(), 1U);
    const json f = s("function", {{"at", "shares"}});
    says(f["c"], "ring(");
    silent(f["c"], "shared(");
    CHECK_EQ(s("function", {{"at", "shared"}})["called_by"].size(), 1U);
}

TEST(comments_types_and_what_is_volatile) {
    Fixture s;
    // the struct in it is defined after it
    s.annotate({{{"kind", "type"}, {"at", "all_t"}, {"definition", "struct all_t { pair_t first; uint16_t gap[3]; uint16_t result; };"}},
                {{"kind", "type"}, {"at", "pair_t"}, {"definition", "struct pair_t { uint16_t low; uint16_t high; };"}},
                {{"kind", "data"}, {"at", "C85C"}, {"name", "all"}, {"type", "all_t"}},
                {{"kind", "function"}, {"at", "C01000"}, {"comment", "Runs every tick."}},
                {{"kind", "comment"}, {"function", "C01000"}, {"at", "C01008"}, {"text", "kept for the report"}}});
    const std::string c = s.c("C01000");
    says(c, "all.first.low");
    says(c, "all.result =");
    says(c, "Runs every tick.");
    says(c, "kept for the report");
    const json types = s("types", {{"name", "pair_t"}});
    CHECK_EQ(types["types"][0]["bytes"], 4);
    CHECK_EQ(types["types"][0]["used_by"], json::array({"all_t"}));
    // both ends of the struct
    CHECK_EQ(s("xrefs", {{"at", "all"}})["count"], 2);
    says(s.refused({{{"kind", "type"}, {"at", "pair_t"}, {"definition", nullptr}}}), "pair_t");  // it is used

    // two stores to a volatile word are both there
    Fixture v;
    v.annotate({{{"kind", "data"}, {"at", "C866"}, {"name", "flag"}, {"type", "uint16_t"}, {"volatile", true}}});
    CHECK_EQ(v("xrefs", {{"at", "flag"}})["references"][0]["kind"], "write");
}

TEST(a_switch_that_is_told_where_it_goes) {
    Fixture s;
    says(s.c("C01040"), "return 2;");
    s.annotate({{{"kind", "switch"}, {"function", "C01040"}, {"at", "C0104E"}, {"targets", "C01050,C01052"}}});
    const std::string c = s.c("C01040");
    says(c, "switch");
    silent(c, "return 2;");
    CHECK(!s.refused({{{"kind", "switch"}, {"function", "C01040"}, {"at", "C0104E"}, {"targets", "here"}}}).empty());
}

TEST(what_is_left_to_do) {
    Fixture s;
    CHECK_EQ(s("worklist")["left"], 2);
    CHECK_EQ(s("worklist")["items"][0]["at"], "C01020");  // it is used more
    CHECK_EQ(s("worklist", {{"limit", 1}})["items"].size(), 1U);
    const json data = s("worklist", {{"what", "data"}});
    CHECK_EQ(data["left"], 3);  // C85C, C866 and the register
    s.annotate({kNameInput});
    CHECK_EQ(s("worklist", {{"what", "data"}})["left"], 2);
    json done = kNameHelper;
    done["status"] = "confirmed";
    done["evidence"] = "the manual";
    s.annotate({done});
    CHECK_EQ(s("worklist")["left"], 1);
}

TEST(search_looks_in_what_is_said_and_in_the_c) {
    Fixture s;
    json named = kNameInput;
    named["evidence"] = "Compared with the PEDAL trace";
    s.annotate({named});
    CHECK_EQ(s("search", {{"query", "pedal"}})["found"][0]["name"], "input");
    CHECK_EQ(s("search", {{"query", "INPUT"}, {"in_c", true}})["found"][0]["at"], "C01000");
    CHECK_EQ(s("search", {{"query", "no such thing"}, {"in_c", true}})["count"], 0);
}

TEST(what_is_misspelt_is_refused) {
    Fixture s;
    says(s.refusal("worklist", {{"waht", "data"}}), "waht");
    CHECK_EQ(s.refusal("worklist", {{"_timeout_ms", 1000}}), "");  // the client's own
    says(s.refusal("worklist", {{"what", "everything"}}), "functions, data, problems or never_ran");
    says(s.refusal("function", json::object()), "at");
    says(s.refusal("function", {{"at", 5.5}}), "at");
    says(s.refusal("function", {{"at", "C01020"}, {"disassembly", "yes"}}), "disassembly");
    says(s.refusal("annotate", {{"author", "tester"}, {"edits", "all"}}), "edits");
    says(s.refusal("annotate", {{"edits", json::array({kNameInput})}}), "author");
    CHECK(!s.refusal("undo", {{"change", 9}, {"author", "tester"}}).empty());
    CHECK(!s.refusal("import", {{"path", s.file("missing")}, {"author", "tester"}}).empty());
}

TEST(another_process_changes_the_file) {
    Fixture s;
    Session other(s.directory / "a.db");
    silent(s.c("C01000"), "scaled");
    other.annotate({kNameHelper});
    says(s.c("C01000"), "scaled(");
    s.annotate({kNameInput});  // on top of the other's
    says(other.c("C01000"), "scaled(input)");
    CHECK_EQ(other("status")["change"], 2);
}

TEST(out_as_text_and_in_again) {
    Fixture s;
    s.annotate({kNameHelper, kNameInput});
    s("export", {{"path", s.file("a.jsonl")}});
    Fixture t;
    t("import", {{"path", s.file("a.jsonl")}, {"author", "tester"}});
    CHECK_EQ(t.c("C01000"), s.c("C01000"));
    t("export", {{"path", t.file("b.jsonl")}});
    CHECK_EQ(slurp(t.file("b.jsonl")), slurp(s.file("a.jsonl")));
}

TEST(names_for_the_debugger) {
    Fixture s;
    s.annotate({kNameHelper, kNameInput});
    s("symbols", {{"path", s.file("symbols.json")}});
    const json symbols = json::parse(slurp(s.file("symbols.json")))["symbols"];
    CHECK_EQ(symbols.size(), 2U);
    CHECK_EQ(symbols[0]["name"], "input");
    CHECK_EQ(symbols[0]["size"], 2);
    CHECK_EQ(symbols[1]["name"], "scaled");
    CHECK_EQ(symbols[1]["address"], kHelper);
    CHECK_EQ(symbols[1]["size"], 8);
    CHECK_EQ(symbols[1]["kind"], "function");
}

TEST(the_c_for_the_debugger) {
    Fixture s;
    s.annotate({kNameHelper, kNameInput});
    s("symbols", {{"path", s.file("symbols.json")}});
    const json file = json::parse(slurp(s.file("symbols.json")));
    CHECK_EQ(file["firmware"], kFirmware.hash);
    CHECK_EQ(file["data"], (json{{0xC85C, "input", file["data"][0][2]}}));
    CHECK(file["types"].contains(file["data"][0][2].get<std::string>()));
    const auto task = std::ranges::find(file["functions"], json(kTask), [](const json& f) { return f["address"]; });
    CHECK(task != file["functions"].end());
    if (task == file["functions"].end()) {
        return;
    }
    CHECK_EQ((*task)["code"], (json{{kTask, kTask + 13}}));
    std::istringstream c((*task)["c"].get<std::string>());
    std::vector<std::string> lines;
    for (std::string line; std::getline(c, line);) {
        lines.push_back(line);
    }
    CHECK(!lines.at(0).empty());  // its lines count from the first that says something
    for (const json& statement : (*task)["statements"]) {
        const std::string& line = lines.at(statement[2].get<size_t>() - 1);
        says(line, statement[0] == kTask ? "scaled(input)" : "return;");
    }
}
