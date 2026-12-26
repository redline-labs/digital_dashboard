#include "zynq7000/soc.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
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

using common::IrqLine;

constexpr int source(unsigned id) {
    return static_cast<int>(id);
}
constexpr auto kInterrupts = std::to_array<common::IrqRoute<Zynq7010>>({
    {source(irq::kDevcfg), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.devcfg->irq; }},
    {source(irq::kDmacAbort), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.dmac->abort_irq; }},
    {source(irq::kDmac0), 4, [](Zynq7010& s, size_t k) -> IrqLine& { return s.dmac->irq[k]; }},
    {source(irq::kDmac4), 4, [](Zynq7010& s, size_t k) -> IrqLine& { return s.dmac->irq[4 + k]; }},
    {source(irq::kQspi), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.qspi->irq; }},
    {source(irq::kGpio), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.gpio->irq; }},
    {source(irq::kGem0), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.gem[0]->irq; }},
    {source(irq::kGem1), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.gem[1]->irq; }},
    {source(irq::kSdio0), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.sd[0]->irq; }},
    {source(irq::kSdio1), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.sd[1]->irq; }},
    {source(irq::kI2c0), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.i2c[0]->irq; }},
    {source(irq::kI2c1), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.i2c[1]->irq; }},
    {source(irq::kUart0), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.uart[0]->irq; }},
    {source(irq::kUart1), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.uart[1]->irq; }},
    {source(irq::kCan0), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.can[0]->irq; }},
    {source(irq::kCan1), 1, [](Zynq7010& s, size_t) -> IrqLine& { return s.can[1]->irq; }},
});
static_assert(common::sources_are_sound(kInterrupts, source(irq::kFirstShared), source(irq::kCount)),
              "an interrupt ID is wired twice");

}  // namespace

common::MmioDevice& Zynq7010::device(Module module) const {
    switch (module) {
        case Module::MpCore: return *mpcore;
        case Module::Slcr: return *slcr;
        case Module::Uart0: return *uart[0];
        case Module::Uart1: return *uart[1];
        case Module::I2c0: return *i2c[0];
        case Module::I2c1: return *i2c[1];
        case Module::Gpio: return *gpio;
        case Module::Qspi: return *qspi;
        case Module::Devcfg: return *devcfg;
        case Module::Can0: return *can[0];
        case Module::Can1: return *can[1];
        case Module::Sdio0: return *sd[0];
        case Module::Sdio1: return *sd[1];
        case Module::Gem0: return *gem[0];
        case Module::Gem1: return *gem[1];
        case Module::Dmac: return *dmac;
        case Module::L2c: return *l2c;
    }
    throw std::logic_error("zynq7000: no such module");
}

Zynq7010::Zynq7010(SocConfig config) : cfg(config), machine(machine_config(config)) {
    cfg.ddr_bytes = std::min(cfg.ddr_bytes, map::kDdrMax);
    ddr = machine.map_ram(map::kDdr, cfg.ddr_bytes);
    ocm = machine.map_ram(map::kOcmHigh, map::kOcmSize);
    linear_qspi = machine.map_rom(map::kLinearQspi, map::kLinearQspiSize);
    std::memset(linear_qspi, 0xFF, map::kLinearQspiSize);  // erased

    // modules, in snapshot / event order
    mpcore = std::make_shared<MpCore>(machine);
    machine.add(mpcore);

    slcr = std::make_shared<Slcr>(id_code(cfg.revision, kDevice7z010), cfg.boot_mode);
    slcr->on_ocm_cfg = [this](uint32_t ram_hi) { map_ocm(ram_hi); };
    machine.add(slcr);

    for (size_t k = 0; k < 2; ++k) {
        uart[k] = std::make_shared<Uart>("uart" + std::to_string(k), cfg.uart_ref_hz);
        machine.add(uart[k]);
    }

    for (size_t k = 0; k < 2; ++k) {
        i2c[k] = std::make_shared<I2c>("i2c" + std::to_string(k));
        machine.add(i2c[k]);
    }

    gpio = std::make_shared<Gpio>();
    machine.add(gpio);

    qspi = std::make_shared<Qspi>();
    machine.add(qspi);

    devcfg = std::make_shared<Devcfg>();
    machine.add(devcfg);

    for (size_t k = 0; k < 2; ++k) {
        can[k] = std::make_shared<CanPs>("can" + std::to_string(k), cfg.can_ref_hz);
        can[k]->attach(can_bus[k]);
        machine.add(can[k]);
    }

    for (size_t k = 0; k < 2; ++k) {
        sd[k] = std::make_shared<Sdhci>("sdio" + std::to_string(k));
        machine.add(sd[k]);
    }

    // Ethernet: the board wires each MAC's management bus to its PHY and its frames to the outside
    for (size_t k = 0; k < 2; ++k) {
        gem[k] = std::make_shared<Gem>("gem" + std::to_string(k));
        gem[k]->bus_read = [this](uint32_t pa, unsigned size, uint32_t* v) { return machine.bus_read(pa, size, v); };
        gem[k]->bus_write = [this](uint32_t pa, unsigned size, uint32_t v) { return machine.bus_write(pa, size, v); };
        machine.add(gem[k]);
    }

    dmac = std::make_shared<Pl330>();
    dmac->bus_read = [this](uint32_t pa, unsigned size, uint32_t* v) { return machine.bus_read(pa, size, v); };
    dmac->bus_write = [this](uint32_t pa, unsigned size, uint32_t v) { return machine.bus_write(pa, size, v); };
    machine.add(dmac);

    l2c = std::make_shared<L2c310>();
    machine.add(l2c);

    for (const common::Window<Module>& w : kWindows) {
        machine.map(w.base, w.size, device(w.module), w.offset);
    }
    for (const common::StubWindow& w : kStubs) {
        auto stub = std::make_shared<Stub>(w);
        machine.add(stub);
        machine.map(w.base, w.size, *stub);
        stubs.push_back(std::move(stub));
    }
    common::connect<Zynq7010>(kInterrupts, *this, *mpcore);
    map_ocm(0);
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
