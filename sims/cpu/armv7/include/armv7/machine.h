// The Cortex-A9 machine: one to four cores on one 32-bit little-endian physical bus with memories and device
// windows, the devices on a schedule, each core's interrupt inputs, and the engines that run them.
//
// Time is the core clock: one tick per core cycle (MachineConfig::core_hz), one instruction per cycle. The cores run
// in turn, in slices: every core is brought up to the slice's end before the next slice starts, so they never drift
// apart by more than one slice and the interleave is the same on every engine (which is what lets the engines be
// compared on programs that share memory). A slice ends at quantum_cycles, the requested time, or the next device
// event, whichever is first; a device access that moves an event earlier shortens the slice for the cores still to
// run it. A core that sleeps (WFI, WFE without an event) or yields (a failed STREX, YIELD: it is waiting for the other
// core) spends the rest of the slice idle.
//
// Devices see time through BusHost::now(): the accessing core's cycle, never earlier than the last access's, so a
// core one slice behind another cannot move a device backwards.
//
// The bus maps 4 KB physical pages to RAM, ROM (read directly; writes go to the ROM's controller device, if any) or a
// device window. Each core translates through its MMU (armv7/mmu.h) behind a software TLB: per access kind, 256
// direct-mapped entries holding the host address of a 4 KB page of RAM or ROM, one set for privileged modes and one
// for User, dropped when the translation regime changes. Only aligned accesses take it; an unaligned one goes the slow
// way, which splits it for Normal memory and faults it for Device and Strongly-ordered. Device pages never enter it,
// nor (for writes) do the pages of code an engine has decoded: a write there drops the decoded code first, which is
// what makes code that rewrites itself -- a loader inflating the image it then jumps to -- run right without the
// cache maintenance the real part needs.
//
// Exclusives: each core's local monitor is its CpuState; the global monitors are here, one per core, on a 32-byte
// granule (the A9's CTR.ERG). Any store to a marked granule, by any core, clears them.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/engine.h"
#include "armv7/cpu.h"
#include "armv7/cpu_state.h"
#include "armv7/isa.h"
#include "armv7/jit.h"
#include "armv7/mmu.h"
#include "armv7/profile.h"
#include "common/mmio.h"
#include "common/timed.h"

namespace sim::armv7 {

class Machine;

// The software TLB's entries, at fixed offsets a JIT's generated code can read.
// (in bits no comparison with a page keeps: x86-64 leaves the low ones of a misaligned address in)
inline constexpr uint32_t kSoftInvalidTag = 0x800;
inline constexpr size_t kSoftEntries = 256;
struct SoftTlbEntry {
    uint32_t tag = kSoftInvalidTag;  // the virtual page, or kSoftInvalidTag
    uint32_t phys = 0;               // the physical page
    uint8_t* host = nullptr;         // the host address of the page's first byte
};
static_assert(sizeof(SoftTlbEntry) == 16);
// The same for a device's page, where an access is a call: `page` is the Machine::Page.
inline constexpr size_t kSoftDeviceEntries = 16;
struct SoftDeviceEntry {
    uint32_t tag = kSoftInvalidTag;
    uint32_t phys = 0;
    void* page = nullptr;
};
// A device's counter that can be read without the device, by its virtual address.
struct SoftCounter {
    uint32_t va = 0;
    uint32_t pad = 0;
    const common::FreeRunningCounter* counter = nullptr;  // null: there is none
};
struct SoftTlb {
    std::array<SoftTlbEntry, kSoftEntries> read{};
    std::array<SoftTlbEntry, kSoftEntries> write{};
    std::array<SoftTlbEntry, kSoftEntries> exec{};
    // whether the page of `read`'s or `write`'s entry is Normal memory, which takes an unaligned access
    std::array<bool, kSoftEntries> read_normal{};
    std::array<bool, kSoftEntries> write_normal{};
    std::array<SoftDeviceEntry, kSoftDeviceEntries> device_read{};
    std::array<SoftDeviceEntry, kSoftDeviceEntries> device_write{};
    SoftCounter counter;
};

// Interpreter: decodes as it goes. Block: a decode cache by physical page. Jit: the host's own code (armv7/jit.h),
// or the block engine on a host it has no translator for.
using common::Engine;
using common::engine_name;
using common::parse_engine;

struct MachineConfig {
    unsigned cores = 1;
    uint64_t core_hz = 666'666'667;
    uint64_t quantum_cycles = 1'000;  // a slice: how far one core runs before the next takes its turn
    Engine engine = Engine::Block;
};

struct EngineStatistics {
    uint64_t decoded = 0;      // instructions decoded into the block engine's cache
    uint64_t invalidated = 0;  // code pages dropped because they were written
    uint64_t exceptions = 0;
};

// One core: its state, and the environment the core's templates (armv7/cpu.h) run against.
class Core {
   public:
    Core(Machine& m, unsigned index);
    Core(const Core&) = delete;
    Core& operator=(const Core&) = delete;

