// What `sim` can do with this board (sims/app).
#pragma once

#include <array>

#include "cli/program.h"

namespace sim::m150::cli {

void addServeOptions(cxxopts::Options& options);
int runServe(::cli::Context& context);

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 2> kVerbs{{
    {"serve m150", "Run the M150 on the bus, its CAN on zenoh, for agents and nodes", addServeOptions, runServe},
    {"run m150", "Run an image for a while and print its console and CAN frames", addRunOptions, runRun},
}};

}  // namespace sim::m150::cli
