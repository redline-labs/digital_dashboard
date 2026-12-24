#include "xc2300d/soc.h"

#include "common/model_gap.h"
#include "xc2300d/registers.h"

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

constexpr bool nodes_are_unique() {
    for (size_t a = 0; a < kNodes.size(); a++) {
        for (size_t b = a + 1; b < kNodes.size(); b++) {
            if (kNodes[a].number == kNodes[b].number || kNodes[a].ic == kNodes[b].ic) {
                return false;
            }
        }
    }
    return true;
}
static_assert(nodes_are_unique());

// CAPCOM2's inputs on port 2: CC16 is at P2.3
constexpr unsigned kFirstCapturePin = 3, kFirstCaptureChannel = 16, kCapturePins = 8;

}  // namespace

Xc2300d::Xc2300d(const Config& config) : m(machine_config(config)) {
    for (const Node& node : kNodes) {
        m.claim_node(node.number, node.ic);
    }
    scu.create("soc.scu");
    ports.create("soc.ports");
    gpt.create("soc.gpt");
    capcom2.create("soc.capcom2");
    ccu60.create("soc.ccu60", "soc.ccu60", kCcu60Base, kNodeCcu60);
    ccu63.create("soc.ccu63", "soc.ccu63", kCcu63Base, kNodeCcu63);
    adc.create("soc.adc");
    usic[0].create("soc.u0c0", "soc.u0c0", kUsic0Base, kNodeUsic);
    usic[1].create("soc.u0c1", "soc.u0c1", kUsic0Base + 0x200, kNodeUsic + 3);
    usic[2].create("soc.u1c0", "soc.u1c0", kUsic1Base, kNodeUsic + 6);
    usic[3].create("soc.u1c1", "soc.u1c1", kUsic1Base + 0x200, kNodeUsic + 9);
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
