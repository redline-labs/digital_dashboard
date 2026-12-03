#include "zynq7000/soc.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

#include "common/model_gap.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;
using Stub = common::StubModule<std::endian::little>;

// The L2C-310 (PL310 r3p2) as far as firmware that maintains it sees: its registers are storage, the cache ID reads
// the part's, and a maintenance operation (sync, and invalidate/clean by line or way) completes at once -- its
// register reads 0 -- because nothing is cached.
class L2c310 final : public common::MmioDevice {
   public:
    L2c310() : MmioDevice("l2c") {
    }
    uint32_t read(uint32_t offset, unsigned size) override {
        const uint32_t at = offset & ~3u;
        if (at == 0x000) return Word::slice(0x410000C8, offset, size);  // reg0_cache_id
        if (maintenance(at)) return 0;
        return regs_.get(offset, size);
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        if (!maintenance(offset & ~3u)) {
            regs_.set(offset, size, value);
        }
    }
    void reset() override {
        regs_.clear();
    }
    void save(std::vector<uint8_t>& out) const override {
        regs_.save(out);
    }
    void load(const uint8_t*& in) override {
        regs_.load(in);
    }

   private:
    static bool maintenance(uint32_t at) {
        return at == 0x730 || (at >= 0x770 && at <= 0x7FC);
    }
    Word regs_{0x1000};
};

armv7::MachineConfig machine_config(const SocConfig& c) {
    armv7::MachineConfig m;
    m.cores = kCores;
    m.core_hz = c.core_hz;
    m.quantum_cycles = c.quantum_cycles;
    m.engine = c.engine;
    return m;
}

// The ROM's loops, in the high OCM block it leaves to the FSBL (A32).
constexpr uint32_t kCpu1LoopCode[] = {
    0xE320F002,  // wfe
    0xE3E0000F,  // mvn r0, #15          @ r0 = 0xFFFFFFF0
    0xE5901000,  // ldr r1, [r0]
    0xE12FFF11,  // bx r1                @ the loop itself until something else is written there
};
constexpr uint32_t kLockdownCode[] = {
    0xE320F003,  // wfi
    0xEAFFFFFD,  // b <the wfi>
};

const Window& window(std::string_view name) {
    for (const Window& w : kWindows) {
        if (w.name == name) return w;
    }
    std::abort();  // a name from the table below; misspelling it is a programming error
}

}  // namespace

