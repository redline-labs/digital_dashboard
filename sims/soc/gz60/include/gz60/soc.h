// The MC68HC908GZ60 as a whole: the machine with the GZ60's memory map, every module at its address and the
// interrupt wiring. The map is gz60/map.h.
#pragma once

#include <memory>

#include "hc08/machine.h"
#include "gz60/adc.h"
#include "gz60/cgm.h"
#include "gz60/cop.h"
#include "gz60/flash.h"
#include "gz60/map.h"
#include "gz60/monitor.h"
#include "gz60/mscan.h"
#include "gz60/ports.h"
#include "gz60/sim_module.h"
#include "gz60/stub.h"
#include "gz60/tim.h"
#include "gz60/timebase.h"
#include "common/part.h"

namespace sim::gz60 {

class Gz60 {
   public:
    explicit Gz60(hc08::MachineConfig config = {});
    Gz60(const Gz60&) = delete;
    Gz60& operator=(const Gz60&) = delete;

    hc08::Machine m;

    common::Part<SimModule> sim;
    common::Part<Cgm> cgm;
    common::Part<Ports> ports;
    common::Part<Cop> cop;
    common::Part<Tim> tim1;
    common::Part<Tim> tim2;
    common::Part<Timebase> timebase;
    common::Part<Adc> adc;
    common::Part<FlashController> flash;
    common::Part<Mscan> mscan;
    common::Part<StubDevice> spi;
    common::Part<StubDevice> sci;
    common::Part<StubDevice> esci;
    common::Part<StubDevice> kbi;
    common::Part<StubDevice> irq_control;
    common::Part<StubDevice> io2;
    common::Part<Monitor> monitor;

   private:
    hc08::Periph& device(Module module) const;
};

}  // namespace sim::gz60
