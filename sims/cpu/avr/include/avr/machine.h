// The machine: the core, the devices behind its I/O registers, and time.
//
// Time is CPU cycles since power-on, and there is no other clock: the parts modelled run their peripherals from the CPU
// clock. The run loop runs the core in quanta up to the earliest device event (each Timed device reports next_event());
// a device access that moves an event earlier, or raises an interrupt, ends the quantum after that instruction. A run
// cut into run_until() calls anywhere equals one uncut run.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "avr/core.h"
#include "avr/cpu.h"
#include "avr/engines.h"
#include "common/time.h"
#include "common/timed.h"

namespace sim::avr {

namespace jit {
class JitEngine;
}

class Machine;

// A peripheral: a Timed device with registers in the data space. Its registers' bytes live in the core's `data`, where
// a Plain access reads and writes them without the device hearing of it; claim() says which accesses it does hear of.
class Device : public common::Timed {
   public:
    using common::Timed::Timed;

    // The device is synced to now() before each of these.
    virtual uint8_t read(uint16_t address) {
        return reg(address);
    }
    virtual void write(uint16_t address, uint8_t value) {
        reg(address) = value;
    }
    // SBI and CBI write one bit and leave the others alone, which matters where writing a one does something (a flag,
    // a PIN register's toggle).
    virtual void write_bit(uint16_t address, uint8_t bit, bool set) {
        const uint8_t old = reg(address);
        write(address, uint8_t(set ? old | (1u << bit) : old & ~(1u << bit)));
    }
    // The register as a debugger sees it: no side effect.
    virtual uint8_t peek(uint16_t address) {
        return reg(address);
    }
    // The CPU takes this vector's interrupt: clear the flag if the hardware does.
    virtual void acknowledge(unsigned vector) {
        (void)vector;
    }

    // Called once, when the machine takes the device: claim registers and vectors.
    virtual void attach(Machine& machine) {
        m_ = &machine;
    }

   protected:
    Machine& m() const {
        return *m_;
    }
    uint8_t& reg(uint16_t address) const;
    uint16_t reg16(uint16_t low) const;
    void set_reg16(uint16_t low, uint16_t value) const;
    bool attached() const {
        return m_ != nullptr;
    }

   private:
    Machine* m_ = nullptr;
};

struct MachineConfig {
    uint32_t sram_size = 0x0800;
    uint64_t clock_hz = 8'000'000;
    Engine engine = kDefaultEngine;
    // the longest quantum, in cycles: bounds how long request_exit() waits (tens of microseconds at the JIT's speed)
    uint64_t max_quantum = 80'000;
    // how often an address is jumped to before the JIT translates it
    uint32_t jit_threshold = 40;
};

class Machine {
   public:
    explicit Machine(MachineConfig config);
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    const MachineConfig cfg;

    CpuState& cpu() {
        return core_->s;
    }
    const CpuState& cpu() const {
        return core_->s;
    }
    Core& core() {
        return *core_;
    }

    // ------------------------------------------------------------------ composition
    // Devices are added in order: the order of snapshots and of events due at the same cycle.
    void add(std::shared_ptr<Device> device);
    void add_timed(std::shared_ptr<common::Timed> device);  // no registers: the board's parts
    // How accesses to `address` reach `device`. Unclaimed registers are plain storage.
    void claim(uint16_t address, Device& device, Access on_read, Access on_write);
    void claim_vector(unsigned vector, Device& device);
    // Called for a register nobody claimed, on its first access of each kind: the SoC's model gaps.
    std::function<void(uint16_t address, bool write, uint8_t value)> on_unmodelled;
    // The register is storage and that is all it is.
    void claim_storage(uint16_t address);

    const std::vector<std::shared_ptr<common::Timed>>& devices() const {
        return devices_;
    }

    // Loads the flash (little-endian words, from word 0; the rest is erased).
    void load_flash(std::span<const uint8_t> image);

    // Where the interrupt vectors are, and the word reset starts at.
    void set_vector_base(uint32_t word) {
        vector_base_ = word;
    }
    uint32_t vector_base() const {
        return vector_base_;
    }
    void set_reset_pc(uint32_t word) {
        reset_pc_ = word;
    }
    void set_sleep_enabled(bool on) {
        sleep_enabled_ = on;
    }
    std::function<void()> on_spm;

    // ------------------------------------------------------------------ time and running
    uint64_t now() const {
        return core_->s.cycles;
    }
    double seconds() const {
        return common::to_seconds(now(), cfg.clock_hz);
    }

    // Runs until now() >= until, a stop or a requested exit. StopKind::Limit: the time was reached.
    Stop run_until(uint64_t until);

    // Ask the run to end at the next quantum (any thread).
    void request_exit() {
        exit_requested_.store(true, std::memory_order_relaxed);
    }
    void clear_exit() {
        exit_requested_.store(false, std::memory_order_relaxed);
    }