Zynq7010::Zynq7010(SocConfig config) : cfg(config), machine(machine_config(config)) {
    cfg.ddr_bytes = std::min(cfg.ddr_bytes, map::kDdrMax);
    ddr = machine.map_ram(map::kDdr, cfg.ddr_bytes);
    ocm = machine.map_ram(map::kOcmHigh, map::kOcmSize);
    linear_qspi = machine.map_rom(map::kLinearQspi, map::kLinearQspiSize);
    std::memset(linear_qspi, 0xFF, map::kLinearQspiSize);  // erased

    mpcore = std::make_shared<MpCore>(machine);
    machine.add(mpcore);
    machine.map(map::kMpCore, window("mpcore").size, *mpcore);

    slcr = std::make_shared<Slcr>(id_code(cfg.revision, kDevice7z010), cfg.boot_mode);
    slcr->on_ocm_cfg = [this](uint32_t ram_hi) { map_ocm(ram_hi); };
    machine.add(slcr);
    machine.map(map::kSlcr, 0x1000, *slcr);

    const unsigned uart_irq[2] = {irq::kUart0, irq::kUart1};
    const uint32_t uart_base[2] = {map::kUart0, map::kUart1};
    for (size_t k = 0; k < 2; ++k) {
        uart[k] = std::make_shared<Uart>("uart" + std::to_string(k), cfg.uart_ref_hz);
        uart[k]->irq = mpcore->line(uart_irq[k]);
        machine.add(uart[k]);
        machine.map(uart_base[k], 0x1000, *uart[k]);
    }

    const unsigned i2c_irq[2] = {irq::kI2c0, irq::kI2c1};
    const uint32_t i2c_base[2] = {map::kI2c0, map::kI2c1};
    for (size_t k = 0; k < 2; ++k) {
        i2c[k] = std::make_shared<I2c>("i2c" + std::to_string(k));
        i2c[k]->irq = mpcore->line(i2c_irq[k]);
        machine.add(i2c[k]);
        machine.map(i2c_base[k], 0x1000, *i2c[k]);
    }

    gpio = std::make_shared<Gpio>();
    gpio->irq = mpcore->line(irq::kGpio);
    machine.add(gpio);
    machine.map(map::kGpio, 0x1000, *gpio);

    qspi = std::make_shared<Qspi>();
    qspi->irq = mpcore->line(irq::kQspi);
    machine.add(qspi);
    machine.map(map::kQspi, 0x1000, *qspi);

    devcfg = std::make_shared<Devcfg>();
    devcfg->irq = mpcore->line(irq::kDevcfg);
    machine.add(devcfg);
    machine.map(map::kDevcfg, 0x1000, *devcfg);

    const unsigned can_irq[2] = {irq::kCan0, irq::kCan1};
    const uint32_t can_base[2] = {map::kCan0, map::kCan1};
    for (size_t k = 0; k < 2; ++k) {
        can[k] = std::make_shared<CanPs>("can" + std::to_string(k), cfg.can_ref_hz);
        can[k]->irq = mpcore->line(can_irq[k]);
        can[k]->attach(can_bus[k]);
        machine.add(can[k]);
        machine.map(can_base[k], 0x1000, *can[k]);
    }

    const unsigned sd_irq[2] = {irq::kSdio0, irq::kSdio1};
    const uint32_t sd_base[2] = {map::kSdio0, map::kSdio1};
    for (size_t k = 0; k < 2; ++k) {
        sd[k] = std::make_shared<Sdhci>("sdio" + std::to_string(k));
        sd[k]->irq = mpcore->line(sd_irq[k]);
        machine.add(sd[k]);
        machine.map(sd_base[k], 0x1000, *sd[k]);
    }

    // Ethernet: the board wires each MAC's management bus to its PHY and its frames to the outside
    const unsigned gem_irq[2] = {irq::kGem0, irq::kGem1};
    const uint32_t gem_base[2] = {map::kGem0, map::kGem1};
    for (size_t k = 0; k < 2; ++k) {
        gem[k] = std::make_shared<Gem>("gem" + std::to_string(k));
        gem[k]->irq = mpcore->line(gem_irq[k]);
        gem[k]->bus_read = [this](uint32_t pa, unsigned size, uint32_t* v) { return machine.bus_read(pa, size, v); };
        gem[k]->bus_write = [this](uint32_t pa, unsigned size, uint32_t v) { return machine.bus_write(pa, size, v); };
        machine.add(gem[k]);
        machine.map(gem_base[k], 0x1000, *gem[k]);
    }

    // One controller behind both its secure and non-secure windows: security is not modelled
    dmac = std::make_shared<Pl330>();
    for (unsigned k = 0; k < Pl330::kIrqs; ++k) {
        dmac->irq[k] = mpcore->line(k < 4 ? irq::kDmac0 + k : irq::kDmac4 + k - 4);
    }
    dmac->abort_irq = mpcore->line(irq::kDmacAbort);
    dmac->bus_read = [this](uint32_t pa, unsigned size, uint32_t* v) { return machine.bus_read(pa, size, v); };
    dmac->bus_write = [this](uint32_t pa, unsigned size, uint32_t v) { return machine.bus_write(pa, size, v); };
    machine.add(dmac);
    machine.map(map::kDmacSecure, 0x1000, *dmac);
    machine.map(map::kDmacNonSecure, 0x1000, *dmac);

    l2c = std::make_shared<L2c310>();
    machine.add(l2c);
    machine.map(map::kL2c, 0x1000, *l2c);

    // DDR controller: its timing registers are electrical and expected; the mode status reads "normal operation"
    add_stub(window("ddrc"), {{0x054, 0x1}}, false);
    // USB: USBCMD's controller reset completes at once
    for (std::string_view usb : {"usb0", "usb1"}) {
        add_stub(window(usb)).self_clearing = {{0x140, 1u << 1}};
    }
    for (const Window& w : kWindows) {
        const std::string_view modelled[] = {"mpcore", "slcr", "uart0", "uart1", "l2c",  "ddrc", "devcfg", "i2c0",
                                             "i2c1",   "qspi", "gpio",  "usb0",  "usb1", "gem0", "gem1",
                                             "can0",   "can1",  "sdio0", "sdio1", "dmac_s", "dmac_ns"};
        if (std::find(std::begin(modelled), std::end(modelled), w.name) == std::end(modelled)) {
            add_stub(w);
        }
    }
    map_ocm(0);
}

