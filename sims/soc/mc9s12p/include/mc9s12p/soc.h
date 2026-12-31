// The MC9S12P32 as a whole: the machine with its memory map, every module at its address and the interrupt wiring. The
// map is mc9s12p/map.h.
#pragma once

#include <memory>

#include "common/part.h"
#include "hcs12/machine.h"
#include "mc9s12p/atd.h"
#include "mc9s12p/cpmu.h"
#include "mc9s12p/flash.h"
#include "mc9s12p/map.h"
#include "mc9s12p/mmc.h"
#include "mc9s12p/mscan.h"
#include "mc9s12p/ports.h"
#include "mc9s12p/stub.h"
#include "mc9s12p/tim.h"

namespace sim::mc9s12p {

class Mc9s12p {
   public:
    explicit Mc9s12p(hcs12::MachineConfig config = {});
    Mc9s12p(const Mc9s12p&) = delete;
    Mc9s12p& operator=(const Mc9s12p&) = delete;

    hcs12::Machine m;

    common::Part<FlashController> flash;
    common::Part<Mmc> mmc;
    common::Part<Cpmu> cpmu;
    common::Part<Ports> ports;
    common::Part<Tim> tim;
    common::Part<Atd> atd;
    common::Part<Mscan> can;
    common::Part<Stub> dbg;
    common::Part<Stub> pwm;
    common::Part<Stub> sci;
    common::Part<Stub> spi;
    common::Part<Stub> reserved;

    void power_on() {
        m.reset(hcs12::ResetCause::PowerOn);
    }

   private:
    hcs12::Periph& device(Module module) const;
};

}  // namespace sim::mc9s12p
