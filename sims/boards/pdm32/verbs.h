// What `sim` can do with this board (sims/app): serve as every board, and a run of its own, which checks a
// scenario's expectations.
#pragma once

#include <array>

#include "host/board_verbs.h"
#include "pdm32/top/spec.h"

namespace sim::pdm32::cli {

void addRunOptions(cxxopts::Options& options);
int runRun(::cli::Context& context);

void addImagesOptions(cxxopts::Options& options);
int runImages(::cli::Context& context);

void addDisasmOptions(cxxopts::Options& options);
int runDisasm(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 4> kVerbs{{
    common::kBoardVerbs<kSpec>[0],
    {"run pdm32", "Run a scenario and report its expectations", addRunOptions, runRun},
    {"images pdm32", "Write a scenario's synthetic flash blocks", addImagesOptions, runImages},
    {"disasm pdm32", "Disassemble the firmware", addDisasmOptions, runDisasm},
}};

}  // namespace sim::pdm32::cli
