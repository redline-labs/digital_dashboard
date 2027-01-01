#include "hc08/machine.h"

#include <algorithm>
#include <cstring>

#include <spdlog/spdlog.h>

#include "common/snapshot_io.h"
#include "common/time.h"

namespace sim::hc08 {

Machine::Machine(MachineConfig config) : cfg(config) {
    decode_cache_.on_drop = [this](unsigned page) {
        if (jit_) {
            jit_->drop_page(page);
        }
    };
}

void Machine::add(std::shared_ptr<common::Timed> device) {
    if (auto* periph = dynamic_cast<Periph*>(device.get())) {
        periph->m = this;
        periphs_.push_back(periph);
    }
    schedule_.add(*device);
    devices_.push_back(std::move(device));
}

void Machine::map(uint16_t base, uint32_t size, Periph& device, uint16_t offset) {
    mem.add_device(base, size, &device, offset);
}

common::Timed* Machine::find(std::string_view name) const {
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        if (p->name() == name) {
            return p.get();
        }
    }
    return nullptr;
}

void Machine::set_bus_hz(uint64_t hz) {
    const uint32_t tpc = uint32_t(std::max<uint64_t>(1, cfg.tick_hz / hz));
    if (tpc == ticks_per_cycle_) {
        return;
    }

    const uint64_t t = now();
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->sync(t);
    }

    base_tick_ = t;
    base_cycles_ = cpu.cycles;
    ticks_per_cycle_ = tpc;
    limit_cycles_ = std::min(limit_cycles_, cpu.cycles);  // end the quantum: its cycle budget was at the old rate

    for (Periph* p : periphs_) {
        p->bus_clock_changed(t);
    }

    SPDLOG_INFO("bus clock {} Hz ({} ticks per cycle) at t={:.6f} s", hz, tpc, common::to_seconds(t, cfg.tick_hz));
}

void Machine::set_line(int source, bool on) {
    const uint32_t bit = 1u << source;
    irq_lines_ = on ? (irq_lines_ | bit) : (irq_lines_ & ~bit);
}

void Machine::request_reset(ResetCause cause) {
    reset_pending_ = true;
    reset_cause_ = cause;
    limit_cycles_ = cpu.cycles;
}

void Machine::reset(ResetCause cause) {
    reset_count_++;
    reset_cause_ = cause;
    const uint64_t t = now();
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->sync(t);
        p->reset();
    }

    irq_lines_ = 0;
    mode_ = CpuMode::Run;
    cpu.a = 0;
    cpu.hx = 0;
    cpu.sp = 0x00FF;
    cpu.ccr = ccr::kOnes | ccr::kI;
    cpu.irq_inhibit = false;
    cpu.skip_watch_pc = -1;
    const size_t vector = size_t{swi_vector_} + 2;
    cpu.pc = uint16_t((uint16_t(mem.bytes[vector]) << 8) | mem.bytes[vector + 1]);
    base_tick_ = t;
    base_cycles_ = cpu.cycles;

    if (on_reset) {
        on_reset(*this, cause);
    }
}

void Machine::hide_flash(bool on, uint8_t value) {
    hidden_value_ = value;
    if (on == flash_hidden_) {
        return;
    }
    flash_hidden_ = on;
    mem.hide_flash(on);
    decode_cache_.clear();
}

void Machine::flash_changed(uint16_t addr, uint32_t size) {
    for (uint32_t k = 0; k < size; k += 0x100) {
        decode_cache_.invalidate(uint16_t(addr + k));
    }
    decode_cache_.invalidate(uint16_t(addr + size - 1));
    limit_cycles_ = std::min(limit_cycles_, cpu.cycles);
}

// ---------------------------------------------------------------------------------------------- device accesses

uint8_t Machine::device_read(uint16_t addr) {
    Periph& device = static_cast<Periph&>(*mem.slot(addr).device);
    device.sync(now());
    const uint8_t value = device.read(mem.device_offset(addr));
    after_device_access(device);
    return value;
}

