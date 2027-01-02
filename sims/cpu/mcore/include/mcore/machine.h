// The machine: the core, the devices behind its memory map, its exceptions and interrupts, and time.
//
// Time is counted in ticks of a fixed rate, and the core's clock can change while it runs: a cycle is a whole number of
// ticks. An instruction takes the cycles that the cost model gives it (mcore/cost.h).
//
// The run loop runs the core in quanta up to the next event of a device, and looks at the interrupts between them. An
// access that moves an event earlier or changes the requested interrupt ends the quantum after that instruction. A
// quantum outlives the call of run_until() that planned it, so a run cut into calls anywhere is the uncut one.
//
// Instructions and the literals of lrw, jmpi and jsri come from the code view, a copy of the flash that a test can
// change; data accesses go through the memory map.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "common/engine.h"
#include "common/mmio.h"
#include "common/run.h"
#include "common/time.h"
#include "mcore/block_engine.h"
#include "mcore/code_scan.h"
#include "mcore/cost.h"
#include "mcore/cpu.h"
#include "mcore/cpu_state.h"
#include "mcore/decode.h"
#include "mcore/device.h"
#include "mcore/interrupts.h"
#include "mcore/memory_map.h"

namespace sim::mcore {

class Mpu;
class Recorder;
namespace jit {
class JitEngine;
}

using common::Engine;

// Kinds of access, as bits.
namespace access {
inline constexpr uint8_t kRead = 1;
inline constexpr uint8_t kWrite = 2;
inline constexpr uint8_t kExecute = 4;
inline constexpr uint8_t kAll = kRead | kWrite | kExecute;
}  // namespace access

// Why the MPU refused an access, by the number that its status register has for it.
enum class AccessCause : uint8_t {
    None = 0,         // it did not; or, of a fault, it was a transfer error
    NoRegion = 1,
    Denied = 2,       // the region does not permit it
    CoreSpace = 4,    // a user's, to the core's own space
    MultipleHit = 7,  // more than one region has the address
};

struct MachineConfig {
    // 240 MHz is a multiple of every clock an SC560002 runs at from its 8 MHz crystal: 12, 24, 40 and 80 MHz.
    uint64_t tick_hz = 240'000'000;
    uint64_t core_hz = 80'000'000;  // until set_core_clock()
    // More than 100: a core that is slower than the cost model's.
    uint32_t cycle_scale_percent = 100;
    uint32_t code_size = 0x40'0000;  // of the address space from 0 that the code view can have
    Engine engine = Engine::Block;
    // How often a block runs before it is translated. Most of a long run's blocks run a few times: left to the block
    // engine they cost no translation, and the code that does run lies closer together.
    uint8_t jit_threshold = 16;
    uint32_t jit_code_bytes = 64u << 20;  // reserved for translations; only what is used takes memory
    CostConfig cost{};
};

class Machine final : public common::BusHost {
   public:
    explicit Machine(const MachineConfig& config = {});
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    MachineConfig cfg;
    MemoryMap mem;
    CpuState cpu;
    CostModel cost;

    // ------------------------------------------------------------------ composition
    // Devices are added in order: the order of snapshots and of events due at the same tick.
    void add(std::shared_ptr<common::MmioDevice> device, const Placement& placement);
    void add(std::shared_ptr<common::Timed> device);  // nowhere on the bus: a part of the board
    // One more window of a device that has been added: its offset 0 is the device's `offset`.
    void map(common::MmioDevice& device, uint32_t base, uint32_t size, uint32_t offset = 0);
    const std::vector<std::shared_ptr<common::Timed>>& devices() const {
        return devices_;
    }
    void set_interrupt_controller(InterruptController* controller) {
        intc_ = controller;
    }
    InterruptController* interrupt_controller() const {
        return intc_;
    }

    // The code view from address 0. It does not change the flash.
    void set_code(std::span<const uint8_t> code);
    const std::vector<uint8_t>& code() const {
        return code_;
    }
    // One instruction of the code view. Throws std::out_of_range beyond it.
    void patch_code(uint32_t pc, uint16_t word);
    // A program or erase has changed the flash at 0: what data accesses read and the code view.
    void store_flash(uint32_t address, std::span<const uint8_t> bytes);

