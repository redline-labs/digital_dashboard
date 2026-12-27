// What `sim` can do with this board (sims/app): serve and run as every board, and the study of its firmware.
#pragma once

#include <array>

#include "host/board_verbs.h"
#include "m150/top/spec.h"

namespace sim::m150::cli {

void addStudyOptions(cxxopts::Options& options);
int runStudy(::cli::Context& context);

inline constexpr std::array<::cli::Verb, 3> kVerbs{{
    common::kBoardVerbs<kSpec>[0],
    common::kBoardVerbs<kSpec>[1],
    {"study m150", "The firmware as C, and what is known about it: names, types, comments", addStudyOptions, runStudy},
}};

}  // namespace sim::m150::cli