    CpuState state;
    const unsigned index;

    // asleep in WFI (woken by an interrupt input) or WFE (and by the event register)
    bool waiting = false;
    bool waiting_for_event = false;
    bool irq = false;
    bool fiq = false;

    // ---- the environment (armv7/cpu.h)
    [[gnu::always_inline]] Fault fetch16(uint32_t va, uint16_t* hw) {
        const SoftTlbEntry& e = soft_->exec[(va >> 12) & kSoftMask];
        if (e.tag == (va & ~0xFFFu)) [[likely]] {
            std::memcpy(hw, e.host + (va & 0xFFE), 2);
            return {};
        }
        uint32_t w = 0;
        const Fault f = fetch_slow(va & ~1u, 2, &w);
        *hw = static_cast<uint16_t>(w);
        return f;
    }
    [[gnu::always_inline]] Fault fetch32(uint32_t va, uint32_t* word) {
        const SoftTlbEntry& e = soft_->exec[(va >> 12) & kSoftMask];
        if (e.tag == (va & ~0xFFFu)) [[likely]] {
            std::memcpy(word, e.host + (va & 0xFFC), 4);
            return {};
        }
        return fetch_slow(va & ~3u, 4, word);
    }
    [[gnu::always_inline]] Fault load(uint32_t va, unsigned size, uint32_t* v, bool user) {
        const SoftTlbEntry& e = soft_->read[(va >> 12) & kSoftMask];
        if (e.tag == (va & ~0xFFFu) && (va & (size - 1)) == 0 && !user) [[likely]] {
            *v = load_le(e.host + (va & 0xFFF), size);
            return {};
        }
        return load_slow(va, size, v, user);
    }
    [[gnu::always_inline]] Fault store(uint32_t va, unsigned size, uint32_t v, bool user);
    bool read_phys(uint32_t pa, uint32_t* v) const;
    Fault exclusive_mark(uint32_t va, unsigned size);
    Fault exclusive_check(uint32_t va, unsigned size, bool* pass);
    void exclusive_clear();
    void translation_changed(bool broadcast);
    void privilege_changed() {
        select_soft_tlb();
    }
    void code_changed() {
        // Decoded code is dropped when the memory under it is written, so an instruction-cache invalidate has
        // nothing left to do.
    }
    void send_event();
    uint64_t cycle_limit() const {
        return limit_;
    }
    bool irq_pending() const {
        return irq;
    }
    bool fiq_pending() const {
        return fiq;
    }
    bool watching() const;
    bool pc_watched(uint32_t pc) const;
    Stop on_exception(Vector v, uint32_t pc);

    // ---- what the machine and the engines use
    // The instruction at `pc` from the decode cache (decoding it on first use).
    Fault next_insn(uint32_t pc, Insn* in, uint32_t* fault_va);
    // Translation for the debugger: no fault taken, no TLB filled.
    bool debug_translate(uint32_t va, uint32_t* pa) const;
    void select_soft_tlb() {
        soft_ = &soft_tlbs_[state.privileged() ? 0 : 1];
    }
    void flush_soft_tlb() {
        soft_tlbs_ = {};
    }
    // Drops the write entries for a page that now holds decoded code.
    void protect_code_page(const uint8_t* host);

    uint64_t limit_ = 0;

   private:
    friend class Machine;
    jit::Context jit_ctx_;
    // The block and its instruction the last slice ended before. It goes on from there: a block of its own for every
    // pc a slice can end at would be most of what is translated.
    struct Resume {
        jit::Block* block = nullptr;
        uint32_t k = 0;
        uint32_t key = 0;
        uint64_t generation = 0;  // JitCache::generation(): the block is still there
    } resume_;
    static constexpr uint32_t kSoftMask = kSoftEntries - 1;

    static uint32_t load_le(const uint8_t* p, unsigned size) {
        switch (size) {
            case 1: return p[0];
            case 2: return uint32_t(p[0]) | (uint32_t(p[1]) << 8);
            default: {
                uint32_t v = 0;
                std::memcpy(&v, p, 4);
                return v;
            }
        }
    }
    static void store_le(uint8_t* p, unsigned size, uint32_t v) {
        for (unsigned i = 0; i < size; ++i) {
            p[i] = static_cast<uint8_t>(v >> (8 * i));
        }
    }