    // ------------------------------------------------------------------ time
    // Where the core's clock last changed, and its rate since.
    struct CoreClock {
        uint64_t base_time = 0;
        uint64_t base_cycles = 0;
        uint64_t ticks_per_cycle = 1;
    };

    uint64_t now() const override {
        return time_of(core_cycles());
    }
    uint64_t hz() const override {
        return cfg.tick_hz;
    }
    double seconds() const {
        return common::to_seconds(now(), cfg.tick_hz);
    }
    common::Clock clock() const {
        return {[this] { return now(); }, &cfg.tick_hz};
    }
    // `event` is the time of a device's next event, moved earlier otherwise than by an access of the core.
    void reschedule(uint64_t event) override {
        note_moved_event(event);
    }

    // Cycles of the core's clock. (CpuState counts the model's: the same, unless cycle_scale_percent says otherwise.)
    uint64_t core_cycles() const {
        return core_cycles_of(cpu.cycles);
    }
    uint64_t core_hz() const {
        return cfg.tick_hz / clock_.ticks_per_cycle;
    }
    uint64_t ticks_per_core_cycle() const {
        return clock_.ticks_per_cycle;
    }
    // From now on. The quantum in progress ends. A rate that is not a whole number of ticks is rounded, and said so.
    void set_core_clock(uint64_t hz);
    std::function<void(uint64_t hz)> on_core_clock;  // after it

    // Cycles in which the core did not run: asleep, spinning or without power.
    uint64_t idle_cycles() const {
        return idle_cycles_;
    }
    // Puts the time at `t`, for a test of a device.
    void set_time(uint64_t t) {
        clock_.base_time = t;
        clock_.base_cycles = core_cycles();
    }

    // ------------------------------------------------------------------ running
    // Runs until now() >= until (StopKind::Limit), a watch, a requested break or exit.
    common::Stop run_until(uint64_t until);
    // The next instruction, after the interrupt that is due before it; a core that does not run waits, at most until
    // `until`. It passes a watched pc. `executed`: there was one.
    common::Stop step_instruction(uint64_t until, bool& executed);

    // Ends the run, from any thread, and every one after it until clear_exit(). It is looked at between quanta: where
    // no device has an event, some hundred thousand instructions can come before it.
    void request_exit() {
        exit_requested_.store(true, std::memory_order_relaxed);
    }
    void clear_exit() {
        exit_requested_.store(false, std::memory_order_relaxed);
    }
    // Ends the run before the next instruction (StopKind::Break), from a device or a hook on the machine's thread.
    void request_break();

    // ------------------------------------------------------------------ reset, power and clockless states
    // Resets the devices, then the core, which starts at the address in word 0 of the vector table at `vbr`.
    void reset(uint32_t vbr);
    // The chip is held in reset, or has no supply: its devices are reset and the core stops. Whoever lets
    // it go sets `powered` and calls reset().
    void hold_reset();
    bool powered = true;  // while false, time passes and the core does not run
    // The chip asks for a reset: `on_reset_request` is called before the next instruction, and does it.
    void request_reset(uint8_t cause);
    std::function<void(uint8_t cause)> on_reset_request;

    bool sleeping() const {
        return sleeping_;
    }
    // In a `br` to itself, as a program's dead end is. An interrupt still comes, and returns to it.
    bool spinning() const {
        return spinning_;
    }
    // In a fetch that the bus never ends. Only a reset helps (measured).
    bool bus_hung() const {
        return bus_hung_;
    }
    // When it first spun in this machine's life, and where: no reset clears it.
    struct FirstSpin {
        uint64_t at = kNever;
        uint32_t pc = 0;
    };
    const FirstSpin& first_spin() const {
        return records_.first_spin;
    }