common::StubModule<std::endian::little>& Zynq7010::add_stub(const Window& w, std::vector<Stub::Fixed> fixed,
                                                             bool log_writes) {
    auto stub = std::make_shared<Stub>(std::string(w.name), w.size, std::move(fixed));
    stub->log_writes = log_writes;
    machine.add(stub);
    machine.map(w.base, w.size, *stub);
    stubs.push_back(stub);
    return *stub;
}

void Zynq7010::map_ocm(uint32_t ram_hi) {
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t low = map::kOcmLow + i * map::kOcmBlock;
        const uint32_t high = map::kOcmHigh + i * map::kOcmBlock;
        uint8_t* block = ocm + i * map::kOcmBlock;
        if ((ram_hi >> i) & 1) {
            machine.map_alias(high, map::kOcmBlock, block);
            if (low + map::kOcmBlock <= cfg.ddr_bytes) {
                machine.map_alias(low, map::kOcmBlock, ddr + low);
            } else {
                machine.unmap(low, map::kOcmBlock);
            }
        } else {
            machine.map_alias(low, map::kOcmBlock, block);
            machine.unmap(high, map::kOcmBlock);
        }
    }
}

bool Zynq7010::load_flash(std::span<const uint8_t> bytes) {
    if (bytes.size() > map::kLinearQspiSize) {
        return false;
    }
    flash_.assign(bytes.begin(), bytes.end());
    std::memset(linear_qspi, 0xFF, map::kLinearQspiSize);
    std::memcpy(linear_qspi, bytes.data(), bytes.size());
    machine.memory_changed(map::kLinearQspi, map::kLinearQspiSize);
    return true;
}

boot::Plan Zynq7010::reset() {
    machine.reset();
    map_ocm(0);
    return boot_rom();
}

boot::Plan Zynq7010::boot_rom() {
    // The ROM runs with all of OCM high and leaves the top block there (UG585 figure 6-10).
    slcr->set(slcr::kOcmConfig, 0x18);
    const auto put = [this](uint32_t at, std::span<const uint32_t> words) {
        machine.load_image(at, reinterpret_cast<const uint8_t*>(words.data()), words.size_bytes());
    };
    put(kCpu1Loop, kCpu1LoopCode);
    put(kLockdownLoop, kLockdownCode);
    const uint32_t mailbox[] = {kCpu1Loop};
    put(kCpu1Mailbox, mailbox);

    boot::Plan plan = boot::plan(flash_);
    if (plan.error == boot::Error::None) {
        slcr->lock(false);
        for (unsigned k = 0; k < plan.write_count; ++k) {
            machine.bus_write(plan.writes[k].address, 4, plan.writes[k].value);
        }
        slcr->lock(true);
        if (!plan.execute_in_place) {
            machine.load_image(0, flash_.data() + plan.source, plan.length);
        }
    }
    // POR, and the ROM's error code (0 when it booted)
    slcr->set(slcr::kRebootStatus, 1u << 22 | static_cast<uint32_t>(plan.error));

    for (unsigned k = 0; k < kCores; ++k) {
        armv7::CpuState& s = machine.core(k).state;
        s.pc = k == 1 ? kCpu1Loop : plan.error == boot::Error::None ? plan.start : kLockdownLoop;
    }
    return plan;
}

}  // namespace sim::zynq7000
