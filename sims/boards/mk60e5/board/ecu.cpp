#include "mk60e5/board/ecu.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace sim::mk60e5 {

namespace {

using sc560002::Port;

// The clock that the boot loader hands over.
constexpr uint32_t kHandedOverSyncr = 0x0410843A;
// Of the RAM's pattern at the first power-on. Later ones take the count of the supply's events, a small number.
constexpr uint32_t kFirstPowerOnSalt = 0xFFFFFFFF;

sc560002::SocConfig soc_config(const EcuConfig& config) {
    sc560002::SocConfig out{.machine = config.machine,
                            .port_levels = {0x16, 0x00, 0x12, 0x90},  // A, B, C, D
                            .edge_port_levels = 0x07};
    if (!config.boot_loader) {
        out.reset_vbr = Ecu::kApplication;
        out.syncr_after_reset = kHandedOverSyncr;
    }
    return out;
}

}  // namespace

bool has_boot_loader(const sc560002::SocImages& images) {
    constexpr size_t kVector = 4;
    const std::span<const uint8_t> reset_vector = std::span(images.flash).first(std::min(images.flash.size(), kVector));
    return std::ranges::any_of(reset_vector, [](uint8_t byte) { return byte != 0xFF; });
}

Ecu::Ecu(EcuConfig config) : soc(soc_config(config), std::move(config.images), &faults) {
    const auto site = [this](const char* path) { return common::FaultSite{.list = &faults, .prefix = path}; };
    regulator.create("board.regulator", site("board.regulator")).connect_clock(soc.clock());
    monitor.create("board.monitor", site("board.monitor")).connect_clock(soc.clock());
    asic.create("board.asic", site("board.asic")).connect_clock(soc.clock());
    latch.create("board.latch", site("board.latch"));
    valves.create("board.valves", site("board.valves")).connect_clock(soc.clock());
    eeprom.create("board.eeprom").connect_clock(soc.clock());
    eeprom->set_cells(config.eeprom);
    set_asic_power_up_registers(*asic);
    machine().add(valves.shared());
    machine().add(regulator.shared());

    // A boot loader finds the controllers as the chip's reset leaves them, an application as the loader does.
    for (const auto& controller : soc.can) {
        controller->set_enabled_out_of_reset(config.boot_loader);
    }

    connect_spi();
    connect_can_transceivers();
    connect_valves();
    connect_supply();
    connect_resets();

    regulator->init();
    soc.reset_block->fill_undefined_ram(kFirstPowerOnSalt);
    soc.reset();
}

void Ecu::power_cycle() {
    // First what is due: a car whose step came in the middle of the cut would switch the supply on again.
    const uint64_t now = machine().now();
    for (const auto& device : machine().devices()) {
        device->sync(now);
    }
    const double volts = regulator->kl30();
    const bool ignition = regulator->kl15();
    regulator->set_inputs(0, false, now);
    regulator->set_inputs(volts, ignition, now);
}

void Ecu::connect_spi() {
    // The program raises the error output between the two frames of a challenge, and the monitor has to see it.
    soc.qspi->attach(spi_select::kSafetyMonitor, monitor.shared(), sc560002::Qspi::SelectRelease::WhenDoneIsRead);
    soc.qspi->attach(spi_select::kAsic, asic.shared());
    soc.qspi->attach(spi_select::kValveLatch, latch.shared());
    soc.qspi->attach(spi_select::kEeprom, eeprom.shared());
    soc.error_line().listen([chip = monitor.get()](bool level, uint64_t) { chip->err_line(level); });
    asic->connect_monitor(monitor.get());
}

// One register of the ASIC switches both.
void Ecu::connect_can_transceivers() {
    asic->can_transceivers().listen([pt = soc.can[0].get(), f = soc.can[1].get()](bool on, uint64_t now) {
        pt->controller().set_transceiver(on, now);
        f->controller().set_transceiver(on, now);
    });
    asic->can_transceivers().publish(0);
}

void Ecu::connect_valves() {
    valves->connect_monitor(monitor.get());
    valves->connect_latch(latch->pattern);
    latch->feedback = [loads = valves.get()] { return loads->output_feedback(); };
    asic->connect_valves(valves.get());
    soc.ports->on_pins = [loads = valves.get()](Port port, uint8_t before, uint8_t after) {
        if (port == Port::D && ((before ^ after) & port_pin::kRelayClock) != 0) {
            loads->relay_port_clock((after & port_pin::kRelayClock) != 0, (after & port_pin::kRelayData) != 0);
        }
    };
}

// The chips see a change of the supply in the order of the listeners here: the microcontroller's reset block, in
// connect_resets(), is the last.
void Ecu::connect_supply() {
    regulator->ignition().listen([chip = asic.get(), pins = soc.ports.get()](bool on, uint64_t) {
        chip->on_ignition(on);
        pins->set_input(Port::A, port_pin::kIgnition, on);
        pins->set_input(Port::C, port_pin::kIgnition, on);
    });
    regulator->rail().listen([chip = asic.get()](double volts, uint64_t) { chip->on_battery(volts); });
    valves->connect_rail(regulator->rail());

    regulator->power_good().listen([chip = eeprom.get()](bool good, uint64_t now) { chip->on_power(good, now); });
    regulator->power_good().listen([this](bool good, uint64_t now) {
        if (good) {
            asic->power_on(now);
            return;
        }
        asic->power_reset();
        monitor->power_reset();
        latch->pattern.set(0, 0);  // the valves integrate with the old pattern first
        latch->power_reset();
    });

    eeprom->on_cycle = [supply = regulator.get()](uint64_t start, uint64_t end, std::optional<uint32_t> address) {
        supply->write_cycle_started(start, end, address);
    };
    asic->on_write = [supply = regulator.get()](uint32_t index, uint16_t value) { supply->asic_write(index, value); };
}

void Ecu::connect_resets() {
    soc.reset_block->connect_power_good(regulator->power_good(),
                                        [supply = regulator.get()] { return uint32_t(supply->event_count()); });
    soc.reset_block->connect_external_reset([chip = monitor.get()] { return chip->reset_due(); },
                                            [chip = monitor.get()] { chip->on_reset_pulse(); });
    soc.reset_block->reset_out().listen([chip = monitor.get()](bool asserted, uint64_t) {
        if (asserted) {
            chip->on_mcu_reset();
        }
    });
    soc.reset_block->on_event = [supply = regulator.get()](sc560002::ResetEvent event, uint8_t cause) {
        supply->note(event, cause);
    };
}

std::array<Ecu::WheelSpeedInput, 4> Ecu::wheel_speed_inputs() const {
    return {{{soc.mios_f8.get(), 0}, {soc.mios_d8.get(), 0}, {soc.mios_d8.get(), 1}, {soc.mios_f8.get(), 1}}};
}

}  // namespace sim::mk60e5