    // ------------------------------------------------------------------ debugging
    // The core goes on at `pc`, also one that slept or spun.
    void set_pc(uint32_t pc);
    void watch_pc(uint32_t pc, bool on);
    // The next run passes a watch at `pc` once.
    void skip_pc_once(uint32_t pc) {
        skip_pc_ = pc;
    }
    int add_data_watch(common::DataWatch watch);
    void remove_data_watch(int id);

    // Calls `hook` before the instruction at `pc`, each time. It may drive a device or request a break, and is not
    // called again when the run goes on from that. Throws std::out_of_range beyond the code window.
    using PcHook = std::function<void(Machine&, uint32_t pc)>;
    void on_pc(uint32_t pc, PcHook hook);

    struct DataAccess {
        uint32_t address;
        uint8_t size;
        uint8_t kind;  // access::kRead or kWrite
        uint32_t pc;
        uint32_t value;
        uint32_t old_value;  // in memory before a write
    };
    // Calls `hook` after each access that reaches into [begin, end), on every engine. The same ids as data watches.
    using DataHook = std::function<void(Machine&, const DataAccess&)>;
    int on_data(uint64_t begin, uint64_t end, uint8_t kinds, DataHook hook);

    // Tells `recorder` what the program does from now on (mcore/recorder.h); null: nobody.
    void record(Recorder* recorder);
    const Recorder* recorder() const {
        return recorder_;
    }

    // A byte as the program would read it now, with nothing changed by it. False where there is nothing.
    bool peek(uint32_t address, uint8_t& value);
    // The same for several bytes, which changes nothing either: registers that are read together are read at once.
    bool peek(uint32_t address, std::span<uint8_t> bytes);
    // A device's register, by offset.
    uint32_t peek_register(common::MmioDevice& device, uint32_t offset, unsigned size);
    // Into RAM or a device. False where there is nothing to write.
    bool poke(uint32_t address, uint8_t value);

    // ------------------------------------------------------------------ what it tells
    // Each may be empty, and costs a test then. The first three keep the JIT from accessing memory itself.
    std::function<void(uint32_t address, unsigned size, uint32_t pc)> on_read;
    std::function<void(uint32_t address, unsigned size, uint32_t value, uint32_t pc)> on_write;
    std::function<void(uint32_t pc)> on_instruction;  // before it
    std::function<void(uint32_t address, unsigned size, bool write, uint32_t value)> on_device_access;
    std::function<void(uint32_t vector, bool fast, uint32_t return_pc)> on_exception;  // after its entry
    std::function<void(bool fast, uint32_t pc)> on_return;                             // from one, to `pc`

    enum class PsrCause : uint8_t {
        Reset,
        Entry,   // of an exception
        Flags,   // psrset, psrclr
        Write,   // mtcr
        Return,  // rte, rfi
    };
    struct PsrChange {
        PsrCause cause;
        uint32_t psr;  // as it is now
        // The instruction; for an entry, where it returns to; for a return, where that goes.
        uint32_t pc;
        uint32_t vector;  // of an entry
        bool fast;
    };
    std::function<void(const PsrChange&)> on_psr_change;
    // After every quantum the core ran, with what ended it.
    std::function<void(const Stop&)> on_quantum;

    struct AccessFault {
        uint64_t at;
        uint32_t vector;
        AccessCause cause;
        uint32_t pc;
        uint32_t address;
        uint8_t kind;
    };
    // Of this machine's life: a reset does not clear them, a restored snapshot has its own.
    struct Records {
        FirstSpin first_spin;
        uint64_t device_accesses = 0;
        std::array<uint64_t, 128> exceptions{};    // by vector
        std::vector<AccessFault> access_faults{};  // the first kKeptFaults
        uint64_t access_fault_count = 0;
        uint64_t illegal_count = 0;  // instructions
        uint64_t bus_error_count = 0;
        uint64_t trace_count = 0;
        std::unordered_map<uint32_t, uint64_t> privilege_violations{};  // by pc
    };
    static constexpr size_t kKeptFaults = 100;
    const Records& records() const {
        return records_;
    }
    // Passes of polling loops that were not run one by one.
    uint64_t skipped_passes() const {
        return skipped_passes_;
    }
    // Null until it has run.
    jit::JitEngine* jit() const {
        return jit_;
    }

