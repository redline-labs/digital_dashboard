// The machine: the core, the devices behind its registers, its interrupt and PEC controller, and time.
//
// Time is CPU cycles since power-on, and there is no other clock: the parts modelled run their peripherals from the
// system clock. The run loop runs the core in quanta up to the earliest device event (each Timed device reports
// next_event()); a device access that moves an event earlier ends the quantum after that instruction. A run cut into
// run_until() calls anywhere equals one uncut run.
//
// Interrupts are the machine's own business, not a device's, because the xxIC registers, the priorities and the PEC are
// the same on every C166S V2 part: a device calls request(node), a node being the trap number of its vector.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "c166/core.h"
#include "c166/engines.h"
#include "common/time.h"
#include "common/timed.h"

namespace sim::c166 {

namespace jit {
class JitEngine;
}

class Machine;
class Recorder;

// A peripheral: a Timed device with registers in segment 0 or 20h. Its registers' words live in the core's `io`, where
// a Plain access reads and writes them without the device hearing of it; claim() says which accesses it does hear of.
class Device : public common::Timed {
   public:
    using common::Timed::Timed;

    // The device is synced to now() before each of these. Addresses are even.
    virtual uint16_t read(uint32_t address) {
        return reg(address);
    }
    // `mask`: the bytes written, FFFFh, 00FFh or FF00h; the others are 0 in `value`.
    virtual void write(uint32_t address, uint16_t value, uint16_t mask) {
        set_reg(address, uint16_t((reg(address) & ~mask) | value));
    }
    // The register as a debugger sees it: no side effect.
    virtual uint16_t peek(uint32_t address) {
        return reg(address);
    }

    // Called once, when the machine takes the device: claim registers.
    virtual void attach(Machine& machine) {
        m_ = &machine;
    }

   protected:
    Machine& m() const {
        return *m_;
    }
    uint16_t reg(uint32_t address) const;
    void set_reg(uint32_t address, uint16_t value) const;
    // The register after a write of some of its bytes.
    uint16_t merged(uint32_t address, uint16_t value, uint16_t mask) const {
        return uint16_t((reg(address) & ~mask) | value);
    }

   private:
    friend class Machine;
    Machine* m_ = nullptr;
    size_t slot_ = kNoSlot;  // in the machine's schedule
    static constexpr size_t kNoSlot = ~size_t{0};
};

struct Range {
    uint32_t begin = 0;
    uint32_t end = 0;
};

struct MachineConfig {
    // RAM in segment 0, on page boundaries
    std::vector<Range> ram = {{0x00'C800, 0x00'E000}, {0x00'F600, 0x00'FE00}};
    uint64_t clock_hz = 64'000'000;
    Engine engine = kDefaultEngine;
    // the longest quantum, in cycles: bounds how long request_exit() waits
    uint64_t max_quantum = 640'000;
    // how often an address is jumped to before the JIT translates it
    uint32_t jit_threshold = 40;
};

// The flash, decoded once. Only loading an image changes it.
class DecodeCache {
   public:
    const Insn& get(const Core& c, uint32_t pc) {
        Insn& in = insns_[(pc - kFlashBase) >> 1];
        if (in.words == 0) [[unlikely]] {
            fill(c, pc, in);
        }
        return in;
    }
    void clear() {
        insns_.assign(kCodeWords, Insn{});
    }
    DecodeCache() {
        clear();
    }

   private:
    static void fill(const Core& c, uint32_t pc, Insn& in);
    std::vector<Insn> insns_;
};

constexpr bool in_flash(uint32_t pc) {
    return pc - kFlashBase < kFlashSize;
}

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
    const Core& core() const {
        return *core_;
    }

    // ------------------------------------------------------------------ composition
    // Devices are added in order: the order of snapshots and of events due at the same cycle.
    void add(std::shared_ptr<Device> device);
    void add_timed(std::shared_ptr<common::Timed> device);  // no registers: the board's parts
    // How accesses to the words from `first` to `last` reach `device`.
    void claim(uint32_t first, uint32_t last, Device& device, Access on_read, Access on_write);
    // The registers are storage and that is all they are.
    void claim_storage(uint32_t first, uint32_t last);
    // The interrupt node with this trap number has its xxIC register here.
    void claim_node(unsigned node, uint32_t ic_address);
    // Called for a register nobody claimed, or an address where there is nothing.
    std::function<void(uint32_t address, bool write, uint16_t value)> on_unmodelled;
    // A write into the flash's address range: a command sequence.
    std::function<void(uint32_t address, uint16_t value)> on_flash_write;
    std::function<void()> on_diswdt;
    std::function<void()> on_srvwdt;
    std::function<void()> on_einit;

