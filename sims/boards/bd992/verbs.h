// What `sim` can do with this board (sims/app).
#pragma once

#include <array>

#include "cli/program.h"

namespace sim::bd992::cli {

void addServeOptions(cxxopts::Options& options);
int runServe(::cli::Context& context);

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 2> kVerbs{{
    {"serve bd992", "Run the BD992 on the bus, its CAN on zenoh, for agents and nodes", addServeOptions, runServe},
    {"run bd992", "Boot a .timg for a while and print what its serial ports send", addRunOptions, runRun},
}};

}  // namespace sim::bd992::cli
