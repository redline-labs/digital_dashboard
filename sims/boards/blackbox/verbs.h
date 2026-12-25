// What `sim` can do with this board (sims/app).
#pragma once

#include <array>

#include "cli/program.h"

namespace blackbox::cli {

void addServeOptions(cxxopts::Options& options);
int runServe(::cli::Context& context);

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

void addDecompileOptions(cxxopts::Options& options);
int runDecompile(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 3> kVerbs{{
    {"serve blackbox", "Run the box on the bus, its CAN on zenoh, for agents and nodes", addServeOptions, runServe},
    {"run blackbox", "Run the box for a while and print its CAN frames", addRunOptions, runRun},
    {"decompile blackbox", "C from the firmware's functions", addDecompileOptions, runDecompile},
}};

}  // namespace blackbox::cli
