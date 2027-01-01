#include "gz60/soc.h"

#include <span>
#include <stdexcept>

#include "gz60/map.h"

namespace sim::gz60 {

namespace {

using common::IrqLine;
namespace irq = hc08::irq;

constexpr auto kInterrupts = std::to_array<common::IrqRoute<Gz60>>({
    {irq::kTim1Overflow, 1, [](Gz60& s, size_t) -> IrqLine& { return s.tim1->overflow_irq; }},
    {irq::kTim1Ch0, 2, [](Gz60& s, size_t k) -> IrqLine& { return s.tim1->channel_irq[k]; }},
    {irq::kTim2Overflow, 1, [](Gz60& s, size_t) -> IrqLine& { return s.tim2->overflow_irq; }},
    {irq::kTim2Ch0, 2, [](Gz60& s, size_t k) -> IrqLine& { return s.tim2->channel_irq[k]; }},
    {irq::kTim2Ch2, 4, [](Gz60& s, size_t k) -> IrqLine& { return s.tim2->channel_irq[2 + k]; }},
    {irq::kTimebase, 1, [](Gz60& s, size_t) -> IrqLine& { return s.timebase->irq; }},
    {irq::kAdc, 1, [](Gz60& s, size_t) -> IrqLine& { return s.adc->irq; }},
    {irq::kMscanWakeup, 1, [](Gz60& s, size_t) -> IrqLine& { return s.mscan->wakeup_irq; }},
    {irq::kMscanError, 1, [](Gz60& s, size_t) -> IrqLine& { return s.mscan->error_irq; }},
    {irq::kMscanReceive, 1, [](Gz60& s, size_t) -> IrqLine& { return s.mscan->receive_irq; }},
    {irq::kMscanTransmit, 1, [](Gz60& s, size_t) -> IrqLine& { return s.mscan->transmit_irq; }},
});
static_assert(common::sources_are_sound(kInterrupts, irq::kIrq, irq::kCount), "an interrupt source is wired twice");

}  // namespace

hc08::Periph& Gz60::device(Module module) const {
    switch (module) {
        case Module::Sim: return *sim;
        case Module::Cgm: return *cgm;
        case Module::Ports: return *ports;
        case Module::Cop: return *cop;
        case Module::Tim1: return *tim1;
        case Module::Tim2: return *tim2;
        case Module::Timebase: return *timebase;
        case Module::Adc: return *adc;
        case Module::Flash: return *flash;
        case Module::Mscan: return *mscan;
        case Module::Spi: return *spi;
        case Module::Sci: return *sci;
        case Module::Esci: return *esci;
        case Module::Kbi: return *kbi;
        case Module::IrqControl: return *irq_control;
        case Module::Io2: return *io2;
    }
    throw std::logic_error("gz60: no such module");
}

Gz60::Gz60(hc08::MachineConfig config) : m(config) {
    // memory
    for (const Memory& area : kMemory) {
        const auto base = uint16_t(area.base);
        switch (area.kind) {
            case hc08::Region::Ram: m.mem.add_ram(base, area.size); break;
            case hc08::Region::Flash: m.mem.add_flash(base, area.size); break;
            case hc08::Region::Rom: m.mem.add_rom(base, area.size); break;
            case hc08::Region::Device:
            case hc08::Region::Hidden:
            case hc08::Region::Unmapped: break;
        }
    }

    // modules, in snapshot / event order
    sim.create("soc.sim");
    m.add(sim.shared());
    cgm.create("soc.cgm");
    m.add(cgm.shared());
    ports.create("soc.ports");
    m.add(ports.shared());
    cop.create("soc.cop");
    m.add(cop.shared());
    tim1.create("soc.tim1", "tim1", 2);
    m.add(tim1.shared());
    tim2.create("soc.tim2", "tim2", 6);
    m.add(tim2.shared());
    timebase.create("soc.timebase");
    m.add(timebase.shared());
    adc.create("soc.adc");
    m.add(adc.shared());
    flash.create("soc.flash");
    m.add(flash.shared());
    mscan.create("soc.mscan");
    m.add(mscan.shared());
    spi.create("soc.spi", "spi", uint16_t(3), std::vector<uint8_t>{0x00, 0x08, 0x00});
    m.add(spi.shared());
    sci.create("soc.sci", "sci", uint16_t(7), std::vector<uint8_t>{0x00, 0x00, 0x00, 0xC0});
    m.add(sci.shared());
    esci.create("soc.esci", "esci", uint16_t(3));
    m.add(esci.shared());
    kbi.create("soc.kbi", "kbi", uint16_t(2));
    m.add(kbi.shared());
    irq_control.create("soc.irq", "irq", uint16_t(1));
    m.add(irq_control.shared());
    io2.create("soc.io2", "io2", uint16_t(0x16));
    m.add(io2.shared());
    // last: its reset goes by what the others' have left
    monitor.create("soc.monitor", m, *ports, *cop, *cgm);
    m.add(monitor.shared());

    for (const auto windows : {std::span<const common::Window<Module>>(kWindows), std::span<const common::Window<Module>>(kWindowsInFlash)}) {
        for (const common::Window<Module>& w : windows) {
            m.map(uint16_t(w.base), w.size, device(w.module), uint16_t(w.offset));
        }
    }

    m.flash_write = [this](uint16_t addr, uint8_t value) { flash->array_write(addr, value); };
    sim->cop = cop.get();

    common::connect<Gz60>(kInterrupts, *this, m);
}

}  // namespace sim::gz60