void Machine::device_write(uint16_t addr, uint8_t value) {
    Periph& device = static_cast<Periph&>(*mem.slot(addr).device);
    device.sync(now());
    device.write(mem.device_offset(addr), value);
    after_device_access(device);
}

void Machine::after_device_access(Periph& device) {
    // an event moved before the quantum's end: end the quantum after this instruction, so it is processed on time
    if (device.next_event() < quantum_end_) {
        limit_cycles_ = std::min(limit_cycles_, cpu.cycles);
    }
}

uint8_t Machine::peek(uint16_t addr) {
    if (mem.region(addr) == Region::Device) {
        Periph& device = static_cast<Periph&>(*mem.slot(addr).device);
        device.sync(now());
        return device.peek(mem.device_offset(addr));
    }
    return mem.bytes[addr];
}

void Machine::poke(uint16_t addr, uint8_t value) {
    const Region region = mem.region(addr);
    if (region == Region::Device) {
        device_write(addr, value);
        return;
    }

    mem.bytes[addr] = value;
    if (decode_cache_.has_code(addr)) {
        decode_cache_.invalidate(addr);
    }
}

// ---------------------------------------------------------------------------------------------- watches

void Machine::watch_pc(uint32_t pc, bool on) {
    pc &= 0xFFFF;
    uint64_t& word = pc_watch_[pc >> 6];
    const uint64_t bit = uint64_t(1) << (pc & 63);
    const bool was = (word & bit) != 0;

    if (on && !was) {
        word |= bit;
        pc_watch_count_++;
    } else if (!on && was) {
        word &= ~bit;
        pc_watch_count_--;
    }
}

void Machine::clear_pc_watches() {
    std::fill(pc_watch_.begin(), pc_watch_.end(), 0);
    pc_watch_count_ = 0;
}

int Machine::add_data_watch(DataWatch watch) {
    return data_watches_.add(std::move(watch));
}

void Machine::remove_data_watch(int id) {
    data_watches_.remove(id);
}

void Machine::check_data_watch(uint16_t addr, uint8_t value, bool write) {
    if (data_watches_.accessed(addr, value, write)) {
        request_break();
    }
}

// ---------------------------------------------------------------------------------------------- the run loop

Stop Machine::run_engine() {
    switch (cfg.engine) {
        case CpuEngine::Interpreter:
            return interpret(cpu, *this);
        case CpuEngine::Jit:
            // watches see every instruction and access: the Block engine runs while any is set (as in mk60e5)
            if (jit::host_supported() && pc_watch_count_ == 0 && data_watches_.empty()) {
                if (!jit_) {
                    jit_ = std::make_unique<jit::JitCache>();
                }
                return jit::run_jit(cpu, *this, decode_cache_, *jit_);
            }
            if (!jit::host_supported() && !jit_fallback_warned_) {
                jit_fallback_warned_ = true;
                SPDLOG_WARN("no JIT assembler for this host: running the block engine");
            }
            [[fallthrough]];
        case CpuEngine::Block:
            return run_blocks(cpu, *this, decode_cache_);
    }
    return Stop{StopKind::Limit, cpu.pc, 0};
}

void Machine::enter_mode(CpuMode mode) {
    const uint64_t t = now();
    const bool was_stop = mode_ == CpuMode::Stop;
    const bool is_stop = mode == CpuMode::Stop;
    mode_ = mode;

    if (was_stop != is_stop) {
        // every device catches up (the board, the stimulus too); those with a register window are told
        for (const std::shared_ptr<common::Timed>& device : devices_) {
            device->sync(t);
            if (auto* p = dynamic_cast<Periph*>(device.get())) {
                p->stop_mode(is_stop, t);
            }
        }
    }
}