    // A device's next event moved to `event`, not through an access to that device.
    void reschedule(uint64_t event) {
        if (event < quantum_end_) {
            end_quantum();
        }
    }
    // Stop the run after the current instruction (from a device on the machine's thread).
    void request_break() {
        break_requested_ = true;
        end_quantum();
    }
    // Reset at the end of the current instruction. Devices see `on_reset` run after their own reset().
    void request_reset() {
        reset_pending_ = true;
        end_quantum();
    }
    void reset();
    std::function<void()> on_reset;
    uint64_t reset_count() const {
        return reset_count_;
    }
    bool sleeping() const {
        return sleeping_;
    }

    // A device's interrupt source: its flag and its enable are both up.
    void set_line(unsigned vector, bool on) {
        const uint32_t bit = 1u << vector;
        core_->irq_lines = on ? (core_->irq_lines | bit) : (core_->irq_lines & ~bit);
    }

    // ------------------------------------------------------------------ debugging
    void watch_pc(uint16_t pc, bool on);  // in words
    void clear_pc_watches();

    struct DataWatch {
        uint16_t begin = 0;
        uint16_t end = 0;  // inclusive, so a watch can reach 0xFFFF
        bool on_read = false;
        bool on_write = true;
        std::function<bool(uint16_t address, uint8_t value, bool write)> fn;  // true: stop after this instruction
    };
    int add_data_watch(DataWatch watch);
    void remove_data_watch(int id);

    uint8_t peek(uint16_t address);
    void poke(uint16_t address, uint8_t value);

    // ------------------------------------------------------------------ snapshots
    struct Snapshot {
        CpuState cpu;
        std::vector<uint8_t> devices;
        uint32_t irq_lines = 0;
        uint32_t vector_base = 0;
        bool sleep_enabled = false;
        bool sleeping = false;
    };
    Snapshot snapshot() const;
    void restore(const Snapshot& snapshot);

    // ------------------------------------------------------------------ the engines' environment (avr/cpu.h)
    [[gnu::always_inline]] uint8_t read(uint16_t address) {
        uint8_t value;
        if (core_->sram(address) || (address < 0x100 && core_->read_access[address] == Access::Plain)) {
            value = core_->s.data[address];
        } else {
            value = read_slow(address);
        }
        if (!data_watches_.empty()) [[unlikely]] {
            check_data_watch(address, value, false);
        }
        return value;
    }
    [[gnu::always_inline]] void write(uint16_t address, uint8_t value) {
        if (core_->sram(address) || (address < 0x100 && core_->write_access[address] == Access::Plain)) {
            core_->s.data[address] = value;
        } else {
            write_slow(address, value);
        }
        if (!data_watches_.empty()) [[unlikely]] {
            check_data_watch(address, value, true);
        }
    }
    void write_bit(uint16_t address, uint8_t bit, bool set);
    void acknowledge(unsigned vector);
    bool sleep_enabled() const {
        return sleep_enabled_;
    }
    void spm() {
        if (on_spm) {
            on_spm();
        }
    }
    bool watching() const {
        return pc_watch_count_ != 0;
    }
    bool pc_watched(uint16_t pc) const {
        return pc_watch_[pc & kPcMask];
    }

    DecodeCache& decode_cache() {
        return decode_cache_;
    }
    // null until the JIT first runs
    jit::JitEngine* jit() const {
        return jit_.get();
    }

   private:
    uint8_t read_slow(uint16_t address);
    void write_slow(uint16_t address, uint8_t value);
    void after_access(const Device& device);
    void check_data_watch(uint16_t address, uint8_t value, bool write);
    Stop run_engine();
    void end_quantum() {
        core_->limit = std::min(core_->limit, core_->s.cycles);
    }

    std::unique_ptr<Core> core_ = std::make_unique<Core>();
    std::vector<std::shared_ptr<common::Timed>> devices_;
    common::Schedule schedule_;
    std::array<Device*, 0x100> owner_{};
    std::array<Device*, 32> vector_owner_{};

    uint32_t vector_base_ = 0;
    uint32_t reset_pc_ = 0;
    bool sleep_enabled_ = false;
    bool sleeping_ = false;
    uint64_t quantum_end_ = 0;

    std::atomic<bool> exit_requested_{false};
    bool break_requested_ = false;
    bool reset_pending_ = false;
    uint64_t reset_count_ = 0;

    std::vector<bool> pc_watch_ = std::vector<bool>(kFlashWords, false);
    int pc_watch_count_ = 0;
    std::vector<std::pair<int, DataWatch>> data_watches_;
    int next_watch_id_ = 1;

    DecodeCache decode_cache_;
    std::unique_ptr<jit::JitEngine> jit_;
};

inline uint8_t& Device::reg(uint16_t address) const {
    return m_->cpu().data[address];
}
inline uint16_t Device::reg16(uint16_t low) const {
    return m_->cpu().word(low);
}
inline void Device::set_reg16(uint16_t low, uint16_t value) const {
    m_->cpu().set_word(low, value);
}

}  // namespace sim::avr
