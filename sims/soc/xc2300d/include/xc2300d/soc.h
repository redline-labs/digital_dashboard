// An XC2331D-20F: the C166S V2 core with 160 KB of flash and the on-die peripherals at their addresses. A board wires its
// pins, its serial channels and its CAN buses to the world.
//
//   00'C800-DFFF  DSRAM (6 KB)            00'E000-EFFF  XSFRs: ADC, CCU6, ports, PEC pointers
//   00'F000-F1FF  ESFRs                   00'F600-FDFF  DPRAM (2 KB)            00'FE00-FFFF  SFRs
//   20'0000-3FFF  MultiCAN                20'4000-4FFF  USIC                   E0'0000-0FFF  PSRAM (4 KB)
//   C0'0000-C2'0FFF, C4'0000-7FFF         flash
//
// Modelled: ports, GPT1, CAPCOM2 capture, CCU60 and CCU63, the ADC's channel scan, USIC as ASC and SSC, MultiCAN, the
// interrupt and PEC controller (c166/machine.h), and the SCU as far as firmware waits on it. The rest is a model gap, logged at
// the first use of each register. Flash cannot be programmed: a command sequence is a gap too.
#pragma once

#include <array>

#include "c166/machine.h"
#include "common/part.h"
#include "xc2300d/adc.h"
#include "xc2300d/capcom2.h"
#include "xc2300d/ccu6.h"
#include "xc2300d/gpt.h"
#include "xc2300d/map.h"
#include "xc2300d/multican.h"
#include "xc2300d/ports.h"
#include "xc2300d/scu.h"
#include "xc2300d/usic.h"

namespace sim::xc2300d {

struct Config {
    uint64_t clock_hz = 64'000'000;  // fSYS once the PLL is up; the machine runs at it from the reset on
    c166::Engine engine = c166::kDefaultEngine;
};

class Xc2300d {
   public:
    explicit Xc2300d(const Config& config);
    Xc2300d(const Xc2300d&) = delete;
    Xc2300d& operator=(const Xc2300d&) = delete;

    c166::Machine m;

    common::Part<Scu> scu;
    common::Part<Ports> ports;
    common::Part<Gpt> gpt;
    common::Part<Capcom2> capcom2;
    common::Part<Ccu6> ccu60;
    common::Part<Ccu6> ccu63;
    common::Part<Adc> adc;
    // USIC0 channels 0 and 1, USIC1 channels 0 and 1
    std::array<common::Part<UsicChannel>, 4> usic;
    common::Part<MultiCan> can;

   private:
    c166::Device& device(Module module) const;
};

}  // namespace sim::xc2300d