    // ------------------------------------------------------------------ defects put into it
    // A transfer error for accesses that reach into [begin, end), from `from` until `until`, at most `left` of them.
    struct BusError {
        uint32_t begin = 0;
        uint32_t end = 0;
        uint8_t kinds = access::kRead | access::kWrite;
        uint64_t from = 0;
        uint64_t until = kNever;
        int left = std::numeric_limits<int>::max();
    };
    void add_bus_error(const BusError& error);
    // What the program reads in these protection pages (address >> 10) goes through the hook, which may change it.
    void set_read_hook(std::vector<uint32_t> pages,
                       std::function<void(uint32_t address, unsigned size, uint32_t& value)> hook);

    // Sees the data reads below `below` as the core gets them: a signature register on the bus. Null: nobody does.
    using Snoop = std::function<void(uint32_t address, unsigned size, uint32_t value)>;
    void set_snoop(Snoop snoop, uint64_t below = uint64_t{1} << 32);

    // ------------------------------------------------------------------ for the devices of the core
    // The interrupt that is requested may have changed.
    void irq_changed() {
        irq_check_ = true;
        irq_raises_++;
        if (!in_run_) {
            outside_irq_change_ = true;
        }
    }
    uint32_t access_pc() const {
        return access_pc_;
    }
    void mpu_changed(Mpu* mpu);
    Mpu* mpu() const {
        return mpu_;
    }
    void cache_mode_changed();
    void cache_lines_changed();
    void restore_cost_state(const CostState& state);

    // Cached code runs ahead of its stores to the interrupt controller and of a write of the PSR, unless the MPU is on
    // and makes the core wait for stores to the controller's page (measured).
    bool runs_ahead_of_stores() const {
        return cost.code_cached() && !stores_wait_;
    }
    // How long after a store to the interrupt controller the core sees what it did (measured): of the two cases
    // with six cycles, one where it is five is not modelled, that of a store in the second half of a word of code.
    uint64_t controller_delay() const {
        return (runs_ahead_of_stores() ? 6 : 2) * ticks_per_core_cycle();
    }
    // The cache's line that the fetch asked for before a store to the interrupt controller, or
    // InterruptController::kNoLine. Where code runs ahead of its stores, a store from byte CostConfig::prefetch_from of
    // its line on comes after the fetch of the next, and waits for it if the cache does not have it (measured).
    uint32_t line_fetched_before_a_store() const;

    // ------------------------------------------------------------------ snapshots
    struct Snapshot;
    Snapshot snapshot() const;
    void restore(const Snapshot& snapshot);

    // ------------------------------------------------------------------ the engines' environment (mcore/cpu.h)
    Stop pending{};
    // A load that ended the quantum still has to write its register; any other pending stop refuses the access.
    bool pending_completes() const {
        return pending.kind == StopKind::Event && pending.detail == kResumeNext;
    }

    [[gnu::always_inline]] const Insn* fetch(uint32_t pc) {
        if ((pc & 1) == 0 && pc < cfg.code_size) [[likely]] {
            Insn& insn = decoded_[pc >> 1];
            if (insn.op == Op::Undecoded) [[unlikely]] {
                // (what is decoded is permitted: a change of the MPU drops all of it)
                if (mpu_on_ && fetch_denied(pc)) [[unlikely]] {
                    return nullptr;
                }
                insn = decode(code16(pc), pc);
            }
            return &insn;
        }
        return fetch_slow(pc);
    }
    uint16_t word(uint32_t pc) const {
        return code16(pc);
    }

