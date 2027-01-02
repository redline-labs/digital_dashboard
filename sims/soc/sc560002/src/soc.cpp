#include "sc560002/soc.h"

#include <algorithm>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "common/time.h"
#include "mcore/cache.h"
#include "mcore/mpu.h"
#include "sc560002/flash_module.h"
#include "sc560002/misr.h"
#include "sc560002/plain_page.h"

namespace sim::sc560002 {

using common::FaultRecord;
using common::LineFault;

namespace {

mcore::MachineConfig machine_config(const SocConfig& config) {
    mcore::MachineConfig machine = config.machine;
    machine.code_size = map::kFlashSize;
    return machine;
}

void pad_with_erased(std::vector<uint8_t>& image, size_t size, std::string_view what) {
    if (image.size() > size) {
        throw std::invalid_argument("the image of the " + std::string(what) + " is larger than it");
    }
    image.resize(size, 0xFF);
}

// An activation's end has no limit from here on.
constexpr double kForever = 1e17;

uint64_t ticks_at(double seconds, double hz) {
    return seconds >= kForever ? kNever : uint64_t(seconds * hz);
}

uint8_t kinds_of(BusErrorAccess access) {
    switch (access) {
        case BusErrorAccess::Read: return mcore::access::kRead;
        case BusErrorAccess::Write: return mcore::access::kWrite;
        case BusErrorAccess::Any: return mcore::access::kRead | mcore::access::kWrite;
    }
    return 0;
}

}  // namespace

Sc560002::Sc560002(const SocConfig& config, SocImages images, common::FaultList* faults)
    : faults_(faults),
      machine_(std::make_unique<mcore::Machine>(machine_config(config))),
      k_line_fault_(site("soc"), "kline",
                    "the K-line wire: shorted to ground or to the battery, or "
                    "the ECU's receive path open",
                    "low, high, rx_open",
                    [this](const std::vector<FaultRecord>& records, size_t known) {
                        for (const FaultRecord& record : std::span(records).subspan(known)) {
                            inject_line_fault(record);
                        }
                    }),
      bus_error_fault_(site("soc"), "bus", "data accesses of an address range get a transfer error", "read, write, any",
                       [this](const std::vector<FaultRecord>& records, size_t known) {
                           for (const FaultRecord& record : std::span(records).subspan(known)) {
                               add_bus_error(record);
                           }
                       }) {
    k_line_fault_.name_effects(kKLineEffects);
    bus_error_fault_.name_effects(kBusErrorEffects);

    std::vector<uint8_t> data_flash = std::move(images.data_flash);
    pad_with_erased(data_flash, map::kPage, "data flash");
    add_memories(std::move(images.flash));

    mcore::Machine& m = *machine_;
    m.add(std::make_shared<mcore::CacheController>(),
          {.base = mcore::CacheController::kBase, .size = mcore::CacheController::kSize});
    m.add(std::make_shared<mcore::CoreSpaceTail>(),
          {.base = mcore::CoreSpaceTail::kBase, .size = mcore::CoreSpaceTail::kSize});

    intc.create("soc.intc");
    m.add(intc.shared(), Intc::placement(map::kIntc));
    m.set_interrupt_controller(intc.get());

    mios_f8.create("soc.mios.f8", "miosF8", MiosUnit::F8).connect_irq(*intc);
    m.add(mios_f8.shared(), Mios::placement(map::kMiosF8));
    mios_d8.create("soc.mios.d8", "miosD8", MiosUnit::D8).connect_irq(*intc);
    m.add(mios_d8.shared(), Mios::placement(map::kMiosD8));
    ports.create("soc.ports", config.port_levels, site("soc.ports"));
    m.add(ports.shared(), Ports::placement(map::kPorts));

    for (size_t n = 0; n < can.size(); n++) {
        const std::string path = "soc.can[" + std::to_string(n) + "]";
        FlexCan& module = can[n].create(path, "can" + std::to_string(n), kCanModules[n], m.cfg.tick_hz);
        module.connect_irq(*intc);
        module.controller().attach(can_bus[n]);
        m.add(can[n].shared(), FlexCan::placement(kCanModules[n]));
        can_faults_[n] = std::make_unique<CanFaultPoints>(site(path.c_str()), n, module, can_bus[n]);
    }

    add_error_logic();
    upsets.create("soc.ram", site("soc"));
    m.add(upsets.shared());
    qspi.create("soc.qspi");
    m.add(qspi.shared(), Qspi::placement(map::kQspi));
    reset_block.create("soc.reset", site("soc.reset"));
    m.add(reset_block.shared(), ResetController::placement());
    edge_port.create("soc.eport", config.edge_port_levels).connect_irq(*intc);
    m.add(edge_port.shared(), EdgePort::placement(map::kEdgePort));
    flash.create("soc.flash");
    m.add(flash.shared(), FlashController::placement());
    connect_flash();
    pll.create("soc.pll", site("soc.pll"));
    m.add(pll.shared(), Pll::placement());
    connect_resets(config);

    const auto data_flash_page = std::make_shared<PlainPage>("dflash", map::kPage);
    data_flash_page->set_bytes(0, data_flash);
    m.add(data_flash_page, {.base = map::kDataFlash, .size = map::kPage});
    m.add(flash_module::make(), {.base = map::kFlashModule, .size = flash_module::kSize});

    sci.create("soc.sci", std::make_shared<common::KLine>()).connect_irq(*intc);
    m.add(sci.shared(), Sci::placement(map::kSci));
    m.add(std::make_shared<mcore::Mpu>(), {.base = mcore::Mpu::kBase, .size = mcore::Mpu::kSize});
}

void Sc560002::add_memories(std::vector<uint8_t> flash_image) {
    pad_with_erased(flash_image, map::kFlashSize, "flash");
    machine_->set_code(flash_image);
    machine_->mem.add_rom(map::kFlash, std::move(flash_image), "flash");
    machine_->mem.add_ram(map::kRam, map::kRamSize, "ram");
}

void Sc560002::add_error_logic() {
    const auto errors = std::make_shared<ErrState>();
    const auto update_line = [errors, line = error_line_, m = machine_.get()] {
        line->set(errors->error_out(), m->now());
    };
    for (const size_t module : {ErrState::kModuleF5, ErrState::kModuleD5}) {
        const auto flags = std::make_shared<ErrFlags>(module, errors);
        flags->on_change = update_line;
        flags->error_line = error_line_;
        machine_->add(flags, ErrFlags::placement(module));
    }
    machine_->add(std::make_shared<Misr>(), Misr::placement());
    machine_->add(std::make_shared<InjectionProbe>(errors), InjectionProbe::placement());

    test_words.create("soc.test_words", errors).on_error = [this, update_line] {
        update_line();
        flash->ecc_event();
    };
    machine_->add(test_words.shared(), FlashTestWords::placement());
    memory_defects.create("soc.ecc", errors, site("soc.ecc")).on_change = update_line;
    machine_->add(memory_defects.shared());
}

void Sc560002::connect_flash() {
    machine_->mem.set_flash_write_port(flash.get());
    flash->on_erased = [words = test_words.get()](uint32_t base, uint32_t size) {
        if (map::kTestWords - base < size) {
            words->erased();
        }
    };
    test_words->set_decoder([controller = flash.get()](uint32_t address, uint64_t& value) {
        return controller->ecc_read(address, value) == FlashController::EccRead::Uncorrectable;
    });
    test_words->set_store([controller = flash.get()](uint32_t address, unsigned size, uint32_t value) {
        if (controller->takes_writes()) {
            controller->array_write(address, size, value);
        }
    });
}

void Sc560002::connect_resets(const SocConfig& config) {
    ResetController* const block = reset_block.get();
    block->reset_vbr = config.reset_vbr;
    machine_->on_reset_request = [block](uint8_t cause) { block->mcu_reset(cause); };
    pll->on_reset = [block](uint8_t cause) { block->pulse_reset(cause); };
    if (config.syncr_after_reset) {
        pll->set_syncr_after_reset(*config.syncr_after_reset);
    }
    block->soft_reset_hold = [synthesizer = pll.get(), hz = double(machine_->cfg.tick_hz)] {
        const double us = ResetController::kSoftResetSequenceUs + synthesizer->reset_relock_us();
        return uint64_t(us * hz / 1e6);
    };
}

Sc560002::FlashEcc Sc560002::flash_ecc() const {
    return {.factory_words = test_words->present(), .stale_checks = flash->stale_checks()};
}

void Sc560002::set_flash_ecc(const FlashEcc& ecc) {
    test_words->set_present(ecc.factory_words);
    flash->set_stale_checks(ecc.stale_checks);
}

// With the detail "ecu" or "tester" the fault follows that party's characters:
// it starts `delay_ms` after the `nth` one from the activation's start on, and
// lasts `ms`. Without, it has the activation's window.
void Sc560002::inject_line_fault(const FaultRecord& fault) {
    const double hz = double(machine_->cfg.tick_hz);
    const common::Effect& effect = fault.effect;
    const auto kind = effect.named_effect<common::LineFaultKind>();
    const uint64_t from = uint64_t(fault.activation.from * hz);
    if (effect.detail.empty()) {
        k_line()->inject(LineFault::window(kind, from, ticks_at(fault.activation.until, hz)));
        return;
    }
    const common::Party party = effect.detail == "ecu" ? common::Party::Ecu : common::Party::Tester;
    const uint64_t delay = uint64_t(effect.arg("delay_ms", 0) * hz / 1000);
    const uint64_t width = uint64_t(effect.arg("ms", 0) * hz / 1000);
    k_line()->inject(
        LineFault::after_character(kind, party, std::max(1, int(effect.arg("nth", 1))), from, delay, width));
}

// Of `size` bytes from `addr`; the activation's count is how many accesses
// fail.
void Sc560002::add_bus_error(const FaultRecord& fault) {
    const double hz = double(machine_->cfg.tick_hz);
    const common::Effect& effect = fault.effect;
    const uint32_t begin = uint32_t(effect.arg("addr", 0));
    machine_->add_bus_error({.begin = begin,
                             .end = begin + uint32_t(std::max(1, int(effect.arg("size", 4)))),
                             .kinds = kinds_of(effect.named_effect<BusErrorAccess>()),
                             .from = uint64_t(fault.activation.from * hz),
                             .until = ticks_at(fault.activation.until, hz),
                             .left = fault.activation.count});
}

}  // namespace sim::sc560002
