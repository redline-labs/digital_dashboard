// What `sim` can do with this board (sims/app): serve and run, as every board.
#pragma once

#include "grayhill3k/top/spec.h"
#include "host/board_verbs.h"

namespace sim::grayhill3k::cli {

inline constexpr const auto& kVerbs = common::kBoardVerbs<kSpec>;

}  // namespace sim::grayhill3k::cli
