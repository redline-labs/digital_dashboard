// `sim study BOARD`: the same methods for an agent (--mcp) and, one at a time, for the command line. A board says what
// its program is and which firmware.
#pragma once

#include <span>
#include <string>
#include <vector>

#include "annotations/store.h"
#include "cli/program.h"
#include "decompile/decompiler.h"
#include "study/study.h"

namespace sim::study {

struct Subject {
    std::string app;  // as an agent knows it: "blackbox_study"
    annotations::Firmware firmware;
    decompile::Program& program;
    Entries entries;
};

// A board adds its own options, for where its firmware is, to these.
void add_options(cxxopts::Options& options, const std::string& app);
int run(::cli::Context& context, const Subject& subject);

}  // namespace sim::study
