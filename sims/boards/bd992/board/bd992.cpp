#include "bd992/board/bd992.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>

#include "timg/timg.h"

namespace sim::bd992 {

namespace {

zynq7000::SocConfig soc_config(const BoardConfig& config) {
    zynq7000::SocConfig cfg;
    cfg.engine = config.engine;
    cfg.core_hz = kCoreHz;
    cfg.ddr_bytes = kDdrBytes;
    return cfg;
}

constexpr devices::SpiNorConfig kFlashPart{{0xC2, 0x20, 0x1A}};

}  // namespace

Board::Board(BoardConfig config)
    : soc(soc_config(config)), flash_bytes(kFlashBytes, 0xFF), flash(kFlashPart, flash_bytes) {
    soc.qspi->flash = &flash;
    flash.on_change = [this](uint32_t offset, uint32_t length) { flash_changed(offset, length); };

    // The UARTs' 64 KB windows split GP1; the rest of both ports is storage.
    auto window = [this](std::string name, uint32_t base, uint32_t size, std::vector<PlWindow::Fixed> fixed) {
        auto w = std::make_shared<PlWindow>(std::move(name), std::move(fixed));
        soc.machine.add(w);
        soc.machine.map(base, size, *w);
        pl.push_back(w);
    };
    window("pl.gp0", kGp0, kGpSize, {{kBaseband[0] - kGp0, kBasebandId}});
    window("pl.gp1", kGp1, kPlUart - kGp1, {{kBaseband[1] - kGp1, kBasebandId}});
    const uint32_t uarts_end = kPlUart + kPlUarts * kPlUartStride;
    window("pl.gp1_high", uarts_end, kGp1 + kGpSize - uarts_end, {});
    epoch = std::make_shared<BasebandEpochPage>("pl.baseband0.epoch");
    epoch->irq = soc.mpcore->line(zynq7000::irq::kPl0 + kEpochIrq);
    soc.machine.add(epoch);
    soc.machine.map(kBaseband[0] + BasebandEpochPage::kPage, 0x1000, *epoch);  // over the window's page
    for (unsigned k = 0; k < kPlUarts; ++k) {
        auto u = std::make_shared<peripherals::Ns16550>("pl.uart" + std::to_string(k), kPlUartRefHz);
        u->irq = soc.mpcore->line(zynq7000::irq::kPl0 + kPlUartIrq + k);
        soc.machine.add(u);
        soc.machine.map(kPlUart + k * kPlUartStride, kPlUartStride, *u);
        pl_uart[k] = u;
    }

    for (uint8_t address : kRfAddresses) {
        rf.push_back(std::make_unique<devices::I2cRegisters>("rf"));
        soc.i2c[1]->bus.attach(address, *rf.back());
    }
    for (uint8_t k = 0; k < kEeproms; ++k) {
        std::vector<std::pair<uint8_t, uint8_t>> fixed;  // the upper half is write-protected
        for (unsigned at = 0x80; at < 0x100; ++at) {
            fixed.emplace_back(static_cast<uint8_t>(at), at >= kMacOffset ? kMacs[k][at - kMacOffset] : 0xFF);
        }
        eeprom.push_back(std::make_unique<devices::I2cRegisters>("eeprom" + std::to_string(k), 0xFF, fixed));
        soc.i2c[1]->bus.attach(static_cast<uint8_t>(kEepromAddress + k), *eeprom.back());
    }
    // a temperature register (pointer 0) of 25 C: a 12-bit count of 1/16 C, left-justified, most significant first
    temperature = std::make_unique<devices::I2cRegisters>("temperature", 0, std::vector<std::pair<uint8_t, uint8_t>>{
                                                                                {0x00, 0x19}, {0x01, 0x00}});
    soc.i2c[1]->bus.attach(kTempSensorAddress, *temperature);
    soc.gpio->set_input(kBootStrapPin, true);

    soc.gem[0]->mdio_read = [this](unsigned address, unsigned reg) -> std::optional<uint16_t> {
        if (address != kPhyAddress) {
            return std::nullopt;
        }
        return phy.read(reg);
    };
    soc.gem[0]->mdio_write = [this](unsigned address, unsigned reg, uint16_t value) {
        if (address == kPhyAddress) {
            phy.write(reg, value);
        }
    };
}

void Board::save_parts(std::vector<uint8_t>& out) const {
    for (const auto& r : rf) {
        r->save(out);
    }
    for (const auto& e : eeprom) {
        e->save(out);
    }
    phy.save(out);
}

void Board::load_parts(const uint8_t*& in) {
    for (const auto& r : rf) {
        r->load(in);
    }
    for (const auto& e : eeprom) {
        e->load(in);
    }
    phy.load(in);
}

void Board::flash_changed(uint32_t offset, uint32_t length) {
    // the linear window shows the first 32 MB; a program or erase there must be seen by code reading it
    if (offset >= zynq7000::map::kLinearQspiSize) {
        return;
    }
    length = std::min(length, zynq7000::map::kLinearQspiSize - offset);
    std::memcpy(soc.linear_qspi + offset, flash_bytes.data() + offset, length);
    soc.machine.memory_changed(zynq7000::map::kLinearQspi + offset, length);
}

void Board::install(std::span<const uint8_t> timg) {
    firmware::timg::Image image;
    if (const auto e = firmware::timg::parse(timg, &image); e != firmware::timg::Error::None) {
        throw std::runtime_error("not a usable .timg: " + std::string(firmware::timg::describe(e)));
    }
    const auto& a = image.region_a;
    const auto& b = image.region_b;
    if (a.length > kRegionB || uint64_t(kRegionB) + b.length > flash_bytes.size()) {
        throw std::runtime_error("the .timg's regions do not fit the flash's layout");
    }
    std::fill(flash_bytes.begin(), flash_bytes.end(), uint8_t{0xFF});
    std::memcpy(flash_bytes.data(), timg.data() + a.offset, a.length);
    std::memcpy(flash_bytes.data() + kRegionB, timg.data() + b.offset, b.length);
    if (!soc.load_flash(std::span<const uint8_t>(flash_bytes).first(zynq7000::map::kLinearQspiSize))) {
        throw std::runtime_error("the flash does not fit the linear window");
    }
}

void Board::install_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + path);
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    install(bytes);
}

zynq7000::boot::Plan Board::power_on() {
    flash.reset();
    return soc.reset();
}

}  // namespace sim::bd992