    [[gnu::always_inline]] uint32_t read(uint32_t address, unsigned size, uint32_t pc) {
        if (!is_open(address, size, access::kRead)) [[unlikely]] {
            return read_checked(address, size, pc);
        }
        // Only a device raises it meanwhile.
        const uint32_t raises_before = irq_raises_;
        const uint32_t value = read_open(address, size, pc);
        if (irq_raises_ != raises_before) [[unlikely]] {
            after_load(pc);
        }
        return value;
    }
    [[gnu::always_inline]] uint32_t read_lit(uint32_t address, uint32_t pc) {
        if (uint64_t{address} + 4 <= code_.size()) [[likely]] {
            return load_be32(&code_[address]);
        }
        // Elsewhere it is a data read, which the MPU does not check (measured).
        literal_read_ = true;
        const uint32_t literal = read(address, 4, pc);
        literal_read_ = false;
        return literal;
    }
    [[gnu::always_inline]] void write(uint32_t address, unsigned size, uint32_t value, uint32_t pc) {
        if (!is_open(address, size, access::kWrite)) [[unlikely]] {
            write_checked(address, size, value, pc);
            return;
        }
        write_open(address, size, value, pc);
    }
    [[gnu::always_inline]] void register_list(bool on) {
        register_list_ = on;
    }

    [[gnu::always_inline]] uint32_t insn_cost(const CpuState& s, const Insn& insn, uint32_t pc) {
        return cost.insn(s, insn, pc);
    }

    bool on_trap(CpuState& s, uint32_t n, uint32_t& pc);
    void on_privilege(CpuState& s, uint32_t& pc);
    bool on_rte(CpuState& s, bool fast, uint32_t& pc);
    bool on_special(CpuState& s, Op op, uint32_t& pc);
    void on_idly4(uint32_t pc);
    void on_mtcr(CpuState& s, uint32_t n, uint32_t value, uint32_t pc);
    void on_psr(CpuState& s, bool set, uint32_t flags, uint32_t pc);

    bool before(uint32_t pc);
    void branched(uint32_t pc, bool taken);
    void jumped(uint32_t pc, Op op, uint32_t to);

    // For the block engine: what is decoded already, and may thus be fetched with nobody noticing; or null.
    const Insn* decoded(uint32_t pc) const;
    bool pc_watched(uint32_t pc) const {
        return (pc >> 1) < pc_flags_.size() && pc_flags_[pc >> 1] != 0;
    }
    BlockCache& blocks() {
        return blocks_;
    }

    // A loop that polls a device's register: a load, instructions that change only registers, and a branch back. A pass
    // that ends as it began is repeated by every one after it, until the device's register can read something else
    // (Device::read_stable_until). Those passes are taken at once. Only the block engine does.
    struct PollStart {
        std::array<uint32_t, kRegisters> r;
        uint32_t c;
        uint64_t cycles;
        uint64_t device_accesses;
        CostHistory cost;
    };
    PollStart poll_begin(const CpuState& s) const {
        return {.r = s.r,
                .c = s.c,
                .cycles = s.cycles,
                .device_accesses = records_.device_accesses,
                .cost = CostHistory::of(cost.state)};
    }
    // A pass of `block` has gone back to its start; `limit` is the run's.
    void poll_iterated(const PollStart& start, CpuState& s, const Block& block, uint64_t limit);

   private:
    friend class MappedDevice;
    friend class jit::JitEngine;

    // Stop::detail of the events that the machine ends a quantum with for itself.
    static constexpr uint8_t kResumeNext = 1;   // go on at the instruction after Stop::pc
    static constexpr uint8_t kResumeHere = 2;   // go on at the core's pc
    static constexpr uint8_t kSleep = 3;
    static constexpr uint8_t kAccessFault = 4;  // take the exception
    static constexpr uint8_t kBusHang = 5;
    static constexpr uint8_t kBreakHere = 6;    // the instruction at Stop::pc has not run

    static Stop event(uint8_t detail, uint32_t pc) {
        return {.kind = StopKind::Event, .detail = detail, .pc = pc};
    }

    // What a run has planned: instructions up to a cycle, or a core that waits for a time.
    struct Quantum {
        bool waits = false;
        uint64_t end = 0;             // the cycle; the time if it waits
        uint64_t event_at = kNever;   // the event it runs to; an access can move it
        uint64_t planned_event_at = kNever;
        bool stale = false;           // the plan does not hold any more
        bool one_instruction = false;
        uint32_t trace = 0;           // PSR.TM when it was planned, and where
        uint32_t trace_pc = 0;
        uint64_t trace_exceptions = 0;
    };
    // The instruction that a break stopped before, and the cycle it runs at.
    struct BreakResume {
        uint32_t pc;
        uint64_t cycles;
    };