    const std::vector<std::shared_ptr<common::Timed>>& devices() const {
        return devices_;
    }

    // Puts an image at a flash address (C0'0000 and up). Throws std::invalid_argument if it does not fit.
    void load_flash(uint32_t address, std::span<const uint8_t> image);
    void erase_flash();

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

    // A device's next event moved to `event` during a run, and not through an access to that device or its own sync().
    // The machine keeps the times it was last told, so an event moved in silence is missed.
    void reschedule(uint64_t event) {
        events_stale_ = true;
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

    // For an engine between instructions: takes what is due and passes the rest of the quantum if the program then waits in
    // place. False: there is code to run.
    bool idles();

    // An interrupt source's event: sets the node's request flag.
    void request(unsigned node);
    uint64_t interrupts_taken() const {
        return interrupts_taken_;
    }
    uint64_t pec_transfers() const {
        return pec_transfers_;
    }

    // ------------------------------------------------------------------ debugging
    void watch_pc(uint32_t pc, bool on);
    void clear_pc_watches();

    struct DataWatch {
        uint32_t begin = 0;
        uint32_t end = 0;  // exclusive
        bool on_read = false;
        bool on_write = true;
        std::function<bool(uint32_t address, uint8_t value, bool write)> fn;  // true: stop after this instruction
    };
    int add_data_watch(DataWatch watch);
    void remove_data_watch(int id);

    // Tells `recorder` what the program does from now on (c166/recorder.h); null: nobody.
    void record(Recorder* recorder) {
        recorder_ = recorder;
    }
    const Recorder* recorder() const {
        return recorder_;
    }

    // A byte as a debugger sees it: no side effect. False where there is nothing.
    bool peek(uint32_t address, uint8_t& value);
    // False where there is nothing to write.
    bool poke(uint32_t address, uint8_t value);
    uint16_t peek16(uint32_t address);

    // ------------------------------------------------------------------ snapshots
    struct Snapshot {
        CpuState cpu;
        std::vector<uint8_t> memory;
        std::vector<uint8_t> devices;
        bool sleeping = false;
    };
    Snapshot snapshot() const;
    void restore(const Snapshot& snapshot);

    // ------------------------------------------------------------------ the engines' environment
    [[gnu::always_inline]] uint16_t read16(uint32_t address) {
        const uint8_t* const page = core_->page_read[address >> kPageShift];
        if (page != nullptr && (address & 1) == 0 && data_watches_.empty()) [[likely]] {
            uint16_t value;
            std::memcpy(&value, page + (address & kPageMask), 2);
            return value;
        }
        return read16_slow(address);
    }
    [[gnu::always_inline]] uint8_t read8(uint32_t address) {
        const uint8_t* const page = core_->page_read[address >> kPageShift];
        if (page != nullptr && data_watches_.empty()) [[likely]] {
            return page[address & kPageMask];
        }
        return read8_slow(address);
    }
    [[gnu::always_inline]] void write16(uint32_t address, uint16_t value) {
        uint8_t* const page = core_->page_write[address >> kPageShift];
        if (page != nullptr && (address & 1) == 0 && data_watches_.empty()) [[likely]] {
            std::memcpy(page + (address & kPageMask), &value, 2);
            return;
        }
        write16_slow(address, value);
    }
    [[gnu::always_inline]] void write8(uint32_t address, uint8_t value) {
        uint8_t* const page = core_->page_write[address >> kPageShift];
        if (page != nullptr && data_watches_.empty()) [[likely]] {
            page[address & kPageMask] = value;
            return;
        }
        write8_slow(address, value);
    }
    uint16_t read16_slow(uint32_t address);
    uint8_t read8_slow(uint32_t address);
    void write16_slow(uint32_t address, uint16_t value);
    void write8_slow(uint32_t address, uint8_t value);

    uint16_t read_core_register(uint16_t address);
    void write_core_register(uint16_t address, uint16_t value);
    void write_psw(uint16_t value);
    // Enters the trap or serves the request that is due.
    void enter_trap(unsigned number, bool hardware);
    void take_request();
    // An implicit stack access found SP at its limit, or an operand is where none may be: the hardware trap follows.
    void raise_trap(unsigned number, uint16_t tfr_bit);
    void push(uint16_t value) {
        CpuState& s = core_->s;
        if (s.sp == s.stkov) [[unlikely]] {
            raise_trap(4, 0x4000);
        }
        s.sp = uint16_t(s.sp - 2);
        write16((uint32_t(s.spseg) << 16) | s.sp, value);
    }
    uint16_t pop() {
        CpuState& s = core_->s;
        if (s.sp == s.stkun) [[unlikely]] {
            raise_trap(6, 0x2000);
        }
        const uint16_t value = read16((uint32_t(s.spseg) << 16) | s.sp);
        s.sp = uint16_t(s.sp + 2);
        return value;
    }
    uint32_t vector(unsigned number) const {
        const CpuState& s = core_->s;
        return (uint32_t(s.vecseg & 0xFF) << 16) | (number * 4u << ((s.cpucon1 >> 5) & 3));
    }

    bool watching() const {
        return !pc_watches_.empty();
    }
    bool pc_watched(uint32_t pc) const;

    DecodeCache& decode_cache() {
        return decode_cache_;
    }
    // null until the JIT first runs
    jit::JitEngine* jit() const {
        return jit_.get();
    }
    // Counts changes of what near addresses and the register bank mean (the JIT's traces hold for one mapping).
    uint32_t mapping_serial() const {
        return mapping_serial_;
    }

   private:
    static constexpr uint32_t kPageMask = (1u << kPageShift) - 1;

    void after_access(const Device& device);
    void schedule(common::Timed& device, Device* registers);
    void check_data_watch(uint32_t address, uint8_t value, bool write);
    Stop run_engine();
    void end_quantum() {
        core_->limit = std::min(core_->limit, core_->s.cycles);
    }
    void map_page(uint32_t address, uint8_t* read, uint8_t* write);
    void remap();
    void switch_bank(unsigned from, unsigned to);
    void load_bank(unsigned bank);
    void store_bank(unsigned bank);
    bool in_global_bank(uint32_t address) const {
        return core_->s.bank() < 2 && address - core_->s.cp < 32;
    }
    void write_ic(uint32_t offset, uint16_t value);
    void arbitrate();
    static unsigned priority_of(uint16_t ic) {
        // ILVL, then GPX and GLVL; one more so that level 0 differs from nothing
        return 1 + (unsigned(ic >> 2 & 0xF) << 3 | unsigned(ic >> 8 & 1) << 2 | (ic & 3u));
    }
    void update_due() {
        core_->irq_due = core_->irq_level > (core_->s.psw >> 12) && (core_->s.psw & psw::kIen) != 0;
    }
    bool serve_pec(unsigned node);
    uint16_t read_word(uint32_t address);  // no watches, aligned
    void write_word(uint32_t address, uint16_t value, uint16_t mask);

    std::unique_ptr<Core> core_ = std::make_unique<Core>();
    std::vector<std::shared_ptr<common::Timed>> devices_;
    // The devices with events, Input ones first, and when each is next due (common::Schedule asks every one each time; here
    // most quanta end for one device's event).
    struct Scheduled {
        uint64_t next = 0;
        common::Timed* device = nullptr;
        Device* registers = nullptr;  // the same, if it has any
    };
    std::vector<Scheduled> schedule_;
    bool events_stale_ = true;
    void ask_events();
    uint64_t sync_due(uint64_t t);
    std::vector<Device*> owner_ = std::vector<Device*>(0x10000, nullptr);

    std::array<uint32_t, 0x80> node_ic_{};    // by trap number: the xxIC's offset in `io`, or 0
    std::vector<uint8_t> ic_node_ = std::vector<uint8_t>(0x8000, 0);  // by word: the node
    std::array<uint64_t, 2> pending_{};       // requested and enabled
    unsigned irq_priority_ = 0;               // of the one that won, core_->irq_node; 0: none is pending

    bool sleeping_ = false;
    uint64_t quantum_end_ = 0;
    uint32_t idle_pc_ = ~0u;  // where a `jmpr cc_UC, $` was last found
    uint32_t mapping_serial_ = 0;

    std::atomic<bool> exit_requested_{false};
    bool break_requested_ = false;
    bool reset_pending_ = false;
    uint64_t reset_count_ = 0;
    uint64_t interrupts_taken_ = 0;
    uint64_t pec_transfers_ = 0;

    std::vector<uint32_t> pc_watches_;
    std::vector<std::pair<int, DataWatch>> data_watches_;
    int next_watch_id_ = 1;
    Recorder* recorder_ = nullptr;

    DecodeCache decode_cache_;
    std::unique_ptr<jit::JitEngine> jit_;
};

inline uint16_t Device::reg(uint32_t address) const {
    return m_->core().io_word(io_offset(address));
}
inline void Device::set_reg(uint32_t address, uint16_t value) const {
    m_->core().set_io_word(io_offset(address), value);
}

}  // namespace sim::c166
