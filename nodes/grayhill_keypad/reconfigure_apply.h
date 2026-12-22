// SPDX-License-Identifier: GPL-3.0-or-later
//
// Carrying out a plan over a canopen::Bus. Apart from main() so that a test can
// run it against a bus of its own: the EDS-built stub, or the simulator running
// a keypad's own firmware (sims/boards/grayhill3k).
#ifndef GRAYHILL_RECONFIGURE_APPLY_H
#define GRAYHILL_RECONFIGURE_APPLY_H

#include "reconfigure_plan.h"

#include "canopen/bus.h"

#include <cstdint>
#include <functional>

namespace grayhill
{

// So a script can tell the failures apart.
namespace exit_code
{
inline constexpr int kOk = 0;
inline constexpr int kUsageError = 1;
inline constexpr int kKeypadNotFound = 2;
inline constexpr int kDeviceRefused = 3;
inline constexpr int kVerificationMismatch = 4;
} // namespace exit_code

struct ApplyOptions
{
    // The operator's assertion that the keypad is alone on the bus: LSS
    // broadcasts.
    bool singleNodeBus { false };
    // How often to ask for the keypad before saying it is not there. The
    // question is a read, so asking again is safe; no write is ever retried.
    int findAttempts { 1 };
    // Moves our end of the bus to the keypad's new bit rate. Empty when the
    // transport cannot, and the operator is told to.
    std::function<void(uint32_t kbps)> setBitrateKbps;
};

// Returns one of exit_code.
int apply_plan(const Plan& plan, canopen::Bus& bus, const ApplyOptions& options);

} // namespace grayhill

#endif // GRAYHILL_RECONFIGURE_APPLY_H
