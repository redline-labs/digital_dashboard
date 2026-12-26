// The MPC5554 around an e200 machine: internal flash and SRAM, the peripheral bridges with the modules the simulator
// models (INTC, FlexCAN A-C, eSCI A as a console) and stubs for the rest, and the boot ROM's work at reset.
//
// The boot assist module (BAM) is the part's boot ROM; it is not in the tree and does not run. bam_boot() does what it
// does for a boot from internal flash (MPC5554 RM, chapter 16): the five TLB entries it leaves (peripheral bridge B,
// internal flash, the external bus, SRAM, peripheral bridge A), the reset configuration half word at the start of
// flash checked for its boot identifier, and a jump to the reset vector the word after it holds. Booting from the
// external bus or serially is not modelled.
//
// Which MPC55xx the M150 carries is not confirmed; this is the MPC5554's memory map (mpc55xx/map.h).
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "common/can_bus.h"
#include "e200/machine.h"
#include "flexcan/flexcan.h"
#include "mpc55xx/esci.h"
#include "mpc55xx/intc.h"
#include "mpc55xx/map.h"
#include "mpc55xx/registers.h"

namespace sim::mpc55xx {

struct SocConfig {
    uint64_t system_hz = 125'000'000;
    uint64_t oscillator_hz = 8'000'000;
};

class Mpc5554 {
   public:
    // Maps the part onto `m` (whose core clock is the system clock).
    Mpc5554(e200::Machine& m, SocConfig config = {});

    e200::Machine& m;
    SocConfig cfg;

    uint8_t* flash = nullptr;
    uint8_t* sram = nullptr;
    std::shared_ptr<Intc> intc;
    std::array<std::shared_ptr<peripherals::FlexCan>, 3> can;  // A, B, C
    std::array<common::CanBus, 3> can_bus;                     // the bus each controller is on
    std::shared_ptr<Esci> esci_a;
    std::vector<std::shared_ptr<StubModule>> stubs;

    // Loads a flash image at 0 (a raw image, as the part's flash holds it). False if it does not fit.
    bool load_flash(const std::vector<uint8_t>& image);

    // Reset: the machine and its devices, then the boot ROM's work (bam_boot). False when flash holds no valid reset
    // configuration (the part would then try the other boot modes: the core is left at the reset vector).
    bool reset();
    bool bam_boot();

   private:
    common::MmioDevice& device(Module module) const;
};

}  // namespace sim::mpc55xx
