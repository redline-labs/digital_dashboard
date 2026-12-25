#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <sqlite3.h>
#include <unistd.h>

#include "annotations/sha256.h"
#include "annotations/store.h"
#include "mctest/test.h"

using namespace sim::annotations;

namespace {

const Firmware kFirmware{"box", std::string(64, 'a')};

// A file of its own for a test, gone after it.
struct Scratch {
    std::filesystem::path directory;
    Scratch() {
        std::string pattern = (std::filesystem::temp_directory_path() / "annotations-XXXXXX").string();
        directory = mkdtemp(pattern.data());
    }
    ~Scratch() {
        std::filesystem::remove_all(directory);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    std::filesystem::path file() const {
        return directory / "a.db";
    }
};

Edit name(const std::string& key, std::optional<std::string> value, Status status = Status::Inferred,
          const std::string& evidence = "") {
    return {Kind::Function, key, "name", std::move(value), status, evidence, false};
}
std::string value_of(const Store& s, const std::string& key, const std::string& field = "name") {
    for (const Annotation& a : s.all()) {
        if (a.key == key && a.field == field) {
            return a.value;
        }
    }
    return "-";
}
// What an operation says when it refuses, or "" if it does not.
template <class F>
std::string refusal(F&& f) {
    try {
        f();
    } catch (const Error& e) {
        return e.what();
    }
    return "";
}
int64_t apply(Store& s, std::initializer_list<Edit> edits, const Store::Check& check = {}) {
    return s.apply({edits.begin(), edits.size()}, "tester", "because", check);
}

}  // namespace

TEST(what_was_said_is_there_after_opening_the_file_again) {
    const Scratch scratch;
    {
        Store s(scratch.file(), kFirmware);
        CHECK_EQ(apply(s, {name("C00200", "start"), {Kind::Data, "00FD08", "volatile", "true", Status::Inferred, "", false}}), 1);
    }
    const Store s(scratch.file(), kFirmware);
    CHECK_EQ(s.all().size(), size_t{2});
    CHECK_EQ(value_of(s, "C00200"), std::string("start"));
    CHECK_EQ(s.version(), 1);
    const auto history = s.history(10);
    CHECK_EQ(history.size(), size_t{1});
    CHECK_EQ(history[0].author, std::string("tester"));
    CHECK_EQ(history[0].steps.size(), size_t{2});
}

TEST(a_change_is_applied_whole_or_not_at_all) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    apply(s, {name("C00200", "start", Status::Confirmed, "seen")});
    const auto before = s.all();
    CHECK(!refusal([&] { apply(s, {name("C00300", "other"), name("C00200", "begin")}); }).empty());  // confirmed
    CHECK(!refusal([&] { apply(s, {name("C00300", "other"), name("C00400", "not a name")}); }).empty());
    CHECK(!refusal([&] { apply(s, {name("C00300", "other"), name("C00400", "start")}); }).empty());  // taken
    CHECK_EQ(refusal([&] { apply(s, {name("C00300", "other")}, [](const auto&) { return "no"; }); }), std::string("no"));
    CHECK(s.all() == before);
    CHECK_EQ(s.version(), 1);
    CHECK_EQ(s.history(10).size(), size_t{1});
}

TEST(the_check_sees_what_would_be_there) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    size_t seen = 0;
    apply(s, {name("C00200", "a"), name("C00300", "b")}, [&](const auto& all) {
        seen = all.size();
        return "";
    });
    CHECK_EQ(seen, size_t{2});
}

TEST(a_confirmed_value_is_replaced_only_by_an_edit_that_means_to) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    CHECK(refusal([&] { apply(s, {name("C00200", "start", Status::Confirmed)}); }).contains("evidence"));
    apply(s, {name("C00200", "start", Status::Confirmed, "the trace")});
    CHECK(refusal([&] { apply(s, {name("C00200", "begin")}); }).contains("the trace"));
    CHECK(refusal([&] { apply(s, {name("C00200", "start")}); }).contains("confirmed"));  // nor made less certain
    CHECK(refusal([&] { apply(s, {name("C00200", std::nullopt)}); }).contains("confirmed"));
    Edit on_purpose = name("C00200", "begin");
    on_purpose.replace_confirmed = true;
    CHECK(apply(s, {on_purpose}) != 0);
    CHECK_EQ(value_of(s, "C00200"), std::string("begin"));
}

