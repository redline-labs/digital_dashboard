#include "bd992/board/bd992.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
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
    write_flash_file(offset, length);
    // the linear window shows the first 32 MB; a program or erase there must be seen by code reading it
    if (offset >= zynq7000::map::kLinearQspiSize) {
        return;
    }
    length = std::min(length, zynq7000::map::kLinearQspiSize - offset);
    std::memcpy(soc.linear_qspi + offset, flash_bytes.data() + offset, length);
    soc.machine.memory_changed(zynq7000::map::kLinearQspi + offset, length);
}

void Board::write_flash_file(uint32_t offset, uint32_t length) {
    if (!flash_file_.is_open()) {
        return;
    }
    flash_file_.seekp(std::streamoff(offset));
    flash_file_.write(reinterpret_cast<const char*>(flash_bytes.data() + offset), std::streamsize(length));
    flash_file_.flush();  // what was programmed survives the process, as it survives a power cut
    if (!flash_file_) {
        flash_file_error_ = "writing the flash file failed; it no longer follows the flash";
        flash_file_.close();
    }
}

void Board::flash_replaced() {
    write_flash_file(0, kFlashBytes);
    if (!soc.load_flash(std::span<const uint8_t>(flash_bytes).first(zynq7000::map::kLinearQspiSize))) {
        throw std::runtime_error("the flash does not fit the linear window");
    }
}

void Board::install(std::span<const uint8_t> timg, bool keep_rest) {
    firmware::timg::Image image;
    if (const auto e = firmware::timg::parse(timg, &image); e != firmware::timg::Error::None) {
        throw std::runtime_error("not a usable .timg: " + std::string(firmware::timg::describe(e)));
    }
    const auto& a = image.region_a;
    const auto& b = image.region_b;
    if (a.length > kRegionB || uint64_t(kRegionB) + b.length > flash_bytes.size()) {
        throw std::runtime_error("the .timg's regions do not fit the flash's layout");
    }
    if (!keep_rest) {
        std::fill(flash_bytes.begin(), flash_bytes.end(), uint8_t{0xFF});
    }
    std::memcpy(flash_bytes.data(), timg.data() + a.offset, a.length);
    std::memcpy(flash_bytes.data() + kRegionB, timg.data() + b.offset, b.length);
    flash_replaced();
}

void Board::install_file(const std::string& path, bool keep_rest) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + path);
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    install(bytes, keep_rest);
}

void Board::open_flash_file(const std::string& path, const std::string& timg) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (exists) {
        const auto size = fs::file_size(path, ec);
        if (ec || size != kFlashBytes) {
            throw std::runtime_error(path + ": not a flash image of this board (" +
                                     (ec ? ec.message() : std::to_string(size) + " bytes") + ", " +
                                     std::to_string(kFlashBytes) + " expected)");
        }
        std::ifstream in(path, std::ios::binary);
        std::vector<uint8_t> bytes(kFlashBytes);
        if (!in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()))) {
            throw std::runtime_error("cannot read " + path);
        }
        // copied in, not moved: the flash part keeps a span onto flash_bytes
        const std::vector<uint8_t> was = flash_bytes;
        std::copy(bytes.begin(), bytes.end(), flash_bytes.begin());
        try {
            if (!timg.empty()) {
                install_file(timg, true);
            }
        } catch (...) {
            std::copy(was.begin(), was.end(), flash_bytes.begin());
            throw;
        }
    } else {
        if (timg.empty()) {
            throw std::runtime_error(path + " does not exist, and creating it needs a .timg");
        }
        install_file(timg);
    }
    if (!soc.load_flash(std::span<const uint8_t>(flash_bytes).first(zynq7000::map::kLinearQspiSize))) {
        throw std::runtime_error("the flash does not fit the linear window");
    }
    const auto mode = std::ios::binary | std::ios::in | std::ios::out;
    flash_file_.open(path, exists ? mode : mode | std::ios::trunc);
    if (!flash_file_) {
        throw std::runtime_error("cannot write " + path);
    }
    flash_file_error_.clear();
    if (!exists || !timg.empty()) {
        write_flash_file(0, kFlashBytes);
        if (!flash_file_error_.empty()) {
            throw std::runtime_error(path + ": " + flash_file_error_);
        }
    }
}

zynq7000::boot::Plan Board::power_on() {
    flash.reset();
    return soc.reset();
}

}  // namespace sim::bd992