    Fault walk(uint32_t va, Access access, bool user, Translation* t) const;
    Fault fetch_slow(uint32_t va, unsigned size, uint32_t* v);
    Fault load_slow(uint32_t va, unsigned size, uint32_t* v, bool user);
    Fault store_slow(uint32_t va, unsigned size, uint32_t v, bool user);
    // The accesses the inline paths leave out that need no walk: a device's register, an unaligned one within a page of
    // Normal memory, a store while a monitor is set. False: not one of them, nothing done.
    bool load_known(uint32_t va, unsigned size, uint32_t* v);
    bool store_known(uint32_t va, unsigned size, uint32_t v);
    // LDREX, and a STREX that passes, on memory the software TLB holds
    bool load_exclusive_known(uint32_t va, unsigned size, uint32_t* v);
    bool store_exclusive_known(uint32_t va, unsigned size, uint32_t v);
    // one access within a page, translated (`fill`: the soft TLB entry to fill when it is memory; `fill_device`: when
    // it is a device)
    Fault access_one(uint32_t va, unsigned size, uint32_t* v, Access access, bool user, SoftTlbEntry* fill,
                     SoftDeviceEntry* fill_device = nullptr);
    void set_monitor(uint32_t pa);
    static size_t device_slot(uint32_t va) {
        return (va >> 12) % kSoftDeviceEntries;
    }

    Machine& m_;
    std::array<SoftTlb, 2> soft_tlbs_{};  // privileged, User
    SoftTlb* soft_ = &soft_tlbs_[0];
};

class Machine final : public common::BusHost {
   public:
    explicit Machine(MachineConfig config = {});
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    MachineConfig cfg;

    Core& core(unsigned i) {
        return *cores_.at(i);
    }
    const Core& core(unsigned i) const {
        return *cores_.at(i);
    }
    unsigned core_count() const {
        return static_cast<unsigned>(cores_.size());
    }

    // ---- the bus. Bases and sizes are multiples of 4 KB.
    // RAM, zeroed; returns its storage.
    uint8_t* map_ram(uint32_t base, uint32_t size);
    // ROM (flash): read directly; writes go to `controller` (at the offset from `base`), or fault if none.
    uint8_t* map_rom(uint32_t base, uint32_t size, common::MmioDevice* controller = nullptr);
    // Memory already mapped elsewhere (from map_ram), seen again at `base` too: an alias, as a remap makes one.
    void map_alias(uint32_t base, uint32_t size, uint8_t* storage, bool writable = true);
    // A device's register window: offset 0 of the window is `offset` in the device.
    void map(uint32_t base, uint32_t size, common::MmioDevice& device, uint32_t offset = 0);
    // Nothing at [base, base + size) any more (an access there is an external abort).
    void unmap(uint32_t base, uint32_t size);
    // The host address of physical `pa` in RAM or ROM (null for a device page or a hole).
    uint8_t* host(uint32_t pa);
    // Copies `bytes` into RAM/ROM at physical `pa` (a loader's write: no device sees it). False if it is not all there.
    bool load_image(uint32_t pa, const uint8_t* bytes, size_t size);
    // A physical access as bus master `requester` (no MMU; devices see it, with their side effects): a loader or a
    // boot ROM's register writes. False if nothing is there.
    bool bus_read(uint32_t pa, unsigned size, uint32_t* value, unsigned requester = 0);
    bool bus_write(uint32_t pa, unsigned size, uint32_t value, unsigned requester = 0);
    // Memory changed behind the cores (a DMA, a flash controller): drop decoded code there.
    void memory_changed(uint32_t pa, uint32_t size);

    // ---- devices
    // Every access a core or bus_read/bus_write makes to a device window, after it happened: for tracing what
    // firmware touches (what it polls, in what order). Not called for debugger peeks. Costs one test per device
    // access when unset.
    struct DeviceAccess {
        unsigned core;
        uint32_t pa;
        unsigned size;
        bool write;
        uint32_t value;
    };
    std::function<void(const DeviceAccess&)> on_device_access;
    void add(std::shared_ptr<common::Timed> device);
    common::Timed* find(std::string_view name) const;
    const std::vector<std::shared_ptr<common::Timed>>& devices() const {
        return devices_;
    }

    // ---- time (common::BusHost)
    uint64_t now() const override {
        return bus_now_;
    }
    uint64_t hz() const override {
        return cfg.core_hz;
    }
    void reschedule(uint64_t event) override;
    unsigned requester() const override {
        return requester_;
    }
    // The time every core has reached (the end of the last whole slice).
    uint64_t time() const {
        return time_;
    }

