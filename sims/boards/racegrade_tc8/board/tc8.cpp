#include "racegrade_tc8/board/tc8.h"

#include <algorithm>

#include "common/snapshot_io.h"

namespace sim::racegrade_tc8 {

double Inputs::pin_volts(size_t channel) const {
    if (channel < kThermocouples) {
        if (open[channel]) {
            return kAmplifierTop;
        }
        Known& known = known_[channel];
        if (known.celsius != celsius[channel]) {
            known = {celsius[channel], amplifier_volts(celsius[channel])};
        }
        return known.volts;
    }
    if (channel == kBoardSensor) {
        return board_sensor_volts(board_celsius);
    }
    return channel == kSupply ? std::clamp(supply / kSupplyDivider, 0.0, kVref) : 0.0;
}

void Inputs::save(std::vector<uint8_t>& out) const {
    common::put_value(out, celsius);
    common::put_value(out, open);
    common::put_value(out, supply);
    common::put_value(out, board_celsius);
}

void Inputs::load(const uint8_t*& in) {
    common::get_value(in, celsius);
    common::get_value(in, open);
    common::get_value(in, supply);
    common::get_value(in, board_celsius);
}

Tc8::Tc8(const Config& config)
    : soc([&] {
          hcs12::MachineConfig machine;
          machine.engine = config.engine;
          return machine;
      }()) {
    soc.can->attach(can_bus);
    inputs.create("board.inputs");
    soc.m.add(inputs.shared());
    soc.atd->volts = [this](size_t channel) { return inputs->pin_volts(channel); };
}

void Tc8::load_flash(std::span<const uint8_t> image) {
    soc.flash->load_pflash(image);
}

void Tc8::load_dflash(std::span<const uint8_t> image) {
    soc.flash->load_dflash(image);
}

void Tc8::power_on() {
    // (RAM comes up as anything; zero is what is easiest to reproduce)
    for (const mc9s12p::Memory& area : mc9s12p::kMemory) {
        if (area.kind == hcs12::Region::Ram) {
            std::ranges::fill(std::span(soc.m.mem.flat.bytes).subspan(area.base, area.size), uint8_t{0});
        }
    }
    soc.power_on();
}

std::span<const uint8_t> code_of(const Tc8& tc8) {
    return tc8.flash().last(mc9s12p::kPageSize);
}

}  // namespace sim::racegrade_tc8
