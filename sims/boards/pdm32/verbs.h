// What `sim` can do with this board (sims/app).
#pragma once

#include <array>

#include "cli/program.h"

namespace sim::pdm32::cli {

void addServeOptions(cxxopts::Options& options);
int runServe(::cli::Context& context);

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

void addImagesOptions(cxxopts::Options& options);
int runImages(::cli::Context& context);

void addDisasmOptions(cxxopts::Options& options);
int runDisasm(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 4> kVerbs{{
    {"serve pdm32", "Run the PDM on the bus, its CAN on zenoh, for agents and nodes", addServeOptions, runServe},
    {"run pdm32", "Run a scenario and report its expectations", addRunOptions, runRun},
    {"images pdm32", "Write a scenario's synthetic flash blocks", addImagesOptions, runImages},
    {"disasm pdm32", "Disassemble the firmware", addDisasmOptions, runDisasm},
}};

}  // namespace sim::pdm32::cli