Stop Machine::run_until(uint64_t until) {
    break_requested_ = false;

    while (now() < until) {
        if (exit_requested_.load(std::memory_order_relaxed)) {
            return Stop{StopKind::Exit, cpu.pc, 0};
        }

        if (reset_pending_) {
            reset_pending_ = false;
            reset(reset_cause_);
        }

        const uint64_t t = now();
        schedule_.sync_due(t);

        // a sleeping CPU wakes on an interrupt it can see
        if (mode_ == CpuMode::Wait || mode_ == CpuMode::Stop) {
            const uint32_t wake = mode_ == CpuMode::Stop ? (irq_lines_ & irq::kStopWakeMask) : irq_lines_;
            if (wake != 0) {
                enter_mode(CpuMode::Run);
            }
        }

        const uint64_t end = std::min({until, schedule_.earliest(), t + cfg.max_quantum_ticks});

        if (mode_ != CpuMode::Run) {
            if (break_requested_) {  // a data watch on what the ROM's model did
                break_requested_ = false;
                return Stop{StopKind::Break, cpu.pc, 0};
            }
            // nothing runs: time jumps to the next event
            base_tick_ = std::max(end, t + 1);
            base_cycles_ = cpu.cycles;
            continue;
        }

        quantum_end_ = end;
        base_tick_ = t;
        base_cycles_ = cpu.cycles;
        limit_cycles_ = cpu.cycles + std::max<uint64_t>(1, (end - t + ticks_per_cycle_ - 1) / ticks_per_cycle_);

        const Stop stop = run_engine();
        quantum_end_ = kNever;

        switch (stop.kind) {
            case StopKind::Sleep:
                enter_mode(CpuMode::Wait);
                break;
            case StopKind::StopMode:
                enter_mode(CpuMode::Stop);
                break;
            case StopKind::Illegal:
                if (mem.region(uint16_t(stop.pc)) == Region::Rom && rom_entered && rom_entered(uint16_t(stop.pc))) {
                    enter_mode(CpuMode::Held);
                    break;
                }
                if (mem.region(uint16_t(stop.pc)) == Region::Hidden) {
                    SPDLOG_WARN("the program went to ${:04x}, in flash the chip's security hides: reset (ILAD)", stop.pc);
                    request_reset(ResetCause::IllegalAddress);
                    break;
                }
                SPDLOG_WARN("illegal opcode ${:04x} at pc=${:04x}: reset (ILOP)", stop.detail, stop.pc);
                request_reset(ResetCause::IllegalOpcode);
                break;
            case StopKind::Watch:
                return stop;
            case StopKind::Limit:
                if (break_requested_) {
                    break_requested_ = false;
                    return Stop{StopKind::Break, cpu.pc, 0};
                }
                break;
            case StopKind::Yield:
            case StopKind::Checkstop:
            case StopKind::None:
            case StopKind::Break:
            case StopKind::Exit:
                break;
        }
    }

    if (reset_pending_) {
        reset_pending_ = false;
        reset(reset_cause_);
    }
    schedule_.sync_due(now());
    return Stop{StopKind::Limit, cpu.pc, 0};
}

// ---------------------------------------------------------------------------------------------- snapshots

Machine::Snapshot Machine::snapshot() const {
    Snapshot s;
    s.cpu = cpu;
    s.memory.assign(mem.bytes.begin(), mem.bytes.end());
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->save(s.devices);
    }
    s.base_tick = base_tick_;
    s.base_cycles = base_cycles_;
    s.ticks_per_cycle = ticks_per_cycle_;
    s.irq_lines = irq_lines_;
    s.mode = mode_;
    return s;
}

void Machine::restore(const Snapshot& s) {
    cpu = s.cpu;
    std::memcpy(mem.bytes.data(), s.memory.data(), mem.bytes.size());
    const uint8_t* in = s.devices.data();
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->load(in);
    }
    base_tick_ = s.base_tick;
    base_cycles_ = s.base_cycles;
    ticks_per_cycle_ = s.ticks_per_cycle;
    irq_lines_ = s.irq_lines;
    mode_ = s.mode;
    decode_cache_.clear();
}

}  // namespace sim::hc08
