// The flash, the error logic, the reset block and the clock on a machine, wired as in the chip, for the tests.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "mcore/assembler.h"
#include "mcore/machine.h"
#include "sc560002/error_logic.h"
#include "sc560002/flash_controller.h"
#include "sc560002/flash_module.h"
#include "sc560002/map.h"
#include "sc560002/memory_upsets.h"
#include "sc560002/misr.h"
#include "sc560002/pll.h"
#include "sc560002/reset_controller.h"
#include "sc560002/test_words.h"

namespace sim::sc560002::test {

namespace psr = mcore::psr;

inline constexpr uint32_t kHandler = 0x1FF0;  // every vector's: it spins
inline constexpr uint32_t kCode = 0x4000;     // where a case's program starts, in low block 1

// Faults as a scenario gives them.
inline common::Activation window(double from, double until) {
    common::Activation when;
    when.from = from;
    when.until = until;
    return when;
}
inline common::Activation once(double at) {
    common::Activation when;
    when.kind = common::Activation::Kind::Once;
    when.from = at;
    return when;
}
inline common::Activation at_pc(uint32_t pc, int count, double from, double until = 1e18) {
    common::Activation when = window(from, until);
    when.kind = common::Activation::Kind::Trigger;
    when.pc = pc;
    when.count = count;
    return when;
}
inline common::FaultRecord fault(const std::string& path, const std::string& effect, const common::Activation& when) {
    common::FaultRecord record{.path = path, .effect = {}, .activation = when};
    record.effect.name = effect;
    return record;
}

struct SystemBench {
    explicit SystemBench(mcore::Engine engine = mcore::Engine::Block,
                         const std::vector<std::pair<uint32_t, std::vector<uint16_t>>>& code = {})
        : machine({.code_size = map::kFlashSize, .engine = engine}) {
        std::vector<uint8_t> rom(map::kFlashSize, 0xFF);
        const auto put = [&rom](uint32_t address, const std::vector<uint16_t>& words) {
            for (const uint16_t word : words) {
                mcore::store_be16(&rom[address], word);
                address += 2;
            }
        };
        for (uint32_t vector = 0; vector < 128; vector++) {
            put(4 * vector, {0, kHandler});
        }
        put(kHandler, {mcore::encode::br(0, 0)});
        put(kCode, {mcore::encode::br(0, 0)});
        for (const auto& [address, words] : code) {
            put(address, words);
        }
        machine.mem.add_rom(map::kFlash, rom, "flash");
        machine.mem.add_ram(map::kRam, map::kRamSize, "ram");
        machine.set_code(rom);

        machine.add(f5, ErrFlags::placement(ErrState::kModuleF5));
        machine.add(d5, ErrFlags::placement(ErrState::kModuleD5));
        machine.add(misr, Misr::placement());
        machine.add(probe, InjectionProbe::placement());
        machine.add(window, FlashTestWords::placement());
        machine.add(defects);
        machine.add(upsets);
        machine.add(reset, ResetController::placement());
        machine.add(flash, FlashController::placement());
        machine.add(pll, Pll::placement());
        machine.add(module_page, {.base = map::kFlashModule, .size = flash_module::kSize});
        wire();
        machine.reset(0);
        machine.cpu.write_psr(psr::kS | psr::kEe);
        machine.set_pc(kCode);
    }

    void wire() {
        const auto update_error_line = [this] { error_line->set(errors->error_out(), machine.now()); };
        for (const auto& flags : {f5, d5}) {
            flags->on_change = update_error_line;
            flags->error_line = error_line;
        }
        defects->on_change = update_error_line;
        window->on_error = [this, update_error_line] {
            update_error_line();
            flash->ecc_event();
        };
        window->set_decoder([this](uint32_t address, uint64_t& value) {
            return flash->ecc_read(address, value) == FlashController::EccRead::Uncorrectable;
        });
        window->set_store([this](uint32_t address, unsigned size, uint32_t value) {
            if (flash->takes_writes()) {
                flash->array_write(address, size, value);
            }
        });
        flash->on_erased = [this](uint32_t base, uint32_t size) {
            if (map::kTestWords - base < size) {
                window->erased();
            }
        };
        machine.mem.set_flash_write_port(flash.get());
        machine.on_reset_request = [this](uint8_t cause) { reset->mcu_reset(cause); };
        pll->on_reset = [this](uint8_t cause) { reset->pulse_reset(cause); };
    }

    uint32_t read(uint32_t address, unsigned size = 4) {
        return machine.mem.read(address, size);
    }
    void write(uint32_t address, uint32_t value, unsigned size = 4) {
        machine.mem.write(address, size, value);
    }
    void run_ticks(uint64_t ticks) {
        machine.run_until(machine.now() + ticks);
    }
    void run_us(double us) {
        run_ticks(uint64_t(us * double(machine.cfg.tick_hz) / 1e6));
    }
    uint64_t bad() const {
        return machine.mem.bad_accesses.count();
    }
    uint64_t bad(mcore::BadAccessKind kind) const {
        return machine.mem.bad_accesses.count(kind);
    }

    mcore::Machine machine;
    std::shared_ptr<ErrState> errors = std::make_shared<ErrState>();
    std::shared_ptr<common::Net<bool>> error_line = std::make_shared<common::Net<bool>>();
    common::FaultList faults;
    std::shared_ptr<ErrFlags> f5 = std::make_shared<ErrFlags>(ErrState::kModuleF5, errors);
    std::shared_ptr<ErrFlags> d5 = std::make_shared<ErrFlags>(ErrState::kModuleD5, errors);
    std::shared_ptr<Misr> misr = std::make_shared<Misr>();
    std::shared_ptr<InjectionProbe> probe = std::make_shared<InjectionProbe>(errors);
    std::shared_ptr<FlashTestWords> window = std::make_shared<FlashTestWords>(errors);
    std::shared_ptr<MemDefects> defects =
        std::make_shared<MemDefects>(errors, common::FaultSite{.list = &faults, .prefix = "soc.ecc"});
    std::shared_ptr<MemoryUpsets> upsets =
        std::make_shared<MemoryUpsets>(common::FaultSite{.list = &faults, .prefix = "soc"});
    std::shared_ptr<ResetController> reset =
        std::make_shared<ResetController>(common::FaultSite{.list = &faults, .prefix = "soc.reset"});
    std::shared_ptr<FlashController> flash = std::make_shared<FlashController>();
    std::shared_ptr<Pll> pll = std::make_shared<Pll>(common::FaultSite{.list = &faults, .prefix = "soc.pll"});
    std::shared_ptr<PlainPage> module_page = flash_module::make();
};

}  // namespace sim::sc560002::test