TEST(two_things_can_swap_names) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    apply(s, {name("C00200", "a"), name("C00300", "b")});
    apply(s, {name("C00200", "b"), name("C00300", "a")});
    CHECK_EQ(value_of(s, "C00200"), std::string("b"));
}

TEST(undo_puts_back_value_status_and_evidence_and_can_be_undone) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    apply(s, {name("C00200", "start", Status::Confirmed, "the trace")});
    const auto same = [](std::vector<Annotation> a, std::vector<Annotation> b) {
        const auto forget = [](std::vector<Annotation>& all) {
            for (Annotation& x : all) {
                x.change = 0;  // the only thing that may differ
            }
        };
        forget(a);
        forget(b);
        return a == b;
    };
    const auto first = s.all();
    Edit e = name("C00200", std::nullopt);
    e.replace_confirmed = true;
    const int64_t change = apply(s, {e, name("C00300", "new")});
    const auto second = s.all();
    const int64_t undone = s.undo(change, "tester");
    CHECK(same(s.all(), first));
    CHECK_EQ(s.history(1)[0].undoes.value_or(0), change);
    s.undo(undone, "tester");
    CHECK(same(s.all(), second));
}

TEST(one_can_go_back_change_by_change) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    const int64_t first = apply(s, {name("C00200", "a")});
    const int64_t second = apply(s, {name("C00200", "a", Status::Inferred, "a guess")});
    const int64_t third = apply(s, {name("C00200", "c")});
    CHECK(!refusal([&] { s.undo(first, "tester"); }).empty());  // not past them
    s.undo(third, "tester");
    s.undo(second, "tester");
    CHECK_EQ(s.all().at(0).value, std::string("a"));
    CHECK_EQ(s.all().at(0).evidence, std::string());
    s.undo(first, "tester");
    CHECK(s.all().empty());
}

TEST(an_undo_does_not_take_away_later_work) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    const int64_t change = apply(s, {name("C00200", "a"), name("C00300", "b")});
    apply(s, {name("C00300", "better")});
    CHECK(refusal([&] { s.undo(change, "tester"); }).contains("C00300"));
    CHECK_EQ(value_of(s, "C00200"), std::string("a"));
    // removed since is changed since, too
    const int64_t third = apply(s, {name("C00400", "c")});
    apply(s, {name("C00400", std::nullopt)});
    CHECK(!refusal([&] { s.undo(third, "tester"); }).empty());
    CHECK(!refusal([&] { s.undo(99, "tester"); }).empty());
}

TEST(saying_the_same_again_is_not_a_change) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    apply(s, {name("C00200", "a", Status::Confirmed, "x")});
    CHECK_EQ(apply(s, {name("C00200", "a", Status::Confirmed, "x"), name("C00300", std::nullopt)}), 0);
    CHECK_EQ(s.version(), 1);
    CHECK(apply(s, {name("C00200", "a", Status::Confirmed, "better evidence")}) != 0);
}

TEST(malformed_edits_are_refused) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    CHECK(!refusal([&] { apply(s, {{Kind::Function, "C00200", "volatile", "true", Status::Inferred, "", false}}); }).empty());
    CHECK(!refusal([&] { apply(s, {name("", "a")}); }).empty());
    CHECK(!refusal([&] { apply(s, {name("C00200", "a"), name("C00200", "b")}); }).empty());
    CHECK(!refusal([&] { apply(s, {name("C00200", "")}); }).empty());
    CHECK(!refusal([&] { apply(s, {{Kind::Switch, "C00200/C00210", "targets", "C00220;C00230", Status::Inferred, "", false}}); }).empty());
    const Edit e = name("C00200", "a");
    CHECK(!refusal([&] { s.apply({&e, 1}, "", ""); }).empty());  // by nobody
    CHECK_EQ(s.version(), 0);
}

