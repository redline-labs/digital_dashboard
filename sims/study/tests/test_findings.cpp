// What a study keeps for the next time: what is written is what is read, and anything else is nothing.
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "../src/findings.h"
#include "common/files.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::study;

namespace {

struct Scratch {
    std::filesystem::path directory;
    Scratch() {
        std::string pattern = (std::filesystem::temp_directory_path() / "findings-XXXXXX").string();
        directory = mkdtemp(pattern.data());
    }
    ~Scratch() {
        std::filesystem::remove_all(directory);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// Something in every member
Findings some() {
    Analysis a;
    a.state = Analysis::State::Settled;
    a.calls = {1, 2};
    a.tails = {2};
    a.leads_to = {1, 3};
    a.jumps = {4};
    a.references = {{decompile::Reference::Kind::Write, 5, 6}, {decompile::Reference::Kind::Call, 7, 8}};
    a.constants = {9};
    a.code = {{10, 11}};
    a.warnings = {"a", ""};
    a.not_found = {"b"};
    a.parameters = {"c"};
    a.kept = {"d"};
    a.error = std::string("e\0f", 3);
    a.given = {12};
    a.whole = true;
    a.told = decompile::Callee{.address = 13, .parameters = {{"g"}}, .kept = {"h"}};
    Analysis b;
    b.told = decompile::Callee{};
    return {.annotations = {{.kind = annotations::Kind::Data, .key = "i", .field = "j", .value = "k",
                             .status = annotations::Status::Confirmed, .evidence = "l", .change = -14}},
            .functions = {15, 0xFFFFFFFF},
            .called = {16},
            .analyses = {{17, a}, {18, b}, {19, {}}}};
}

}  // namespace

TEST(what_is_written_is_read) {
    const Scratch s;
    const auto file = s.directory / "a.found";
    CHECK(!read_findings(file, "me"));
    write_findings(file, "me", some());
    CHECK(read_findings(file, "me") == some());
    CHECK(!read_findings(file, "you"));
    write_findings(file, "me", {});  // in its place
    CHECK(read_findings(file, "me") == Findings{});
    CHECK_EQ(std::distance(std::filesystem::directory_iterator(s.directory), {}), 1);  // nothing is left lying about
    write_findings(s.directory / "none" / "a.found", "me", some());                     // it cannot, and only says so
    CHECK(!read_findings(s.directory, "me"));
}

TEST(what_is_damaged_is_not) {
    const Scratch s;
    const auto file = s.directory / "a.found";
    write_findings(file, "me", some());
    const std::string good = common::read_text_file(file);
    size_t taken = 0;
    const auto look = [&](const std::string& text) {
        std::ofstream(file, std::ios::binary) << text;
        taken += read_findings(file, "me") ? 1U : 0U;
    };
    for (size_t k = 0; k < good.size(); k++) {
        look(good.substr(0, k));
        std::string changed = good;
        changed[k] = char(changed[k] ^ 0x10);
        look(changed);
    }
    look(good + '\0');
    CHECK_EQ(taken, size_t{0});
    look(good);
    CHECK_EQ(taken, size_t{1});
}
