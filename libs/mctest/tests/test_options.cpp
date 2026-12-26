#include "mctest/options.h"

#include <optional>
#include <string>
#include <vector>

#include "mctest/test.h"

namespace {

mctest::Option given{"given", "set on this program's own command line"};
mctest::Option empty{"empty", "set to nothing there"};
mctest::Option alpha{"alpha", "for the parser's tests"};
mctest::Option beta{"beta", "likewise"};

std::optional<std::vector<std::string>> parse(std::vector<const char*> args) {
    alpha.set("");
    beta.set("");
    args.insert(args.begin(), "program");
    return mctest::parse_options(int(args.size()), args.data());
}

}  // namespace

TEST(options_the_command_line_reaches_a_test) {
    CHECK_EQ(given.value(), std::string("a path/with spaces"));
    CHECK(empty.value().empty());
}

TEST(options_both_forms_and_the_rest_in_order) {
    const auto others = parse({"one", "--alpha", "a b", "--beta=x=y", "two"});
    CHECK(others == std::vector<std::string>({"one", "two"}));
    CHECK_EQ(alpha.value(), std::string("a b"));
    CHECK_EQ(beta.value(), std::string("x=y"));
}

TEST(options_an_empty_value_is_a_value) {
    CHECK(parse({"--alpha=", "--beta", "b"}).has_value());
    CHECK(alpha.value().empty());
    CHECK_EQ(beta.value(), std::string("b"));
}

TEST(options_what_is_malformed_is_refused) {
    CHECK(!parse({"--gamma=1"}));          // not one of this program's
    CHECK(!parse({"--alph", "1"}));        // nor a part of one
    CHECK(!parse({"--"}));
    CHECK(!parse({"--=1"}));
    CHECK(!parse({"--alpha"}));            // no value
    CHECK(!parse({"--alpha", "--beta=1"}));  // an option is not one's value
}