    // ---- the cores' interrupt inputs (the GIC drives them)
    void set_irq(unsigned core, bool on);
    void set_fiq(unsigned core, bool on);

    // ---- running
    // Reset: every core (reset_core), every device, the decoded code; memories keep their contents.
    void reset();
    // Runs until time() reaches `until`, or a core stops (a watch, a break, an exit request): stopped_core() says
    // which. A run that stopped part-way through a slice finishes it on the next call.
    Stop run_until(uint64_t until);
    unsigned stopped_core() const {
        return stopped_core_;
    }
    void request_exit() {
        exit_requested_ = true;
        end_slice();
    }
    void clear_exit() {
        exit_requested_ = false;
    }
    void request_break() {
        break_requested_ = true;
        end_slice();
    }

    // Exactly one instruction on core `c`, through the interpreter; asleep, time passes on that core until it wakes,
    // at most `max_ticks`. `executed`: whether an instruction ran. The other cores do not move.
    Stop step_instruction(unsigned c, uint64_t max_ticks, bool* executed);

    // pc watches (virtual addresses, on every core)
    void watch_pc(uint32_t pc, bool on);
    void clear_pc_watches();
    bool pc_watched(uint32_t pc) const;
    bool watching() const {
        return !pc_watches_.empty();
    }
    // Exception vectors that stop the run when taken (the debugger's catch): a Break after the entry.
    void catch_vector(Vector v, bool on);

    // Data watches on virtual addresses, on every core: `fn(va, value, is_write)` for each byte a load or store
    // touches in [begin, end); true stops the run after the instruction (a Break). The watched pages are kept out of
    // the software TLBs, so every engine's accesses there take the checked path. Instruction fetches are not seen.
    struct DataWatch {
        uint64_t begin = 0;
        uint64_t end = 0;  // exclusive
        bool on_read = false;
        bool on_write = true;
        std::function<bool(uint32_t va, uint8_t value, bool write)> fn;
    };
    int add_data_watch(DataWatch watch);
    void remove_data_watch(int id);

    // Debugger access by virtual address, through core `c`'s MMU as it is now (no side effects for memory; a device
    // is peeked). False when it does not translate or nothing is there.
    bool peek(unsigned c, uint32_t va, unsigned size, uint32_t* value);
    bool poke(unsigned c, uint32_t va, unsigned size, uint32_t value);

    const EngineStatistics& stats() const {
        return stats_;
    }
    // Records what runs into `profile` (null: stop) on every core; see armv7/profile.h. While attached the cores
    // run the block engine's loop, whatever the configured engine.
    void set_profile(Profile* profile) {
        profile_ = profile;
    }
    Profile* profile() const {
        return profile_;
    }

    // The JIT's counts (null until the JIT has run).
    const jit::JitStatistics* jit_stats() const {
        return jit_ ? &jit_->stats : nullptr;
    }

    // ---- snapshots: the cores, every memory, every device (in the order they were added)
    struct CoreSnapshot {
        CpuState state;
        bool waiting = false, waiting_for_event = false, irq = false, fiq = false;
        bool monitor = false;
        uint32_t monitor_granule = 0;
    };
    struct Snapshot {
        std::vector<CoreSnapshot> cores;
        std::vector<std::vector<uint8_t>> memories;
        std::vector<uint8_t> devices;
        uint64_t time = 0;
        uint64_t bus_now = 0;
    };
    Snapshot snapshot() const;
    void restore(const Snapshot& snapshot);

   private:
    friend class Core;
    static constexpr uint32_t kGranuleMask = ~uint32_t(31);

    struct Page {
        uint8_t* read = nullptr;   // RAM or ROM
        uint8_t* write = nullptr;  // RAM only
        common::MmioDevice* device = nullptr;
        uint32_t device_offset = 0;  // the page's first byte's offset in the device
    };
    struct PageBlock {
        std::array<Page, 256> pages{};  // 1 MB
    };

    // The block engine's decode cache, by physical page; ARM and Thumb instructions apart (code can be read as
    // either), each allocated on first use.
    struct CodePage {
        std::unique_ptr<std::array<Insn, 1024>> arm;
        std::bitset<1024> arm_valid;
        std::unique_ptr<std::array<Insn, 2048>> thumb;
        std::bitset<2048> thumb_valid;
    };

    struct Monitor {
        bool valid = false;
        uint32_t granule = 0;
    };

