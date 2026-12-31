#include "hcs12/machine.h"

#include <algorithm>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "hcs12/recorder.h"

namespace sim::hcs12 {

namespace {
model_gap::Once<1> background_gap;
model_gap::Once<1> stop_gap;
}  // namespace

Machine::Machine(MachineConfig config) : cfg(config) {
}

void Machine::add(std::shared_ptr<common::Timed> device) {
    if (auto* periph = dynamic_cast<Periph*>(device.get())) {
        periph->m = this;
        periphs_.push_back(periph);
    }
    schedule_.add(*device);
    devices_.push_back(std::move(device));
}

common::Timed* Machine::find(std::string_view name) const {
    const auto it = std::ranges::find_if(devices_, [name](const auto& p) { return p->name() == name; });
    return it == devices_.end() ? nullptr : it->get();
}

void Machine::set_ticks_per_cycle(uint32_t ticks) {
    if (ticks == ticks_per_cycle_) {
        return;
    }
    const uint64_t t = now();
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->sync(t);
    }
    base_tick_ = t;
    base_cycles_ = cpu.cycles;
    ticks_per_cycle_ = ticks;
    end_quantum();  // (its cycle budget was at the old rate)
    for (Periph* p : periphs_) {
        p->bus_clock_changed(t);
    }
    SPDLOG_DEBUG("bus clock {} Hz at t={:.6f} s", bus_hz(), common::to_seconds(t, cfg.tick_hz));
}

void Machine::request_reset(ResetCause cause) {
    reset_pending_ = true;
    reset_cause_ = cause;
    end_quantum();
}

void Machine::reset(ResetCause cause) {
    reset_count_++;
    reset_cause_ = cause;
    reset_pending_ = false;
    const uint64_t t = now();
    base_tick_ = t;
    base_cycles_ = cpu.cycles;
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->sync(t);
        p->reset();
    }
    irq_lines_ = 0;
    sleeping_ = false;

    CpuState s;
    s.cycles = cpu.cycles;
    const uint16_t vector = reset_vector(cause);
    s.pc = uint16_t((fetch(vector) << 8) | fetch(uint16_t(vector + 1)));
    cpu = s;
}

void Machine::background(uint16_t pc) {
    model_gap::warn(background_gap, "BGND at ${:04x}: no debugger is attached to the part, so it goes on", pc);
}

// ---------------------------------------------------------------------------------------------- memory

uint8_t Machine::slow_read(uint16_t addr) {
    if (mem.region(addr) != Region::Device) {
        illegal_access(addr, false);
        return 0;
    }
    const MemoryMap::Slot& slot = mem.slot(addr);
    auto& device = static_cast<Periph&>(*slot.device);
    device.sync(now());
    const uint8_t value = device.read(MemoryMap::device_offset(slot, addr));
    after_device_access(device);
    return value;
}

void Machine::slow_write(uint16_t addr, uint8_t value) {
    switch (mem.region(addr)) {
        case Region::Device: {
            const MemoryMap::Slot& slot = mem.slot(addr);
            auto& device = static_cast<Periph&>(*slot.device);
            device.sync(now());
            device.write(MemoryMap::device_offset(slot, addr), value);
            after_device_access(device);
            return;
        }
        case Region::Flash: return;  // (nothing happens: programming is the flash controller's)
        case Region::Unmapped: illegal_access(addr, true); return;
        case Region::Ram: return;
    }
}

void Machine::illegal_access(uint16_t addr, bool write) {
    if (!reset_pending_) {
        SPDLOG_WARN("{} at ${:04x}, where nothing is, by the instruction before ${:04x}: reset", write ? "write" : "read", addr,
                    cpu.pc);
    }
    request_reset(ResetCause::IllegalAddress);
}

uint8_t Machine::peek(uint16_t addr) {
    switch (mem.region(addr)) {
        case Region::Ram: case Region::Flash: return mem.flat.bytes[addr];
        case Region::Device: {
            const MemoryMap::Slot& slot = mem.slot(addr);
            auto& device = static_cast<Periph&>(*slot.device);
            device.sync(now());
            return device.peek(MemoryMap::device_offset(slot, addr));
        }
        case Region::Unmapped: break;
    }
    return 0;
}

void Machine::poke(uint16_t addr, uint8_t value) {
    switch (mem.region(addr)) {
        case Region::Ram: mem.flat.bytes[addr] = value; return;
        case Region::Flash: set_flash(addr, std::span(&value, 1)); return;
        case Region::Device: slow_write(addr, value); return;
        case Region::Unmapped: return;
    }
}

void Machine::set_flash(uint16_t base, std::span<const uint8_t> bytes) {
    const auto to = std::span(mem.flat.bytes).subspan(base, bytes.size());
    if (std::ranges::equal(bytes, to)) {
        return;
    }
    std::ranges::copy(bytes, to.begin());
    if (decode_cache_.uses(base, uint32_t(bytes.size()))) {
        decode_cache_.clear();
        end_quantum();  // (which also takes the JIT out of code that is stale)
    }
}

