#include "mc9s12p/soc.h"

#include <stdexcept>
#include <vector>

namespace sim::mc9s12p {

namespace {

using common::IrqLine;

constexpr auto kInterrupts = std::to_array<common::IrqRoute<Mc9s12p>>({
    {source_at(0xF0), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.cpmu->rti_irq; }},
    {source_at(0xEE), 8, [](Mc9s12p& s, size_t k) -> IrqLine& { return s.tim->channel_irq[k]; }},
    {source_at(0xDE), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.tim->overflow_irq; }},
    {source_at(0xD2), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.atd->sequence_irq; }},
    {source_at(0xCE), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.ports->port_j_irq; }},
    {source_at(0xC6), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.cpmu->lock_irq; }},
    {source_at(0xB8), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.flash->command_irq; }},
    {source_at(0xB6), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.can->wakeup_irq; }},
    {source_at(0xB4), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.can->error_irq; }},
    {source_at(0xB2), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.can->receive_irq; }},
    {source_at(0xB0), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.can->transmit_irq; }},
    {source_at(0x8E), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.ports->port_p_irq; }},
    {source_at(0x84), 1, [](Mc9s12p& s, size_t) -> IrqLine& { return s.atd->compare_irq; }},
});
static_assert(common::sources_are_sound(kInterrupts, source_at(0xF2), hcs12::kIrqSources), "an interrupt source is wired twice");

}  // namespace

hcs12::Periph& Mc9s12p::device(Module module) const {
    switch (module) {
        case Module::Ports: return *ports;
        case Module::Mmc: return *mmc;
        case Module::Cpmu: return *cpmu;
        case Module::Tim: return *tim;
        case Module::Atd: return *atd;
        case Module::Flash: return *flash;
        case Module::Can: return *can;
        case Module::Dbg: return *dbg;
        case Module::Pwm: return *pwm;
        case Module::Sci: return *sci;
        case Module::Spi: return *spi;
        case Module::Reserved: return *reserved;
    }
    throw std::logic_error("mc9s12p: no such module");
}

Mc9s12p::Mc9s12p(hcs12::MachineConfig config) : m([&] {
    config.tick_hz = kTickHz;
    return config;
}()) {
    for (const Memory& area : kMemory) {
        const auto base = uint16_t(area.base);
        switch (area.kind) {
            case hcs12::Region::Ram: m.mem.add_ram(base, area.size); break;
            case hcs12::Region::Flash: m.mem.add_flash(base, area.size); break;
            case hcs12::Region::Device:
            case hcs12::Region::Unmapped: break;
        }
    }

    // in snapshot, event and reset order: the flash's options are the others' reset values
    flash.create("soc.flash");
    m.add(flash.shared());
    mmc.create("soc.mmc", *flash);
    m.add(mmc.shared());
    cpmu.create("soc.cpmu", *flash);
    m.add(cpmu.shared());
    ports.create("soc.ports");
    m.add(ports.shared());
    tim.create("soc.tim");
    m.add(tim.shared());
    atd.create("soc.atd");
    m.add(atd.shared());
    can.create("soc.can");
    m.add(can.shared());
    const auto stub = [this](common::Part<Stub>& part, const char* name, Module module, std::vector<std::pair<size_t, uint8_t>> set) {
        uint32_t base = 0;
        std::vector<uint8_t> values;
        for (const auto& w : kWindows) {
            if (w.module == module) {
                base = w.base;
                values.resize(w.size);
            }
        }
        for (const auto& [offset, value] : set) {
            values[offset] = value;
        }
        part.create(std::string("soc.") + name, name, uint16_t(base), std::move(values));
        m.add(part.shared());
    };
    stub(dbg, "dbg", Module::Dbg, {});
    stub(pwm, "pwm", Module::Pwm, {});
    stub(sci, "sci", Module::Sci, {{1, 0x04}, {4, 0xC0}});  // SCIBDL; SCISR1: nothing to send
    stub(spi, "spi", Module::Spi, {{0, 0x04}, {3, 0x20}});  // SPICR1; SPISR: likewise
    reserved.create("soc.reserved", "reserved", uint16_t{0}, std::vector<uint8_t>{});
    m.add(reserved.shared());

    for (const common::Window<Module>& w : kWindows) {
        m.mem.add_device(uint16_t(w.base), w.size, device(w.module), uint16_t(w.offset));
    }

    flash->changed = [this](uint32_t global, uint32_t size) { mmc->refresh(global, size); };
    m.read_page = [this] { return mmc->page(); };
    m.write_page = [this](uint8_t page) { mmc->set_page(page); };
    m.read_vector_base = [this] { return mmc->vector_base(); };

    common::connect<Mc9s12p>(kInterrupts, *this, m);
}

}  // namespace sim::mc9s12p
