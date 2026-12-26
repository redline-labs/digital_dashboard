#include "atmega32c1/soc.h"

#include <stdexcept>

#include "atmega32c1/map.h"
#include "common/model_gap.h"

namespace sim::atmega32c1 {

namespace {
sim::model_gap::Once<0x200> register_gap;
sim::model_gap::Once<2> outside_gap;
sim::model_gap::Once<1> spm_gap;

avr::MachineConfig machine_config(const Config& config) {
    avr::MachineConfig out;
    out.sram_size = kSramSize;
    out.clock_hz = config.clock_hz;
    out.engine = config.engine;
    return out;
}
}  // namespace

avr::Device& Atmega32c1::device(Module module) const {
    switch (module) {
        case Module::System: return *system;
        case Module::Ports: return *ports;
        case Module::Timer0: return *timer0;
        case Module::Timer1: return *timer1;
        case Module::Can: return *can;
        case Module::Eeprom: return *eeprom;
    }
    throw std::logic_error("atmega32c1: no such module");
}

Atmega32c1::Atmega32c1(const Config& config) : m(machine_config(config)) {
    system.create("soc.system", config.fuses);
    ports.create("soc.ports");
    timer0.create("soc.timer0", kTimer0);
    timer1.create("soc.timer1", kTimer1);
    can.create("soc.can");
    eeprom.create("soc.eeprom");
    m.add(system.shared());
    m.add(ports.shared());
    m.add(timer0.shared());
    m.add(timer1.shared());
    m.add(can.shared());
    m.add(eeprom.shared());
    for (const auto& p : kPlacements) {
        m.map(p.base, p.registers, device(p.module));
    }
    for (const VectorOwner& v : kVectors) {
        m.map_vector(v.vector, device(v.module));
    }
    system->on_pull_ups = [this] { ports->refresh(); };

    m.on_unmodelled = [](uint16_t address, bool write, uint8_t value) {
        if (address >= 0x100) {
            sim::model_gap::warn(outside_gap, write ? 1 : 0, "atmega32c1: {} at 0x{:04X}, past the SRAM",
                                 write ? "write" : "read", address);
        } else if (!write) {
            sim::model_gap::warn(register_gap, address, "atmega32c1: register 0x{:02X} read, not modelled", address);
        } else if (value != 0) {
            sim::model_gap::warn(register_gap, 0x100u + address, "atmega32c1: register 0x{:02X} = 0x{:02X}, not modelled",
                                 address, value);
        }
    };
    m.on_spm = [] { sim::model_gap::warn(spm_gap, "atmega32c1: SPM: the flash is not written"); };
}

}  // namespace sim::atmega32c1
