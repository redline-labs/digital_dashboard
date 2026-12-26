// What `sim` can do with this board (sims/app): serve and run, as every board.
#pragma once

#include "host/board_verbs.h"
#include "m150/top/spec.h"

namespace sim::m150::cli {

inline constexpr const auto& kVerbs = common::kBoardVerbs<kSpec>;

}  // namespace sim::m150::cli
