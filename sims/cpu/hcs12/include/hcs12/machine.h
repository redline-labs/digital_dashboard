// The machine: the CPU, the address space, the devices and time, as one environment for the engines.
//
// Time is ticks of tick_hz, a common multiple of every clock the part derives; the core counts bus cycles and now()
// converts. The run loop runs the CPU in quanta up to the earliest device event (no event queue: each Timed device
// reports next_event()). A device access that moves an event earlier ends the quantum after that instruction. At a
// quantum's end every due device is synced, Input devices first (common::Schedule). A run cut into run_until() calls
// anywhere equals one uncut run.
//
// Interrupt source n has the vector at base + $FE - 2n, so a lower number is a higher priority.
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "common/irq_line.h"
#include "common/time.h"
#include "common/timed.h"
#include "hcs12/block_engine.h"
#include "hcs12/cpu.h"
#include "hcs12/cpu_state.h"
#include "hcs12/engines.h"
#include "hcs12/jit/jit_engine.h"
#include "hcs12/memmap.h"
#include "hcs12/periph.h"

namespace sim::hcs12 {

class Recorder;

struct MachineConfig {
    uint64_t tick_hz = 64'000'000;
    CpuEngine engine = kDefaultCpuEngine;
    // the longest quantum, in ticks (1 ms): bounds the latency of request_exit() and of the stimulus
    uint64_t max_quantum_ticks = 64'000;
};

// Why the machine reset. Those above ClockMonitor have the reset vector.
enum class ResetCause : uint8_t { Cop, ClockMonitor, PowerOn, Pin, LowVoltage, IllegalAddress };

constexpr uint16_t reset_vector(ResetCause cause) {
    switch (cause) {
        case ResetCause::Cop: return 0xFFFA;
        case ResetCause::ClockMonitor: return 0xFFFC;
        case ResetCause::PowerOn: case ResetCause::Pin: case ResetCause::LowVoltage: case ResetCause::IllegalAddress: break;
    }
    return 0xFFFE;
}

inline constexpr int kIrqSources = 64;

class Machine final : public common::IrqSink {
   public:
    explicit Machine(MachineConfig config = {});

    MachineConfig cfg;
    MemoryMap mem;
    CpuState cpu;

    // ------------------------------------------------------------------ composition
    // Devices are added in order: the order of snapshots and of events due on the same tick. A Periph is given the
    // machine (Periph::m).
    void add(std::shared_ptr<common::Timed> device);

    template <class T>
    T* find() const {
        for (const std::shared_ptr<common::Timed>& p : devices_) {
            if (T* t = dynamic_cast<T*>(p.get())) {
                return t;
            }
        }
        return nullptr;
    }
    common::Timed* find(std::string_view name) const;

    const std::vector<std::shared_ptr<common::Timed>>& devices() const {
        return devices_;
    }

    // The SoC's page register (CALL, RTC) and the page the vectors are in.
    std::function<uint8_t()> read_page;
    std::function<void(uint8_t)> write_page;
    std::function<uint16_t()> read_vector_base;

    // ------------------------------------------------------------------ time
    uint64_t now() const {
        return base_tick_ + (cpu.cycles - base_cycles_) * ticks_per_cycle_;
    }
    double seconds() const {
        return common::to_seconds(now(), cfg.tick_hz);
    }
    uint64_t hz() const {
        return cfg.tick_hz;
    }
    uint32_t ticks_per_cycle() const {
        return ticks_per_cycle_;
    }
    uint64_t bus_hz() const {
        return cfg.tick_hz / ticks_per_cycle_;
    }
    // The bus clock changed: every device is synced at the old rate, then told.
    void set_ticks_per_cycle(uint32_t ticks);

    bool sleeping() const {
        return sleeping_;
    }

    // ------------------------------------------------------------------ running
    // Runs until now() >= until (ticks), a watch or a requested exit. Returns StopKind::Limit when the time was reached.
    Stop run_until(uint64_t until);

    // Ask the run to end at the next quantum (any thread).
    void request_exit() {
        exit_requested_.store(true, std::memory_order_relaxed);
    }
    void clear_exit() {
        exit_requested_.store(false, std::memory_order_relaxed);
    }
    // A device's next event moved, by an access to it or otherwise: if it falls inside the quantum, the quantum ends there
    // (after this instruction, if it is due already).
    void reschedule(uint64_t event) {
        if (event < quantum_end_) {
            quantum_end_ = event;
            const uint64_t t = now();
            limit_cycles_ = std::min(limit_cycles_, cpu.cycles + (event > t ? (event - t + ticks_per_cycle_ - 1) / ticks_per_cycle_ : 0));
        }
    }
    // Stop the run after the current instruction (from a device or hook on the machine's thread).
    void request_break() {
        break_requested_ = true;
        end_quantum();
    }
    // A reset at the end of the current instruction.
    void request_reset(ResetCause cause);
    void reset(ResetCause cause);
    uint64_t reset_count() const {
        return reset_count_;
    }
    ResetCause last_reset() const {
        return reset_cause_;
    }

    // ------------------------------------------------------------------ debugging
    void watch_pc(uint32_t pc, bool on);
    // The next run passes a watch at `pc` once.
    void skip_pc_once(uint32_t pc) {
        cpu.skip_watch_pc = int32_t(pc);
    }

    using DataWatch = common::DataWatch;
    int add_data_watch(DataWatch watch) {
        return data_watches_.add(std::move(watch));
    }
    void remove_data_watch(int id) {
        data_watches_.remove(id);
    }