    // ---- time
    uint64_t core_cycles_of(uint64_t cycles) const {
        if (cfg.cycle_scale_percent == 100) [[likely]] {
            return cycles;
        }
        return cycles * cfg.cycle_scale_percent / 100;
    }
    uint64_t time_of(uint64_t core_cycles) const {
        return clock_.base_time + (core_cycles - clock_.base_cycles) * clock_.ticks_per_cycle;
    }
    // CpuState::cycles at the first instruction at or after `t`, or now's. (Worked out from the clock's last change: on
    // from now, it would round differently from one cycle to the next with a cycle_scale_percent.)
    uint64_t cycles_at(uint64_t t) const;

    // ---- the run loop
    common::Stop run_quanta(uint64_t until);
    void plan_quantum(uint64_t t, uint64_t until);
    uint64_t sync_due(uint64_t t);
    uint64_t planned_due_event(size_t index, uint64_t event, uint64_t t);
    Stop run_engine(uint64_t limit, bool one_instruction);
    template <bool kObserved>
    Stop run_engine(uint64_t limit, bool one_instruction);
    bool jit_runs();
    bool handle_stop(const Stop& stop, const Quantum& planned);
    void advance_to(uint64_t t);
    void plan_changed();
    uint64_t earliest_event() const;
    void note_moved_event(uint64_t event) {
        if (quantum_ && event < quantum_->event_at) [[unlikely]] {
            quantum_->event_at = event;  // (a later look finds nothing moved)
            irq_check_ = true;
            irq_raises_++;
        }
    }
    void after_device_access(const common::MmioDevice& device, const Device* own, bool write, uint32_t offset) {
        if (in_run_) {
            const bool reaches_others = write && (own == nullptr || own->write_reaches_other_devices(offset));
            note_moved_event(reaches_others ? earliest_event() : device.next_event());
        }
    }
    void note_device_access(uint32_t address, unsigned size, bool write, uint32_t value) {
        records_.device_accesses++;
        device_access_cycles_ = cpu.cycles;
        device_access_value_ = value;
        if (on_device_access) [[unlikely]] {
            on_device_access(address, size, write, value);
        }
    }
    bool observed() const {
        return !pc_flags_.empty() || on_instruction || recorder_ != nullptr || !data_hooks_.empty();
    }

    // ---- exceptions and interrupts
    void enter_exception(uint32_t vector, bool fast, uint32_t return_pc);
    // With exceptions disabled an error is the unrecoverable one.
    uint32_t error_vector(uint32_t vector) const {
        return (cpu.psr & psr::kEe) != 0 ? vector : vector::kUnrecoverable;
    }
    InterruptController::Request enabled_request() const;
    void take_interrupt();
    bool looked_in_place();
    void look_after_psr_write(uint8_t detail, uint32_t pc);
    void trace_after(const Quantum& planned);
    bool is_flow_instruction(uint32_t pc) const;
    void notify_psr_change(PsrCause cause, uint32_t pc, uint32_t vector = 0, bool fast = false);
    void after_instruction_with_a_store_behind_a_line(uint32_t pc, uint32_t line);

    // ---- code
    uint16_t code16(uint32_t pc) const {
        if (uint64_t{pc} + 2 <= code_.size()) [[likely]] {
            return load_be16(&code_[pc]);
        }
        return const_cast<MemoryMap&>(mem).fetch16(pc);  // (RAM: what has no code is not fetched)
    }
    const Insn* fetch_slow(uint32_t pc);
    const Insn* fetch_error(uint32_t pc);
    bool fetch_denied(uint32_t pc);
    void forget_decoded();
    void forget_ram_code(uint32_t address, unsigned size);

