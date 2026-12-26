// What `sim` can do with this board (sims/app).
#pragma once

#include <array>

#include "cli/program.h"

namespace sim::grayhill3k::cli {

void addServeOptions(cxxopts::Options& options);
int runServe(::cli::Context& context);

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 2> kVerbs{{
    {"serve grayhill3k", "Run the keypad on the bus, its CAN on zenoh, for agents and nodes", addServeOptions, runServe},
    {"run grayhill3k", "Run the keypad for a while and print its CAN frames", addRunOptions, runRun},
}};

}  // namespace sim::grayhill3k::cli