    uint8_t* allocate(uint32_t size);
    Page* page(uint32_t pa);
    Page& page_for_map(uint32_t pa);
    void mapping_changed(uint32_t base, uint32_t size);
    uint32_t device_read(Page& p, uint32_t pa, unsigned size, uint64_t at);
    void device_write(Page& p, uint32_t pa, unsigned size, uint32_t value, uint64_t at);
    void access_time(uint64_t at) {
        if (at > bus_now_) {
            bus_now_ = at;
        }
    }
    void stored(uint32_t pa) {
        if (monitors_set_ != 0) {
            clear_monitors(pa);
        }
        if (code_pages_.test(pa >> 12)) {
            code_written(pa);
        }
    }
    void clear_monitors(uint32_t pa);
    void flush_all_soft_tlbs();
    void code_written(uint32_t pa);
    void drop_code_page(uint32_t page);
    void drop_decoded_code();
    CodePage* code_page(uint32_t pa);
    void end_slice() {
        slice_end_ = time_;
        for (auto& c : cores_) {
            c->limit_ = 0;
        }
    }
    bool wakes(const Core& c) const;
    Stop run_core_to(Core& c);
    Stop run_engine(Core& c);
    Stop run_jit(Core& c);
    Stop run_profiled(Core& c);
    // the page the pc translates to, through the exec soft TLB (a fetch fills it)
    const SoftTlbEntry* jit_page(Core& c);
    jit::Block* jit_block(Core& c);
    static bool jit_quick(jit::Context* ctx, uint32_t va, uint32_t size, jit::Quick kind, uint32_t* value,
                          bool* leave);
    bool jit_must_leave(const Core& c, const jit::Context& ctx) const {
        return jit_dropped_ || ctx.budget < ctx.block_end || (c.fiq && (c.state.cpsr & kCpsrF) == 0) ||
               (c.irq && (c.state.cpsr & kCpsrI) == 0);
    }
    static uint32_t jit_step(jit::Context* ctx, const Insn* insn, uint32_t pc, uint32_t k);

    std::vector<std::unique_ptr<Core>> cores_;
    std::array<std::unique_ptr<PageBlock>, 4096> blocks_{};
    // calloc'd, so a large memory (a gigabyte of DDR) costs only the pages that are touched
    struct Free {
        void operator()(uint8_t* p) const {
            std::free(p);
        }
    };
    std::vector<std::unique_ptr<uint8_t, Free>> storage_;
    std::vector<uint32_t> storage_sizes_;
    std::vector<std::shared_ptr<common::Timed>> devices_;
    common::Schedule schedule_;

    std::vector<Monitor> monitors_;
    unsigned monitors_set_ = 0;

    std::bitset<(size_t(1) << 20)> code_pages_;  // physical 4 KB pages with decoded code
    std::unordered_map<uint32_t, CodePage> code_;
    uint32_t last_code_page_ = ~0u;
    CodePage* last_code_ = nullptr;

    uint64_t time_ = 0;       // every core has reached it
    uint64_t slice_end_ = 0;  // the slice in progress runs the cores to here
    unsigned next_core_ = 0;  // the next core to run in the slice in progress
    uint64_t bus_now_ = 0;
    unsigned requester_ = 0;
    unsigned stopped_core_ = 0;
    bool exit_requested_ = false;
    bool break_requested_ = false;
    std::vector<uint32_t> pc_watches_;
    std::vector<std::pair<int, DataWatch>> data_watches_;
    int next_data_watch_ = 1;
    bool watched_page(uint32_t va) const;
    void check_data_watch(uint32_t va, unsigned size, uint32_t value, bool write);
    uint32_t caught_vectors_ = 0;
    bool caught_ = false;
    EngineStatistics stats_;
    std::unique_ptr<jit::JitCache> jit_;
    bool jit_dropped_ = false;  // code was dropped while a block ran
    Stop jit_stop_;             // what a step helper's instruction returned, when it ended the run
    bool jit_fallback_warned_ = false;
    Profile* profile_ = nullptr;
};

inline Fault Core::store(uint32_t va, unsigned size, uint32_t v, bool user) {
    const SoftTlbEntry& e = soft_->write[(va >> 12) & kSoftMask];
    if (e.tag == (va & ~0xFFFu) && (va & (size - 1)) == 0 && !user) [[likely]] {
        if (m_.monitors_set_ != 0) {
            m_.clear_monitors(e.phys | (va & 0xFFF));
        }
        store_le(e.host + (va & 0xFFF), size, v);
        return {};
    }
    return store_slow(va, size, v, user);
}

}  // namespace sim::armv7
