#include "m150/board/m150.h"

#include <cstring>
#include <stdexcept>

#include "common/files.h"
#include "common/sha256.h"

namespace sim::m150 {

namespace {
e200::MachineConfig with_core_clock(e200::MachineConfig config) {
    config.core_hz = 125'000'000;  // the M150's system clock (the firmware's 125 MHz timebase)
    return config;
}
}  // namespace

Board::Board(e200::MachineConfig config)
    : m(with_core_clock(config)), soc(m, mpc55xx::SocConfig{}), topology(topology::m150()) {
    external_ram = m.map_ram(kExternalRam, kExternalRamSize);
    fpga = std::make_shared<mpc55xx::StubModule>(kFpga);
    m.add(fpga);
    m.map(kFpga.base, kFpga.size, *fpga);
}

std::string Board::firmware_hash() const {
    common::Sha256 hash;
    hash.add({soc.flash, mpc55xx::map::kFlashSize});
    return hash.hex();
}

bool Board::power_on() {
    std::memset(external_ram, 0, kExternalRamSize);
    std::memset(soc.sram, 0, mpc55xx::map::kSramSize);
    m.memory_changed(kExternalRam, kExternalRamSize);
    m.memory_changed(mpc55xx::map::kSram, mpc55xx::map::kSramSize);
    return reset();
}

void Board::load_flash_file(const std::string& path) {
    if (!soc.load_flash(common::read_file(path))) {
        throw std::runtime_error(path + ": larger than the internal flash (2 MB)");
    }
}

}  // namespace sim::m150
