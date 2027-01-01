// Every board `sim` can run, and what it can do with each: one row per verb and board, "serve pdm32".
//
// A row is a cli::Verb whose name is both words, so libs/cli does the help, the typos and the exit codes as for any
// other tool; join_board() makes one word of the two on the command line. A board adds its kSpec and its kVerbs (its verbs.h) here.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

#include "bd992/verbs.h"
#include "blackbox/verbs.h"
#include "cli/program.h"
#include "grayhill3k/verbs.h"
#include "m150/verbs.h"
#include "mk60e5/verbs.h"
#include "pdm32/verbs.h"
#include "racegrade_tc8/verbs.h"

namespace sim::app {

inline constexpr std::array<const common::BoardSpec*, 7> kBoards{&pdm32::kSpec, &m150::kSpec, &grayhill3k::kSpec,
                                                                &bd992::kSpec, &blackbox::kSpec, &racegrade_tc8::kSpec,
                                                                &mk60e5::kSpec};

template <size_t... N>
constexpr auto concat(const std::array<cli::Verb, N>&... tables) {
    std::array<cli::Verb, (N + ...)> all{};
    size_t at = 0;
    ((std::ranges::copy(tables, all.begin() + std::ptrdiff_t(at)), at += N), ...);
    return all;
}

inline constexpr auto kBoardVerbs = concat(pdm32::cli::kVerbs, m150::cli::kVerbs, grayhill3k::cli::kVerbs,
                                           bd992::cli::kVerbs, blackbox::cli::kVerbs, racegrade_tc8::cli::kVerbs,
                                           mk60e5::cli::kVerbs);

// "serve pdm32" -> "serve", "pdm32"
constexpr std::string_view verb_of(std::string_view row) {
    return row.substr(0, row.find(' '));
}
constexpr std::string_view board_of(std::string_view row) {
    const size_t space = row.find(' ');
    return space == std::string_view::npos ? std::string_view{} : row.substr(space + 1);
}

constexpr bool has_row(std::string_view verb, std::string_view board) {
    return std::ranges::any_of(kBoardVerbs, [&](const cli::Verb& row) {
        return verb_of(row.name) == verb && board_of(row.name) == board;
    });
}
constexpr bool is_board_verb(std::string_view word) {
    return std::ranges::any_of(kBoardVerbs, [&](const cli::Verb& row) { return verb_of(row.name) == word; });
}

// Every row names a board in the table, once, and every board can be served and run.
static_assert(std::ranges::all_of(kBoardVerbs, [](const cli::Verb& row) {
    return std::ranges::count(kBoards, board_of(row.name), &common::BoardSpec::name) == 1 &&
           std::ranges::count(kBoardVerbs, row.name, &cli::Verb::name) == 1;
}));
static_assert(std::ranges::all_of(
    kBoards, [](const common::BoardSpec* b) { return has_row("serve", b->name) && has_row("run", b->name); }));

}  // namespace sim::app
