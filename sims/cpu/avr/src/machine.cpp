#include "avr/machine.h"

#include <algorithm>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "avr/jit.h"

namespace sim::avr {

Machine::Machine(MachineConfig config) : cfg(config) {
    if (kSramBase + cfg.sram_size > 0x10000) {
        throw std::invalid_argument("avr: the SRAM does not fit the data space");
    }
    core_->sram_size = cfg.sram_size;
    core_->flash.fill(0xFFFF);
    // the registers and the core's own I/O registers are the bytes themselves; every other I/O address is unmodelled
    // until something is mapped there
    core_->read_access.fill(Access::Device);
    core_->write_access.fill(Access::Device);
    for (const RegisterRange& r : kMachineRegisters) {
        for (uint32_t a = r.first; a <= r.last; a++) {
            core_->read_access.at(a) = r.on_read;
            core_->write_access.at(a) = r.on_write;
        }
    }
}

Machine::~Machine() = default;

void Machine::add(std::shared_ptr<Device> device) {
    device->attach(*this);
    add_timed(std::move(device));
}

void Machine::add_timed(std::shared_ptr<common::Timed> device) {
    schedule_.add(*device);
    devices_.push_back(std::move(device));
}

void Machine::map(uint32_t base, std::span<const RegisterRange> registers, Device& device) {
    for (const RegisterRange& r : registers) {
        const bool storage = r.on_read == Access::Plain && r.on_write == Access::Plain;
        for (uint32_t a = base + r.first; a <= base + r.last; a++) {
            // untouched, an address asks a device and has none
            const bool taken = a >= 0x100 || owner_[a] != nullptr || core_->read_access[a] != Access::Device ||
                               core_->write_access[a] != Access::Device;
            if (taken) {
                throw std::logic_error(fmt::format("avr: register 0x{:02X} mapped twice, or not an I/O register", a));
            }
            owner_[a] = storage ? nullptr : &device;
            core_->read_access[a] = r.on_read;
            core_->write_access[a] = r.on_write;
        }
    }
}

void Machine::map_vector(unsigned vector, Device& device) {
    vector_owner_.at(vector) = &device;
}

void Machine::load_flash(std::span<const uint8_t> image) {
    if (image.size() > kFlashWords * 2) {
        throw std::invalid_argument(fmt::format("avr: a {} byte image does not fit the flash", image.size()));
    }
    core_->flash.fill(0xFFFF);
    for (size_t k = 0; k < image.size(); k++) {
        uint16_t& word = core_->flash[k / 2];
        word = (k & 1) ? uint16_t((word & 0x00FF) | (image[k] << 8)) : uint16_t((word & 0xFF00) | image[k]);
    }
    decode_cache_.clear();
    if (jit_) {
        jit_->reset();
    }
}

void Machine::reset() {
    reset_count_++;
    for (const auto& device : devices_) {
        device->sync(now());
    }
    CpuState& s = cpu();
    // the I/O registers go to 0 and each device then sets its own; the SRAM and r0-r31 keep what they held
    std::fill(s.data.begin() + 0x20, s.data.begin() + 0x100, uint8_t{0});
    core_->irq_lines = 0;
    core_->write_gate.fill(0);
    core_->quiet_bits = {};
    s.set_word(kSpl, uint16_t(kSramBase + cfg.sram_size - 1));
    s.pc = reset_pc_;
    s.irq_inhibit = false;
    s.skip_watch_pc = -1;
    s.wdr_at = s.cycles;
    sleeping_ = false;
    sleep_enabled_ = false;
    vector_base_ = 0;
    for (const auto& device : devices_) {
        device->reset();
    }
    if (on_reset) {
        on_reset();
    }
}

// ---------------------------------------------------------------------------------------------- accesses

uint8_t Machine::read_slow(uint16_t address) {
    if (address >= 0x100) {
        if (on_unmodelled) {
            on_unmodelled(address, false, 0);
        }
        return 0;
    }
    Device* const device = owner_[address];
    if (device == nullptr) {
        if (on_unmodelled) {
            on_unmodelled(address, false, 0);
        }
        return core_->s.data[address];
    }
    device->sync(now());
    const uint8_t value = device->read(address);
    after_access(*device);
    return value;
}

void Machine::write_slow(uint16_t address, uint8_t value) {
    if (address >= 0x100) {
        if (on_unmodelled) {
            on_unmodelled(address, true, value);
        }
        return;
    }
    switch (core_->write_access[address]) {
        case Access::Sreg: {
            CpuState& s = core_->s;
            if ((value & sreg::kI) && !s.flag(sreg::kI)) {
                s.irq_inhibit = true;
            }
            s.data[address] = value;
            return;
        }
        case Access::Gated:
            if (((core_->s.data[address] ^ value) & core_->write_gate[address]) == 0) {
                core_->s.data[address] = value;
                return;
            }
            break;
        case Access::Plain:
        case Access::Device:
            break;
    }
    Device* const device = owner_[address];
    if (device == nullptr) {
        if (on_unmodelled) {
            on_unmodelled(address, true, value);
        }
        core_->s.data[address] = value;
        return;
    }
    device->sync(now());
    device->write(address, value);
    after_access(*device);
}

void Machine::write_bit(uint16_t address, uint8_t bit, bool set) {
    if (core_->write_access[address] == Access::Device && owner_[address] != nullptr) {
        Device& device = *owner_[address];
        if (device.timing() == common::Timing::Passive) {
            device.write_bit(address, bit, set);  // no events to bring up to date or to move
        } else {
            device.sync(now());
            device.write_bit(address, bit, set);
            after_access(device);
        }
        if (!data_watches_.empty()) {
            check_data_watch(address, core_->s.data[address], true);
        }
        return;
    }
    const uint8_t old = core_->s.data[address];
    write(address, uint8_t(set ? old | (1u << bit) : old & ~(1u << bit)));
}

void Machine::after_access(const Device& device) {
    if (device.next_event() < quantum_end_) {
        end_quantum();
    }
}

void Machine::acknowledge(unsigned vector) {
    if (Device* const device = vector_owner_[vector & 31]) {
        device->sync(now());
        device->acknowledge(vector);
        after_access(*device);
    }
}

uint8_t Machine::peek(uint16_t address) {
    if (address < 0x100 && owner_[address] != nullptr) {
        owner_[address]->sync(now());
        return owner_[address]->peek(address);
    }
    return core_->s.data[address];
}

void Machine::poke(uint16_t address, uint8_t value) {
    if (core_->sram(address) || address < 0x100) {
        write(address, value);
    }
}

// ---------------------------------------------------------------------------------------------- watches

void Machine::watch_pc(uint32_t pc, bool on) {
    pc &= kPcMask;
    if (pc_watch_[pc] != on) {
        pc_watch_[pc] = on;
        pc_watch_count_ += on ? 1 : -1;
    }
}

void Machine::clear_pc_watches() {
    pc_watch_.assign(kFlashWords, false);
    pc_watch_count_ = 0;
}

int Machine::add_data_watch(DataWatch watch) {
    return data_watches_.add(std::move(watch));
}

void Machine::remove_data_watch(int id) {
    data_watches_.remove(id);
}

void Machine::check_data_watch(uint16_t address, uint8_t value, bool write) {
    if (data_watches_.accessed(address, value, write)) {
        request_break();
    }
}

// ---------------------------------------------------------------------------------------------- running

Stop Machine::run_engine() {
    switch (cfg.engine) {
        case Engine::Interpreter:
            return interpret(*core_, *this);
        case Engine::Jit:
            if (kHostHasJit && pc_watch_count_ == 0 && data_watches_.empty()) {
                if (!jit_) {
                    jit_ = std::make_unique<jit::JitEngine>(*core_, decode_cache_);
                    jit_->set_threshold(cfg.jit_threshold);
                }
                return jit::run_jit(*core_, *this, *jit_);
            }
            [[fallthrough]];
        case Engine::Block:
            return run_blocks(*core_, *this, decode_cache_);
    }
    return Stop{StopKind::Limit, uint16_t(cpu().pc)};
}

Stop Machine::run_until(uint64_t until) {
    CpuState& s = cpu();
    break_requested_ = false;

    while (s.cycles < until) {
        if (exit_requested_.load(std::memory_order_relaxed)) {
            return Stop{StopKind::Exit, uint16_t(s.pc)};
        }
        if (reset_pending_) {
            reset_pending_ = false;
            reset();
        }
        schedule_.sync_due(s.cycles);
        if (reset_pending_) {
            continue;  // the watchdog
        }

        const uint64_t end = std::min({until, schedule_.earliest(), s.cycles + cfg.max_quantum});
        if (sleeping_) {
            if (!core_->irq_ready()) {
                s.cycles = std::max(end, s.cycles + 1);
                continue;
            }
            sleeping_ = false;
            s.cycles += 4;  // the wake-up, before the interrupt's own four
        }

        quantum_end_ = end;
        core_->limit = end;
        const Stop stop = run_engine();
        quantum_end_ = 0;

        switch (stop.kind) {
            case StopKind::Sleep:
                sleeping_ = true;
                break;
            case StopKind::Illegal:
            case StopKind::Watch:
                return stop;
            case StopKind::Limit:
            case StopKind::StopMode:
            case StopKind::Yield:
            case StopKind::Checkstop:
            case StopKind::None:
            case StopKind::Break:
            case StopKind::Exit:
                break;
        }
        if (break_requested_) {
            break_requested_ = false;
            return Stop{StopKind::Break, uint16_t(s.pc)};
        }
    }

    if (reset_pending_) {
        reset_pending_ = false;
        reset();
    }
    schedule_.sync_due(s.cycles);
    return Stop{StopKind::Limit, uint16_t(s.pc)};
}

// ---------------------------------------------------------------------------------------------- snapshots

Machine::Snapshot Machine::snapshot() const {
    Snapshot out;
    out.cpu = cpu();
    for (const auto& device : devices_) {
        device->save(out.devices);
    }
    out.irq_lines = core_->irq_lines;
    out.vector_base = vector_base_;
    out.sleep_enabled = sleep_enabled_;
    out.sleeping = sleeping_;
    return out;
}

void Machine::restore(const Snapshot& in) {
    cpu() = in.cpu;
    core_->irq_lines = in.irq_lines;
    vector_base_ = in.vector_base;
    sleep_enabled_ = in.sleep_enabled;
    sleeping_ = in.sleeping;
    reset_pending_ = false;
    core_->write_gate.fill(0);
    core_->quiet_bits = {};
    const uint8_t* p = in.devices.data();
    for (const auto& device : devices_) {
        device->load(p);  // a device with a gate or quiet bits sets them again
    }
}

}  // namespace sim::avr