void Machine::set_flash_present(uint16_t base, uint32_t size, bool present) {
    const Region region = present ? Region::Flash : Region::Unmapped;
    if (mem.region(base) == region) {
        return;
    }
    mem.flat.set_tags(base, size, region);
    decode_cache_.clear();  // (what is translated has the regions it was translated with)
    end_quantum();
}

// ---------------------------------------------------------------------------------------------- watches

void Machine::watch_pc(uint32_t pc, bool on) {
    pc &= 0xFFFF;
    uint64_t& word = pc_watch_[pc >> 6];
    const uint64_t bit = uint64_t{1} << (pc & 63);
    const bool was = (word & bit) != 0;
    if (on != was) {
        word ^= bit;
        pc_watch_count_ += on ? 1 : -1;
    }
}

void Machine::check_data_watch(uint16_t addr, uint8_t value, bool write) {
    if (data_watches_.accessed(addr, value, write)) {
        request_break();
    }
}

// ---------------------------------------------------------------------------------------------- the run loop

Stop Machine::run_engine() {
    if (recorder_ != nullptr) {
        return run_recorded(cpu, *this, decode_cache_, *recorder_);
    }
    switch (cfg.engine) {
        case CpuEngine::Interpreter: return interpret(cpu, *this);
        case CpuEngine::Jit:
            // watches see every instruction and access: the Block engine runs while any is set
            if (jit::host_supported() && pc_watch_count_ == 0 && data_watches_.empty()) {
                if (!jit_) {
                    jit_ = std::make_unique<jit::JitCache>(decode_cache_);
                }
                return jit::run_jit(cpu, *this, decode_cache_, *jit_);
            }
            if (!jit::host_supported() && !std::exchange(jit_fallback_warned_, true)) {
                SPDLOG_WARN("no hcs12 JIT for this host: running the block engine");
            }
            [[fallthrough]];
        case CpuEngine::Block: return run_blocks(cpu, *this, decode_cache_);
    }
    return Stop{StopKind::Limit, cpu.pc, 0};
}

Stop Machine::run_until(uint64_t until) {
    break_requested_ = false;

    while (now() < until) {
        if (exit_requested_.load(std::memory_order_relaxed)) {
            return Stop{StopKind::Exit, cpu.pc, 0};
        }
        if (reset_pending_) {
            reset(reset_cause_);
        }

        const uint64_t t = now();
        const uint64_t next_event = schedule_.sync_due(t);
        if (reset_pending_) {  // (the COP ran out)
            continue;
        }
        if (sleeping_ && irq_lines_ != 0 && !cpu.flag(ccr::kI)) {
            sleeping_ = false;
        }

        const uint64_t end = std::min({until, next_event, t + cfg.max_quantum_ticks});
        if (sleeping_) {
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
            case StopKind::StopMode:
                model_gap::warn(stop_gap, "STOP at ${:04x}: the clocks go on here, as in WAI", stop.pc);
                sleeping_ = true;
                break;
            case StopKind::Sleep: sleeping_ = true; break;
            case StopKind::Watch: return stop;
            case StopKind::Limit: break;
            case StopKind::Illegal: case StopKind::Yield: case StopKind::Checkstop: case StopKind::None: case StopKind::Break:
            case StopKind::Exit:
                break;  // (this core has none of them)
        }
        if (std::exchange(break_requested_, false)) {
            return Stop{StopKind::Break, cpu.pc, 0};
        }
    }

    if (reset_pending_) {
        reset(reset_cause_);
    }
    schedule_.sync_due(now());
    return Stop{StopKind::Limit, cpu.pc, 0};
}

// ---------------------------------------------------------------------------------------------- snapshots

Machine::Snapshot Machine::snapshot() const {
    Snapshot s;
    s.cpu = cpu;
    s.memory.assign(mem.flat.bytes.begin(), mem.flat.bytes.end());
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->save(s.devices);
    }
    s.base_tick = base_tick_;
    s.base_cycles = base_cycles_;
    s.ticks_per_cycle = ticks_per_cycle_;
    s.irq_lines = irq_lines_;
    s.sleeping = sleeping_;
    return s;
}

void Machine::restore(const Snapshot& s) {
    cpu = s.cpu;
    std::ranges::copy(s.memory, mem.flat.bytes.begin());
    const uint8_t* in = s.devices.data();
    for (const std::shared_ptr<common::Timed>& p : devices_) {
        p->load(in);
    }
    base_tick_ = s.base_tick;
    base_cycles_ = s.base_cycles;
    ticks_per_cycle_ = s.ticks_per_cycle;
    irq_lines_ = s.irq_lines;
    sleeping_ = s.sleeping;
    reset_pending_ = false;
    decode_cache_.clear();
}

}  // namespace sim::hcs12