TEST(history_can_be_of_one_thing) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    apply(s, {name("C00200", "a")});
    apply(s, {name("C00300", "b")});
    apply(s, {name("C00200", "c")});
    const auto h = s.history(10, Kind::Function, "C00200");
    CHECK_EQ(h.size(), size_t{2});
    CHECK_EQ(h[0].steps[0].before.value_or(""), std::string("a"));
    CHECK_EQ(s.history(1).size(), size_t{1});
}

TEST(text_goes_out_and_comes_back) {
    const Scratch scratch;
    Store s(scratch.file(), kFirmware);
    apply(s, {name("C00200", "start", Status::Confirmed, "a \"quoted\"\nline"),
              {Kind::Function, "C00200", "comment", "\xC2\xB5s, 0.1 \xC2\xB0", Status::Inferred, "", false},
              {Kind::Type, "t", "definition", "struct t { int8_t a; };", Status::Inferred, "", false}});
    const std::string text = to_text(kFirmware, s.all());
    CHECK_EQ(std::ranges::count(text, '\n'), 3);
    Store other(scratch.directory / "b.db", kFirmware);
    const auto edits = from_text(text, kFirmware);
    other.apply(edits, "tester", "");
    CHECK_EQ(to_text(kFirmware, other.all()), text);
    CHECK_EQ(other.apply(edits, "tester", ""), 0);
}

TEST(malformed_text_is_refused_by_line) {
    const std::string head = to_text(kFirmware, {});
    CHECK(from_text(head, kFirmware).empty());
    CHECK(!refusal([&] { from_text("", kFirmware); }).empty());
    CHECK(refusal([&] { from_text(head, {"box", std::string(64, 'b')}); }).contains("another firmware"));
    for (const char* const line : {"{", "[]", "7", R"({"kind":"function"})", R"({"kind":"verb","key":"C0"})",
                                   R"({"kind":"function","key":"C0","name":"x"})", R"({"kind":"function","key":"C0","name":{"value":1}})",
                                   R"({"kind":"function","key":"C0","name":{"value":"x","status":"maybe"}})"}) {
        CHECK(refusal([&] { from_text(head + line + "\n", kFirmware); }).contains("line 2"));
    }
}

TEST(files_that_are_not_ours_are_refused_and_left_alone) {
    const Scratch scratch;
    const auto write = [&](const char* text) { std::ofstream(scratch.file()) << text; };
    write("a letter, and longer than the header of a database would be, so that SQLite looks at it. ................");
    CHECK(!refusal([&] { Store(scratch.file(), kFirmware); }).empty());
    CHECK_EQ(std::filesystem::file_size(scratch.file()), uintmax_t{105});
    std::filesystem::remove(scratch.file());

    sqlite3* db = nullptr;
    sqlite3_open(scratch.file().string().c_str(), &db);
    sqlite3_exec(db, "CREATE TABLE theirs(a)", nullptr, nullptr, nullptr);
    CHECK(refusal([&] { Store(scratch.file(), kFirmware); }).contains("not an annotations file"));
    sqlite3_close(db);
    std::filesystem::remove(scratch.file());

    { const Store s(scratch.file(), kFirmware); }
    CHECK(refusal([&] { Store(scratch.file(), {"box", std::string(64, 'b')}); }).contains("another firmware"));
    sqlite3_open(scratch.file().string().c_str(), &db);
    sqlite3_exec(db, "UPDATE meta SET value = '2' WHERE name = 'version'", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    CHECK(refusal([&] { Store(scratch.file(), kFirmware); }).contains("version 2"));
}

TEST(two_processes_can_have_it_open) {
    const Scratch scratch;
    Store a(scratch.file(), kFirmware);
    Store b(scratch.file(), kFirmware);
    apply(a, {name("C00200", "a")});
    CHECK_EQ(b.version(), 1);
    apply(b, {name("C00300", "b")});
    CHECK_EQ(a.all().size(), size_t{2});
}
