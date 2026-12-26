// `sim serve BOARD` and `sim run BOARD`, the same for every board: made from its BoardSpec (board.h).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

#include "cli/program.h"
#include "host/board.h"

namespace sim::common {

void add_serve_options(const BoardSpec& spec, cxxopts::Options& options);
int run_serve(const BoardSpec& spec, ::cli::Context& context);

void add_run_options(const BoardSpec& spec, cxxopts::Options& options);
int run_run(const BoardSpec& spec, ::cli::Context& context);

// "serve blackbox", which a Verb only points to.
template <const BoardSpec& kSpec, size_t N>
constexpr auto verb_row(const char (&verb)[N]) {
    std::array<char, N + kSpec.name.size()> row{};
    std::ranges::copy(kSpec.name, std::copy_n(verb, N - 1, row.begin()));
    return row;
}
template <const BoardSpec& kSpec>
inline constexpr auto kServeRow = verb_row<kSpec>("serve ");
template <const BoardSpec& kSpec>
inline constexpr auto kRunRow = verb_row<kSpec>("run ");

template <const BoardSpec& kSpec>
inline constexpr std::array<::cli::Verb, 2> kBoardVerbs{{
    {std::string_view(kServeRow<kSpec>.data()), "Run the board on the bus, its CAN on zenoh, for agents and nodes",
     [](cxxopts::Options& options) { add_serve_options(kSpec, options); },
     [](::cli::Context& context) { return run_serve(kSpec, context); }},
    {std::string_view(kRunRow<kSpec>.data()), "Run the board for a while and print its CAN frames",
     [](cxxopts::Options& options) { add_run_options(kSpec, options); },
     [](::cli::Context& context) { return run_run(kSpec, context); }},
}};

}  // namespace sim::common
