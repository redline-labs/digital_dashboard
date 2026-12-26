#include "xc2300d/soc.h"

#include <stdexcept>

#include "common/model_gap.h"
#include "xc2300d/map.h"

namespace sim::xc2300d {

namespace {

model_gap::Once<0x20000> register_gap;  // by word of segments 0 and 20h, reads then writes
model_gap::Once<0x200> outside_gap;     // by segment
model_gap::Once<1> flash_gap;

c166::MachineConfig machine_config(const Config& config) {
    c166::MachineConfig out;
    out.clock_hz = config.clock_hz;
    out.engine = config.engine;
    return out;
}

// CAPCOM2's inputs on port 2: CC16 is at P2.3
constexpr unsigned kFirstCapturePin = 3, kFirstCaptureChannel = 16, kCapturePins = 8;

}  // namespace

c166::Device& Xc2300d::device(Module module) const {
    switch (module) {
        case Module::Scu: return *scu;
        case Module::Ports: return *ports;
        case Module::Gpt: return *gpt;
        case Module::Capcom2: return *capcom2;
        case Module::Ccu60: return *ccu60;
        case Module::Ccu63: return *ccu63;
        case Module::Adc: return *adc;
        case Module::Usic0Ch0: return *usic[0];
        case Module::Usic0Ch1: return *usic[1];
        case Module::Usic1Ch0: return *usic[2];
        case Module::Usic1Ch1: return *usic[3];
        case Module::Can: return *can;
    }
    throw std::logic_error("xc2300d: no such module");
}

Xc2300d::Xc2300d(const Config& config) : m(machine_config(config)) {
    scu.create("soc.scu");
    ports.create("soc.ports");
    gpt.create("soc.gpt");
    capcom2.create("soc.capcom2");
    ccu60.create("soc.ccu60", "soc.ccu60", base_of(Module::Ccu60), first_node_of(Module::Ccu60));
    ccu63.create("soc.ccu63", "soc.ccu63", base_of(Module::Ccu63), first_node_of(Module::Ccu63));
    adc.create("soc.adc");
    usic[0].create("soc.u0c0", "soc.u0c0", base_of(Module::Usic0Ch0), first_node_of(Module::Usic0Ch0));
    usic[1].create("soc.u0c1", "soc.u0c1", base_of(Module::Usic0Ch1), first_node_of(Module::Usic0Ch1));
    usic[2].create("soc.u1c0", "soc.u1c0", base_of(Module::Usic1Ch0), first_node_of(Module::Usic1Ch0));
    usic[3].create("soc.u1c1", "soc.u1c1", base_of(Module::Usic1Ch1), first_node_of(Module::Usic1Ch1));
    can.create("soc.can");
    m.add(scu.shared());
    m.add(ports.shared());
    m.add(gpt.shared());
    m.add(capcom2.shared());
    m.add(ccu60.shared());
    m.add(ccu63.shared());
    m.add(adc.shared());
    for (const auto& channel : usic) {
        m.add(channel.shared());
    }
    m.add(can.shared());
    for (const auto& p : kPlacements) {
        m.map(p.base, p.registers, device(p.module));
    }
    for (const Node& node : kNodes) {
        m.map_node(node.number, node.ic);
    }

    ports->on_pins = [this](Port port, uint16_t before, uint16_t after) {
        if (port != Port::P2) {
            return;
        }
        for (unsigned k = 0; k < kCapturePins; k++) {
            const unsigned pin = 1u << (kFirstCapturePin + k);
            if (((before ^ after) & pin) != 0) {
                capcom2->edge(kFirstCaptureChannel + k, (after & pin) != 0);
            }
        }
    };
    m.on_unmodelled = [](uint32_t address, bool write, uint16_t value) {
        if (c166::in_io(address)) {
            const size_t word = c166::io_offset(address) / 2;
            if (!write) {
                model_gap::warn(register_gap, word, "xc2300d: {:06X} read, not modelled", address);
            } else if (value != 0) {
                model_gap::warn(register_gap, 0x10000 + word, "xc2300d: {:06X} = {:04X}, not modelled", address, value);
            }
        } else {
            model_gap::warn(outside_gap, (address >> 16) + (write ? 0x100 : 0), "xc2300d: {} at {:06X}, nothing modelled there",
                            write ? "write" : "read", address);
        }
    };
    m.on_flash_write = [](uint32_t address, uint16_t value) {
        model_gap::warn(flash_gap, "xc2300d: flash command {:04X} at {:06X}: the flash is not programmed", value, address);
    };
}

}  // namespace sim::xc2300d