    // Tells `recorder` what the program does from now on (hcs12/recorder.h); null: nobody.
    void record(Recorder* recorder) {
        recorder_ = recorder;
    }
    const Recorder* recorder() const {
        return recorder_;
    }

    // Memory as the debugger sees it: device registers through peek() (no side effects).
    uint8_t peek(uint16_t addr);
    // A debugger write: RAM and flash as the CPU sees them now, devices through their write.
    void poke(uint16_t addr, uint8_t value);

    // Flash as the CPU sees it changes from `base` on: a page was turned, or a sector programmed.
    void set_flash(uint16_t base, std::span<const uint8_t> bytes);
    // Flash comes into a window, or goes from it: nothing is there on a page the part does not have.
    void set_flash_present(uint16_t base, uint32_t size, bool present);

    // ------------------------------------------------------------------ snapshots
    struct Snapshot {
        CpuState cpu;
        std::vector<uint8_t> memory;
        std::vector<uint8_t> devices;
        uint64_t base_tick = 0;
        uint64_t base_cycles = 0;
        uint32_t ticks_per_cycle = 1;
        uint64_t irq_lines = 0;
        bool sleeping = false;
    };
    Snapshot snapshot() const;
    void restore(const Snapshot& snapshot);

    // ------------------------------------------------------------------ the engines' environment (hcs12/cpu.h)
    [[gnu::always_inline]] uint8_t fetch(uint16_t addr) const {
        return mem.region(addr) <= Region::Flash ? mem.flat.bytes[addr] : 0;
    }
    [[gnu::always_inline]] uint8_t read(uint16_t addr) {
        const uint8_t value = mem.region(addr) <= Region::Flash ? mem.flat.bytes[addr] : slow_read(addr);
        if (!data_watches_.empty()) {
            check_data_watch(addr, value, false);
        }
        return value;
    }
    [[gnu::always_inline]] void write(uint16_t addr, uint8_t value) {
        if (mem.region(addr) == Region::Ram) {
            mem.flat.bytes[addr] = value;
        } else {
            slow_write(addr, value);
        }
        if (!data_watches_.empty()) {
            check_data_watch(addr, value, true);
        }
    }
    uint8_t* ram(uint16_t at, unsigned size) {
        return data_watches_.empty() && mem.flat.is_ram(at, size) ? &mem.flat.bytes[at] : nullptr;
    }
    uint64_t cycle_limit() const {
        return limit_cycles_;
    }
    bool irq_pending() const {
        return irq_lines_ != 0;
    }
    const uint64_t* irq_lines_at() const {
        return &irq_lines_;
    }
    uint16_t irq_vector() const {
        return uint16_t(vector_base() | (0xFE - 2 * std::countr_zero(irq_lines_)));
    }
    uint16_t vector_base() const {
        return read_vector_base ? read_vector_base() : uint16_t{0xFF00};
    }
    uint8_t page() const {
        return read_page ? read_page() : uint8_t{0};
    }
    void set_page(uint8_t page) {
        if (write_page) {
            write_page(page);
        }
    }
    void background(uint16_t pc);
    bool watching() const {
        return pc_watch_count_ != 0;
    }
    bool pc_watched(uint16_t pc) const {
        return (pc_watch_[pc >> 6] >> (pc & 63)) & 1;
    }
    FlatMemory& memory() {
        return mem.flat;
    }

    // IrqSink: a device's line
    void set_line(int source, bool on) override {
        const uint64_t bit = uint64_t{1} << source;
        irq_lines_ = on ? (irq_lines_ | bit) : (irq_lines_ & ~bit);
    }
    uint64_t irq_lines() const {
        return irq_lines_;
    }

    DecodeCache& decode_cache() {
        return decode_cache_;
    }
    // the JIT's code (null until the Jit engine first runs)
    jit::JitCache* jit() const {
        return jit_.get();
    }

   private:
    void end_quantum() {
        limit_cycles_ = std::min(limit_cycles_, cpu.cycles);
    }
    uint8_t slow_read(uint16_t addr);
    void slow_write(uint16_t addr, uint8_t value);
    void after_device_access(const Periph& device) {
        reschedule(device.next_event());
    }
    void illegal_access(uint16_t addr, bool write);
    void check_data_watch(uint16_t addr, uint8_t value, bool write);
    Stop run_engine();

    std::vector<std::shared_ptr<common::Timed>> devices_;
    std::vector<Periph*> periphs_;  // the devices with a register window, for the clock's notifications
    common::Schedule schedule_;

    uint64_t base_tick_ = 0;
    uint64_t base_cycles_ = 0;
    uint32_t ticks_per_cycle_ = 1;
    uint64_t limit_cycles_ = 0;
    uint64_t quantum_end_ = kNever;

    uint64_t irq_lines_ = 0;
    bool sleeping_ = false;

    std::atomic<bool> exit_requested_{false};
    bool break_requested_ = false;
    bool reset_pending_ = false;
    ResetCause reset_cause_ = ResetCause::PowerOn;
    uint64_t reset_count_ = 0;

    std::vector<uint64_t> pc_watch_ = std::vector<uint64_t>(1024, 0);
    int pc_watch_count_ = 0;
    common::DataWatches data_watches_;
    Recorder* recorder_ = nullptr;

    DecodeCache decode_cache_;
    std::unique_ptr<jit::JitCache> jit_;
    bool jit_fallback_warned_ = false;
};

}  // namespace sim::hcs12
