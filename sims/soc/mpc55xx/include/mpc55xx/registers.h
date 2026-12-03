// Register storage for MPC55xx modules: big-endian, as the e200's bus is (common/registers.h).
#pragma once

#include <bit>

#include "common/registers.h"

namespace sim::mpc55xx {

using RegisterFile = common::RegisterFile<std::endian::big>;
using StubModule = common::StubModule<std::endian::big>;

}  // namespace sim::mpc55xx
