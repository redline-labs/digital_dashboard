// A study that has seen every edit says what one says that starts with them all there: of ARM programs put together at
// random, with edits that are random too, of the kinds that change what a function's callers or its data's users say.
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "annotations/store.h"
#include "armv7/language.h"
#include "armv7/program.h"
#include "mctest/test.h"
#include "study/analysis.h"
#include "study/study.h"

using namespace sim;
using study::json;

namespace {

constexpr uint32_t kBase = 0x1'0000;
constexpr uint32_t kSpacing = 0x80;
constexpr uint32_t kFunctions = 14;
constexpr uint32_t kData = 0x2'0000;     // in what the language takes for pointers,
constexpr uint32_t kNumbers = 0x9'0000;  // and not, unless something is declared there
constexpr std::array<decompile::Range, 1> kRegisters{{{0xE000'0000, 0xE000'0FFF}}};
constexpr std::array<decompile::ChipRegister, 1> kNamed{{{"CONTROL", 0xE000'0010, 4}}};
constexpr decompile::Language kLanguage =
    armv7::aapcs_language("test", {kRegisters, kNamed, {kBase, kData + 0xFFFF}});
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

class Dice {
   public:
    explicit Dice(uint32_t seed) : random_(seed) {}
    uint32_t below(uint32_t n) { return uint32_t(random_() % n); }
    bool one_in(uint32_t n) { return below(n) == 0; }
    template <class List>
    const auto& of(const List& list) { return list[below(uint32_t(std::size(list)))]; }

   private:
    std::mt19937 random_;
};

constexpr std::array<uint32_t, 10> kPlaces{kData,        kData + 4,    kData + 8,       kData + 12,      kData + 0x100,
                                           kNumbers,     kNumbers + 4, kNumbers + 0x20, 0xE000'0010, 0xE000'0014};

uint32_t function_at(uint32_t k) { return kBase + k * kSpacing; }

std::vector<uint8_t> random_program(Dice& dice) {
    std::vector<uint8_t> bytes(kFunctions * kSpacing);
    for (uint32_t f = 0; f < kFunctions; f++) {
        uint32_t at = function_at(f);
        const auto put = [&](uint32_t word) {
            for (uint32_t k = 0; k < 4; k++) {
                bytes[at - kBase + k] = uint8_t(word >> 8 * k);
            }
            at += 4;
        };
        const auto branch = [&](uint32_t opcode, uint32_t to) { put(opcode | ((to - at - 8) >> 2 & 0xFFFFFF)); };
        const auto set = [&](uint32_t r, uint32_t value) {  // MOVW, MOVT
            put(0xE3000000 | r << 12 | (value & 0xF000) << 4 | (value & 0xFFF));
            put(0xE3400000 | r << 12 | (value >> 28) << 16 | (value >> 16 & 0xFFF));
        };
        const bool leaf = dice.one_in(4);
        if (!leaf) {
            put(0xE92D4070);  // push {r4, r5, r6, lr}
        }
        const uint32_t steps = 2 + dice.below(6);
        for (uint32_t k = 0; k < steps; k++) {
            const uint32_t r = dice.below(4);
            const uint32_t other = dice.below(6);
            switch (dice.below(leaf ? 4 : 9)) {
                case 0: put(0xE0800000 | r << 16 | r << 12 | other); break;  // add r, r, other
                case 1:                                                       // ldr/str r, [other's place]
                    set(3, dice.of(kPlaces));
                    put((dice.one_in(2) ? 0xE5930000 : 0xE5830000) | dice.below(3) << 12 | 4 * dice.below(3));
                    break;
                case 2: put(0xE5900000 | r << 16 | r << 12 | 4 * dice.below(3)); break;  // ldr r, [r, #]
                case 3: set(r, dice.one_in(2) ? dice.of(kPlaces) : function_at(dice.below(kFunctions))); break;
                case 4: put(0xE1A04000 | r); break;  // mov r4, r
                // bl, or bleq: those that always call each other in a circle never come back, and leave little
                default: branch(dice.one_in(6) ? 0xEB000000 : 0x0B000000, function_at(dice.below(kFunctions))); break;
            }
        }
        if (leaf) {
            if (dice.one_in(2)) {
                branch(0xEA000000, function_at(dice.below(kFunctions)));  // b
            } else {
                put(0xE12FFF1E);  // bx lr
            }
        } else if (dice.one_in(3)) {
            put(0xE8BD4070);  // pop {r4, r5, r6, lr}
            branch(0xEA000000, function_at(dice.below(kFunctions)));
        } else {
            put(0xE8BD8070);  // pop {r4, r5, r6, pc}
        }
    }
    return bytes;
}

struct Session {
    armv7::Program program;
    annotations::Store store;
    study::Study study;
    Session(const std::vector<uint8_t>& bytes, const std::filesystem::path& file, const study::Keeping& keeping = {})
        : program(kLanguage, kBase, bytes), store(file, kFirmware),
          study(program,
                {.roots = {function_at(0), function_at(1)}, .pointed_to = {function_at(2), function_at(3)}}, store,
                keeping) {}

    // Everything that comes of the analyses
    std::string all(const Scratch& s) {
        const std::string path = (s.directory / "symbols").string();
        study.symbols({{"path", path}});
        std::ifstream in(path);
        std::string out{std::istreambuf_iterator<char>(in), {}};
        for (const char* const what : {"functions", "data", "problems"}) {
            out += "\n" + study.worklist({{"what", what}, {"limit", 1000}}).dump();
        }
        out += "\n" + study.status().dump();
        for (const uint32_t at : kPlaces) {
            out += "\n" + study.xrefs({{"at", std::format("{:X}", at)}}).dump();
        }
        return out;
    }
};

constexpr std::array kPrototypes{"void f(void)", "int32_t f(int32_t a)", "uint32_t f(rec_t *p, uint32_t n)",
                                 "void f(uint8_t a, uint8_t b, uint8_t c)", "other_t *f(void)"};
constexpr std::array kTypes{"uint32_t", "uint8_t", "rec_t", "rec_t *", "other_t", "uint16_t[6]", "int32_t *"};
constexpr std::array kRecords{
    "struct rec_t { uint32_t a; uint32_t b; };", "struct rec_t { uint16_t a; uint8_t b[10]; };",
    "struct rec_t { other_t *next; int32_t n; };"};
constexpr std::array kOthers{"struct other_t { uint32_t x; };", "struct other_t { int8_t x[4]; uint32_t y; };"};

json random_edit(Dice& dice, Session& s) {
    const std::string function = std::format("{:X}", function_at(dice.below(kFunctions)));
    const auto or_none = [&](const char* text) { return dice.one_in(3) ? json() : json(text); };
    switch (dice.below(9)) {
        case 0:
            return {{"kind", "function"}, {"at", function}, {"name", dice.one_in(4) ? json() : json("n" + function)}};
        case 1:
        case 2: return {{"kind", "function"}, {"at", function}, {"prototype", or_none(dice.of(kPrototypes))}};
        case 3:  // which may be in the middle of something
            return {{"kind", "data"}, {"at", std::format("{:X}", dice.of(kPlaces) + (dice.one_in(5) ? 2 : 0))},
                    {"type", or_none(dice.of(kTypes))}};
        case 4: {
            const std::string at = std::format("{:X}", dice.of(kPlaces));
            return {{"kind", "data"}, {"at", at}, {"name", dice.one_in(3) ? json() : json("d" + at)},
                    {"volatile", dice.one_in(3)}};
        }
        case 5: return {{"kind", "type"}, {"at", "rec_t"}, {"definition", dice.of(kRecords)}};
        case 6: return {{"kind", "type"}, {"at", "other_t"}, {"definition", dice.of(kOthers)}};
        case 7:  // a stretch of code that nothing calls
            return {{"kind", "function"}, {"at", std::format("{:X}", function_at(dice.below(kFunctions)) + 4)},
                    {"comment", or_none("here")}};
        default: {
            const json locals = s.study.function({{"at", function}})["locals"];
            for (const json& l : locals) {
                if (l.contains("place") && dice.one_in(2)) {
                    return {{"kind", "local"}, {"function", function}, {"at", l["place"]},
                            {dice.one_in(2) ? "name" : "type", dice.one_in(2) ? json("v") : json("int32_t")}};
                }
            }
            return {{"kind", "comment"}, {"function", function}, {"at", function}, {"text", "text"}};
        }
    }
}

using Annotations = std::vector<annotations::Annotation>;
annotations::Annotation says(annotations::Kind kind, const char* key, const char* field, const char* value) {
    return {.kind = kind, .key = key, .field = field, .value = value, .status = {}, .evidence = {}, .change = 0};
}

}  // namespace

TEST(what_a_change_of_the_annotations_can_matter_to) {
    using annotations::Kind;
    using study::Changes;
    const Annotations before{
        says(Kind::Function, "100", "name", "f"),        says(Kind::Function, "100", "prototype", "void f(in_t *p)"),
        says(Kind::Function, "200", "prototype", "int g(int in)"),
        says(Kind::Data, "300", "type", "out_t[2]"),     says(Kind::Data, "400", "name", "count"),
        says(Kind::Data, "500", "comment", "?"),
        says(Kind::Type, "in_t", "definition", "struct in_t { int a; };"),
        says(Kind::Type, "out_t", "definition", "struct out_t { in_t *p; };"),
        says(Kind::Local, "600/register:0:4", "type", "out_t *"), says(Kind::Local, "700/register:0:4", "name", "k"),
        says(Kind::Comment, "100/104", "text", "why"),   says(Kind::Switch, "800/804", "targets", "808,80C")};
    const auto after = [&](const std::function<void(Annotations&)>& edit) {
        Annotations all = before;
        edit(all);
        return study::changes_between(before, all);
    };
    CHECK(study::changes_between(before, before).empty());
    const Changes of_words =
        after([](Annotations& a) { a[0].value = "g", a[4].value = "n", a[5].value = "!", a[10].value = "so"; });
    CHECK(of_words.empty());
    CHECK(after([](Annotations& a) { a[1].value = "void f(void)"; }) == Changes{.prototypes = {0x100}});
    CHECK(after([](Annotations& a) { a.erase(a.begin() + 1); }) == Changes{.prototypes = {0x100}});
    CHECK((after([](Annotations& a) { a.erase(a.begin() + 2); }) ==
           Changes{.prototypes = {0x200}, .entries = {0x200}}));
    CHECK(after([](Annotations& a) { a[3].value = "out_t[3]"; }) == Changes{.data = {0x300}});
    CHECK(after([](Annotations& a) { a.erase(a.begin() + 4); }) == Changes{.data = {0x400}});
    CHECK(after([](Annotations& a) { a[5].field = "name"; }) == Changes{.data = {0x500}});
    CHECK(after([](Annotations& a) { a.push_back(says(Kind::Data, "300", "volatile", "true")); }) ==
          Changes{.volatiles = true});
    Annotations moving = before;
    moving.push_back(says(Kind::Data, "300", "volatile", "true"));
    Annotations moved = moving;
    moved[3].value = "int";
    CHECK((study::changes_between(moving, moved) == Changes{.data = {0x300}, .volatiles = true}));
    CHECK(after([](Annotations& a) { a[9].value = "n"; }) == Changes{.functions = {0x700}});
    CHECK(after([](Annotations& a) { a.erase(a.begin() + 9); }) == Changes{.functions = {0x700}});
    CHECK(after([](Annotations& a) { a[11].value = "808"; }) == Changes{.functions = {0x800}});
    CHECK((after([](Annotations& a) { a.push_back(says(Kind::Function, "900", "comment", "x")); }) ==
           Changes{.entries = {0x900}}));
    // one type, and all that is of it, and of what is made of it, but for a parameter that is only called like it
    CHECK((after([](Annotations& a) { a[6].value = "struct in_t { int b; };"; }) ==
           Changes{.functions = {0x600}, .prototypes = {0x100}, .data = {0x300}}));
    CHECK((after([](Annotations& a) { a[7].value = "struct out_t { int b; };"; }) ==
           Changes{.functions = {0x600}, .data = {0x300}}));
}

TEST(a_study_is_as_good_as_a_new_one_after_any_edits) {
    size_t applied = 0;
    const auto run = [&applied](uint32_t seed) {
        const Scratch s;
        Dice dice(seed);
        const std::vector<uint8_t> bytes = random_program(dice);
        const study::Keeping always{.build = "this", .long_enough = {}};
        auto first = std::make_unique<Session>(bytes, s.directory / "a.db", always);
        first->all(s);
        for (uint32_t step = 0; step < 25; step++) {
            if (dice.one_in(4)) {  // it starts again from what it kept, after others may have changed something
                first = std::make_unique<Session>(bytes, s.directory / "a.db");
            } else if (dice.one_in(3)) {
                first = std::make_unique<Session>(bytes, s.directory / "a.db", always);
            }
            Session& old = *first;
            for (uint32_t edits = 1 + dice.below(2); edits != 0; edits--) {
                try {
                    if (const int64_t version = old.store.version(); version != 0 && dice.one_in(6)) {
                        old.study.undo({{"change", version - dice.below(uint32_t(std::min<int64_t>(version, 3)))},
                                        {"author", "tester"}});
                    } else {
                        const json edit = random_edit(dice, old);
                        old.study.annotate({{"author", "tester"}, {"edits", json::array({edit})}});
                    }
                    applied++;
                } catch (const std::runtime_error&) {  // some do not go together
                }
            }
            Session fresh(bytes, s.directory / "a.db");
            const std::string is = old.all(s);
            const std::string would_be = fresh.all(s);
            if (is != would_be) {
                const auto at = size_t(std::ranges::mismatch(is, would_be).in1 - is.begin());
                const size_t from = at - std::min<size_t>(at, 200);
                mctest::check(false, std::format("program {} step {}:\n{}\nand not\n{}", seed, step,
                                                 is.substr(from, 400), would_be.substr(from, 400)));
                break;
            }
        }
    };
    const uint32_t programs = 4;
    for (uint32_t seed = 1; seed <= programs; seed++) {
        run(seed);
    }
    for (const uint32_t seed : {207U, 296U, 418U, 731U}) {  // were wrong once
        run(seed);
    }
    CHECK(applied > 100);
}

TEST(only_what_an_edit_touches_is_looked_at_again) {
    const Scratch s;
    Dice dice(1);
    const std::vector<uint8_t> bytes = random_program(dice);
    const study::Keeping always{.build = "this", .long_enough = {}};
    const auto file = s.directory / "a.db";
    Session first(bytes, file, always);
    const size_t found = first.study.status()["functions"]["found"];
    const auto after = [&](const json& edit) {
        const size_t before = first.study.looked_at();
        first.study.annotate({{"author", "tester"}, {"edits", json::array({edit})}});
        first.study.status();
        return first.study.looked_at() - before;
    };
    CHECK(first.study.looked_at() >= found && first.study.looked_at() <= 3 * found);
    for (uint32_t k = 0; k < 4; k++) {  // 10180h is called, and pointed to
        const std::string at = std::format("{:X}", function_at(k));
        CHECK_EQ(after({{"kind", "function"}, {"at", at}, {"name", "f" + at}}), 0U);
    }
    CHECK_EQ(after({{"kind", "function"}, {"at", "10000"}, {"comment", "It starts here."}}), 0U);
    CHECK_EQ(after({{"kind", "comment"}, {"function", "10000"}, {"at", "10000"}, {"text", "?"}}), 0U);
    CHECK_EQ(after({{"kind", "data"}, {"at", "2F000"}, {"type", "uint32_t"}}), 0U);  // that nothing uses
    CHECK_EQ(after({{"kind", "type"}, {"at", "rec_t"}, {"definition", kRecords[0]}}), 0U);
    const size_t few = after({{"kind", "data"}, {"at", "20000"}, {"type", "rec_t"}});
    CHECK(few > 0 && few < found);
    CHECK(after({{"kind", "data"}, {"at", "20000"}, {"volatile", true}}) >= found);

    // another that starts again, before and after a change
    const std::string all = first.all(s);
    Session second(bytes, file, always);
    CHECK_EQ(second.all(s), all);
    CHECK_EQ(second.study.looked_at(), 0U);
    size_t stop = 0;
    for (uint32_t k = 0; k < kFunctions; k++) {  // shown one at a time, with what is known of those it calls
        const json which{{"at", std::format("{:X}", function_at(k))}};
        const std::string c = first.study.function(which).value("c", "");
        CHECK_EQ(second.study.function(which).value("c", ""), c);
        stop += c.contains("does not return") ? 1U : 0U;
    }
    CHECK(stop > 0);
    const json untyped{{"kind", "data"}, {"at", "20000"}, {"type", nullptr}};
    first.study.annotate({{"author", "tester"}, {"edits", json::array({untyped})}});
    Session third(bytes, file, always);
    CHECK_EQ(third.all(s), first.all(s));
    CHECK(third.study.looked_at() > 0);
    // of another build, and of nothing that can be read
    Session other(bytes, file, {.build = "other", .long_enough = {}});
    CHECK_EQ(other.all(s), first.all(s));
    CHECK(other.study.looked_at() >= found);
    std::ofstream(s.directory / "a.found") << "simulator study 1\n";
    Session damaged(bytes, file, always);
    CHECK_EQ(damaged.all(s), first.all(s));
    CHECK(damaged.study.looked_at() >= found);
}