    // ---- data accesses. A page that is open lets an aligned access through; else it is checked.
    static constexpr unsigned kPageShift = MemoryMap::kProtectionPageBits;
    static constexpr uint8_t kSlow = 8;      // not open, whatever it permits
    static constexpr uint8_t kHooked = 16;   // has a data hook
    [[gnu::always_inline]] bool is_open(uint32_t address, unsigned size, uint8_t kind) const {
        return (address & (size - 1)) == 0 && (pages_[address >> kPageShift] & kind) != 0;
    }
    [[gnu::always_inline]] uint32_t read_open(uint32_t address, unsigned size, uint32_t pc) {
        access_pc_ = pc;
        if (on_read) [[unlikely]] {
            on_read(address, size, pc);
        }
        const uint32_t value = mem.read(address, size);
        if (address < snoop_below_) [[unlikely]] {
            snoop_(address, size, value);
        }
        if (recorder_ != nullptr) [[unlikely]] {
            record_access(pc, address, size, false);
        }
        return value;
    }
    [[gnu::always_inline]] void write_open(uint32_t address, unsigned size, uint32_t value, uint32_t pc) {
        access_pc_ = pc;
        if (on_write) [[unlikely]] {
            on_write(address, size, value, pc);
        }
        if (recorder_ != nullptr) [[unlikely]] {
            record_access(pc, address, size, true);
        }
        mem.write(address, size, value);
        if (irq_check_) [[unlikely]] {
            after_store(pc);
        }
    }
    uint32_t read_checked(uint32_t address, unsigned size, uint32_t pc);
    void write_checked(uint32_t address, unsigned size, uint32_t value, uint32_t pc);
    void record_access(uint32_t pc, uint32_t address, unsigned size, bool write);
    void after_load(uint32_t pc);
    void after_store(uint32_t pc);
    bool refused(uint32_t address, unsigned size, uint8_t kind, uint32_t pc);
    bool refused_by_map(uint32_t address, unsigned size, uint8_t kind, uint32_t pc);
    bool user_at_supervisor_registers(uint32_t address, unsigned size, uint8_t kind, uint32_t pc);
    bool take_bus_error(uint32_t address, unsigned size, uint8_t kind);
    void access_fault(uint32_t vector, AccessCause cause, uint32_t address, uint8_t kind, uint32_t pc);
    void rebuild_pages();
    void sync_map();
    void read_through_cache(uint32_t address, unsigned size, uint32_t& value) const;
    void store_through_cache(uint32_t address, unsigned size, uint32_t value);
    bool has_data_hook(uint32_t address, unsigned size) const {
        return ((pages_[address >> kPageShift] | pages_[(address + size - 1) >> kPageShift]) & kHooked) != 0;
    }
    void call_data_hooks(const DataAccess& access);

    template <class Reads>
    void with_state_kept(const Reads& reads);
    void save_memory(std::vector<uint8_t>& out) const;
    void load_memory(const std::vector<uint8_t>& saved);

    // ---- composition
    void schedule(common::Timed& device);
    std::vector<std::shared_ptr<common::Timed>> devices_;
    std::vector<Device*> own_devices_;      // those of this core's kind
    std::vector<common::Timed*> schedule_;  // those with events, Input ones first
    size_t inputs_ = 0;
    InterruptController* intc_ = nullptr;
    Mpu* mpu_ = nullptr;

    // ---- code
    std::vector<uint8_t> code_;
    CodeScan code_scan_{code_, mem, cost};
    std::vector<Insn> decoded_;  // by halfword of the code window
    using RamPage = std::array<Insn, MemoryMap::kPageSize / kInstructionSize>;
    std::unordered_map<uint32_t, std::unique_ptr<RamPage>> ram_code_;  // by the page's address
    BlockCache blocks_;
    jit::JitEngine* jit_ = nullptr;  // blocks_ has it, from its first run on
    bool jit_refused_ = false;       // by the host

