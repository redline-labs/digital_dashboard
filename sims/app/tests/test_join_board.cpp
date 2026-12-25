// "serve pdm32" on the command line reaches the row "serve pdm32", wherever the options stand.
#include "app/join_board.h"

#include "mctest/test.h"

using sim::app::join_board;
using Args = std::vector<std::string>;

TEST(verb_and_board_become_one_word) {
    CHECK(join_board({"sim", "serve", "pdm32", "--stepped"}) == (Args{"sim", "serve pdm32", "--stepped"}));
    CHECK(join_board({"sim", "--mode", "client", "run", "blackbox", "DIR"}) ==
          (Args{"sim", "--mode", "client", "run blackbox", "DIR"}));
    CHECK(join_board({"sim", "help", "serve", "m150"}) == (Args{"sim", "help", "serve m150"}));
}

TEST(only_the_first_verb_is_joined) {
    CHECK(join_board({"sim", "run", "pdm32", "run", "x"}) == (Args{"sim", "run pdm32", "run", "x"}));
}

TEST(what_is_not_a_verb_and_a_board_is_left_alone) {
    for (const Args& args : {Args{}, Args{"sim"}, Args{"sim", "serve"}, Args{"sim", "serve", "--help"},
                             Args{"sim", "list", "pdm32"}, Args{"sim", "pdm32", "x"}}) {
        CHECK(join_board(args) == args);
    }
    // an unknown board is joined, for the "did you mean"
    CHECK(join_board({"sim", "serve", "pdm23"}) == (Args{"sim", "serve pdm23"}));
}

TEST(a_verb_with_no_board_is_noticed) {
    using sim::app::verb_without_board;
    CHECK(verb_without_board(join_board({"sim", "serve"})) == "serve");
    CHECK(verb_without_board(join_board({"sim", "run", "--help"})) == "run");
    CHECK(verb_without_board(join_board({"sim", "run", "pdm32", "run"})).empty());
    CHECK(verb_without_board(join_board({"sim", "list"})).empty());
    CHECK(verb_without_board({}).empty());
}
