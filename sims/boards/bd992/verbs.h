// What `sim` can do with this board (sims/app): serve as every board, and a run of its own, which prints the serial
// ports rather than CAN and can trace, compare and measure.
#pragma once

#include <array>

#include "bd992/top/spec.h"
#include "host/board_verbs.h"

namespace sim::bd992::cli {

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 2> kVerbs{{
    common::kBoardVerbs<kSpec>[0],
    {"run bd992", "Boot a .timg for a while and print what its serial ports send", addRunOptions, runRun},
}};

}  // namespace sim::bd992::cli