    // ---- time and the quantum in progress
    CoreClock clock_;
    uint64_t idle_cycles_ = 0;
    std::optional<Quantum> quantum_;
    bool in_run_ = false;
    uint64_t run_until_ = 0;
    bool single_instruction_ = false;
    bool stepped_ = false;
    bool irq_check_ = true;             // look at the interrupts before the next instruction
    uint32_t irq_raises_ = 0;           // how often that was raised
    bool outside_irq_change_ = false;   // and it was between two runs
    uint8_t interrupt_holdoff_ = 0;     // instructions that still run before an interrupt is taken
    uint8_t reset_request_ = 0;
    std::atomic<bool> exit_requested_{false};
    bool break_requested_ = false;
    bool break_is_watch_ = false;
    std::optional<BreakResume> break_resume_;
    // What a device's sync left due, and when: one that stays so is planned past.
    struct LeftDue {
        uint64_t at = kNever;
        uint64_t event = kNever;
    };
    std::vector<LeftDue> left_due_;         // by place in schedule_
    std::vector<uint64_t> synced_events_;
    std::vector<const common::Timed*> reported_stuck_;

    // ---- the core's state beside CpuState
    bool sleeping_ = false;
    bool spinning_ = false;
    bool bus_hung_ = false;
    uint64_t exceptions_entered_ = 0;
    uint32_t fault_vector_ = 0;
    bool stores_wait_ = false;
    bool mpu_on_ = false;
    uint64_t mpu_state_ = 0;  // what the decoded code was checked against

    // ---- data accesses
    std::vector<uint8_t> pages_;
    uint64_t map_generation_ = ~uint64_t{0};
    std::vector<uint8_t> hole_pages_;
    std::vector<uint8_t> rom_pages_;
    // Pages that are not open, by what for.
    std::vector<uint32_t> read_hook_pages_;
    std::vector<uint32_t> planted_pages_;  // of lines of the cache that have been written through its registers
    std::vector<uint32_t> bus_error_pages_;
    std::vector<uint32_t> supervisor_pages_;
    std::vector<uint32_t> data_hook_pages_;
    std::function<void(uint32_t, unsigned, uint32_t&)> read_hook_;
    std::vector<BusError> bus_errors_;
    struct SupervisorRange {
        uint64_t begin;
        uint64_t end;
        uint32_t base;  // of the device
        const common::MmioDevice* device;
        const Device* own;
    };
    std::vector<SupervisorRange> supervisor_ranges_;
    uint32_t access_pc_ = 0;
    bool literal_read_ = false;
    bool register_list_ = false;
    Snoop snoop_;
    uint64_t snoop_below_ = 0;  // 0 without one
    uint64_t device_access_cycles_ = 0;
    uint32_t device_access_value_ = 0;

    // ---- debugging
    static constexpr uint8_t kPcWatch = 1;
    static constexpr uint8_t kPcHook = 2;
    std::vector<uint8_t> pc_flags_;  // by halfword of the code window; empty: none has ever been set
    std::unordered_map<uint32_t, std::vector<PcHook>> pc_hooks_;
    std::optional<uint32_t> skip_pc_;
    void flag_pc(uint32_t pc, uint8_t flag);
    bool at_flagged_pc(uint32_t pc);
    struct DataHookEntry {
        int id;
        uint64_t begin;
        uint64_t end;
        uint8_t kinds;
        DataHook hook;
    };
    std::vector<DataHookEntry> data_hooks_;
    int next_data_hook_ = 1;
    Recorder* recorder_ = nullptr;
    Records records_;
    uint64_t skipped_passes_ = 0;
};

struct Machine::Snapshot {
    CpuState cpu;
    CostState cost;
    std::vector<uint8_t> memory;  // the RAM, then the devices
    CoreClock clock;
    uint64_t idle_cycles = 0;
    std::optional<Quantum> quantum;
    std::optional<BreakResume> break_resume;
    bool irq_check = true;
    uint8_t interrupt_holdoff = 0;
    uint8_t reset_request = 0;
    uint64_t exceptions_entered = 0;
    bool powered = true;
    bool sleeping = false;
    bool spinning = false;
    bool bus_hung = false;
    std::vector<int> bus_errors_left;
    Records records;
    BadAccessLog bad_accesses;
};

}  // namespace sim::mcore
