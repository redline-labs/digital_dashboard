// The machine's data accesses that are not simply let through: what is refused, and what defects, hooks and the cache's
// own contents make of the others.
#include <algorithm>

#include "mcore/jit.h"
#include "mcore/machine.h"
#include "mcore/mpu.h"

namespace sim::mcore {

namespace {

// Where a chip of this family has its interrupt controller, for whose page the MPU says if the core waits for stores.
constexpr uint32_t kInterruptControllerPage = 0xE1'0000;

// What each page permits by the MPU (or all), the map's holes and the flash. In one pass without a branch, which the
// compiler makes vectors of: there are 4 M pages.
template <bool kMpu, bool kHoles, bool kRoms>
void base_permissions(std::span<uint8_t> pages, const uint8_t* permitted, const uint8_t* holes, const uint8_t* roms,
                      uint8_t slow) {
    for (size_t i = 0; i < pages.size(); i++) {
        uint8_t page = kMpu ? permitted[i] & access::kAll : access::kAll;
        if constexpr (kHoles) {
            page = holes[i] != 0 ? uint8_t((page & access::kExecute) | slow) : page;
        }
        if constexpr (kRoms) {
            page = roms[i] != 0 ? uint8_t(page & ~access::kWrite) : page;
        }
        pages[i] = page;
    }
}

}  // namespace

// ---------------------------------------------------------------------- the pages

void Machine::rebuild_pages() {
    const uint8_t* const permitted = mpu_on_ ? mpu_->permissions().data() : nullptr;
    const uint8_t* const holes = hole_pages_.empty() ? nullptr : hole_pages_.data();
    const uint8_t* const roms = rom_pages_.empty() ? nullptr : rom_pages_.data();
    using Pass = void (*)(std::span<uint8_t>, const uint8_t*, const uint8_t*, const uint8_t*, uint8_t);
    static constexpr Pass kPasses[2][2][2] = {
        {{base_permissions<false, false, false>, base_permissions<false, false, true>},
         {base_permissions<false, true, false>, base_permissions<false, true, true>}},
        {{base_permissions<true, false, false>, base_permissions<true, false, true>},
         {base_permissions<true, true, false>, base_permissions<true, true, true>}},
    };
    kPasses[permitted != nullptr][holes != nullptr][roms != nullptr](pages_, permitted, holes, roms, kSlow);

    const auto close = [this](const std::vector<uint32_t>& pages, uint8_t flags) {
        for (const uint32_t page : pages) {
            pages_[page] = uint8_t((pages_[page] & access::kExecute) | flags);
        }
    };
    close(read_hook_pages_, kSlow);
    close(planted_pages_, kSlow);
    close(bus_error_pages_, kSlow);
    close(supervisor_pages_, kSlow);
    close(data_hook_pages_, kSlow | kHooked);
    if (jit_ != nullptr) {
        jit_->pages_changed();
    }
}

// The map can have changed between two runs.
void Machine::sync_map() {
    if (map_generation_ != mem.generation()) {
        map_generation_ = mem.generation();
        hole_pages_ = mem.unmapped_pages();
        rom_pages_ = mem.rom_pages();
        rebuild_pages();
    }
}

void Machine::mpu_changed(Mpu* mpu) {
    mpu_ = mpu;
    mpu_on_ = mpu->enabled();
    stores_wait_ = mpu_on_ && mpu->stores_wait(kInterruptControllerPage);
    cost.mpu_enabled = mpu_on_;
    // (a restored snapshot mostly has the same)
    const uint64_t state = mpu_on_ ? mpu->fingerprint() : 0;
    if (state != mpu_state_) {
        mpu_state_ = state;
        forget_decoded();
        rebuild_pages();
    }
}

// ---------------------------------------------------------------------- refused accesses

void Machine::access_fault(uint32_t number, AccessCause cause, uint32_t address, uint8_t kind, uint32_t pc) {
    // An address in no region has exceptions of its own (measured).
    if (cause == AccessCause::NoRegion) {
        number = kind == access::kExecute ? vector::kNoRegionFetch : vector::kNoRegionData;
    }
    // The MPU's status has every access error, also a transfer error, and also while it is off (measured).
    if (number != vector::kMisaligned && mpu_ != nullptr) {
        mpu_->record(cause, address, kind, (cpu.psr & psr::kS) != 0);
    }
    fault_vector_ = error_vector(number);
    records_.access_fault_count++;
    if (records_.access_faults.size() < kKeptFaults) {
        records_.access_faults.push_back(
            {.at = now(), .vector = fault_vector_, .cause = cause, .pc = pc, .address = address, .kind = kind});
    }
    pending = event(kAccessFault, pc);
    pending.value = address;
}

bool Machine::refused(uint32_t address, unsigned size, uint8_t kind, uint32_t pc) {
    if ((address & (size - 1)) != 0 && (cpu.psr & psr::kMm) == 0) {
        access_fault(vector::kMisaligned, AccessCause::None, address, kind, pc);
        return true;
    }
    if (mpu_on_ && !literal_read_) {
        // (a misaligned one can end in the next region, which refuses all of it)
        for (const uint32_t at : {address, address + size - 1}) {
            const AccessCause cause = mpu_->check(at, kind, (cpu.psr & psr::kS) != 0);
            if (cause != AccessCause::None) {
                access_fault(vector::kAccessError, cause, address, kind, pc);
                return true;
            }
        }
    }
    if (!bus_errors_.empty() && take_bus_error(address, size, kind)) {
        access_fault(vector::kAccessError, AccessCause::None, address, kind, pc);
        return true;
    }
    return user_at_supervisor_registers(address, size, kind, pc) || refused_by_map(address, size, kind, pc);
}

bool Machine::user_at_supervisor_registers(uint32_t address, unsigned size, uint8_t kind, uint32_t pc) {
    if ((cpu.psr & psr::kS) != 0) {
        return false;
    }
    for (const SupervisorRange& range : supervisor_ranges_) {
        if (address < range.end && uint64_t{address} + size > range.begin &&
            (range.own == nullptr || range.own->refuses_user_access(address - range.base, size))) {
            access_pc_ = pc;
            mem.report(BadAccessKind::UserToSupervisor, BadAccessReaction::AccessError, address, size,
                       kind == access::kWrite, range.device->name());
            access_fault(vector::kAccessError, AccessCause::None, address, kind, pc);
            return true;
        }
    }
    return false;
}

// Nothing there, or a store into the flash that no program or erase sequence takes, is a transfer error.
bool Machine::refused_by_map(uint32_t address, unsigned size, uint8_t kind, uint32_t pc) {
    const uint32_t page = address >> kPageShift;
    const bool write = kind == access::kWrite;
    const bool usual = (address & (size - 1)) == 0 && (hole_pages_.empty() || hole_pages_[page] == 0) &&
                       (!write || rom_pages_.empty() || rom_pages_[page] == 0);
    if (usual) {
        return false;
    }
    access_pc_ = pc;
    switch (mem.reach(address, size, write)) {
        case MemoryMap::Reach::Plain:
        case MemoryMap::Reach::FlashWrite:
            return false;
        case MemoryMap::Reach::Straddle:
            mem.report(BadAccessKind::RegionStraddle, BadAccessReaction::Split, address, size, write, "two regions");
            return false;
        case MemoryMap::Reach::RomWrite:
            mem.report(BadAccessKind::RomWrite, BadAccessReaction::AccessError, address, size, write, "flash");
            break;
        case MemoryMap::Reach::Unmapped:
            mem.report(BadAccessKind::Unmapped, BadAccessReaction::AccessError, address, size, write, "no region");
            break;
    }
    access_fault(vector::kAccessError, AccessCause::None, address, kind, pc);
    return true;
}

void Machine::add_bus_error(const BusError& error) {
    if (error.end <= error.begin) {
        return;
    }
    bus_errors_.push_back(error);
    for (uint32_t page = error.begin >> kPageShift; page <= (error.end - 1) >> kPageShift; page++) {
        bus_error_pages_.push_back(page);
    }
    rebuild_pages();
}

bool Machine::take_bus_error(uint32_t address, unsigned size, uint8_t kind) {
    const uint64_t t = now();
    for (BusError& error : bus_errors_) {
        if (error.left > 0 && (error.kinds & kind) != 0 && address < error.end &&
            uint64_t{address} + size > error.begin && t >= error.from && t < error.until) {
            error.left--;
            records_.bus_error_count++;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------- the accesses

uint32_t Machine::read_checked(uint32_t address, unsigned size, uint32_t pc) {
    if (refused(address, size, access::kRead, pc)) {
        return 0;
    }
    access_pc_ = pc;
    if (on_read) {
        on_read(address, size, pc);
    }
    uint32_t value = mem.read(address, size);
    if ((pages_[address >> kPageShift] & kSlow) != 0) {
        if (!planted_pages_.empty()) {
            read_through_cache(address, size, value);
        }
        if (read_hook_) {
            read_hook_(address, size, value);
        }
    }
    // (last, so that it sees what the core gets)
    if (address < snoop_below_) {
        snoop_(address, size, value);
    }
    if (recorder_ != nullptr) {
        record_access(pc, address, size, false);
    }
    if (has_data_hook(address, size)) {
        call_data_hooks({.address = address,
                         .size = uint8_t(size),
                         .kind = access::kRead,
                         .pc = pc,
                         .value = value,
                         .old_value = value});
    }
    if (irq_check_) {
        after_load(pc);
    }
    return value;
}

void Machine::write_checked(uint32_t address, unsigned size, uint32_t value, uint32_t pc) {
    if (refused(address, size, access::kWrite, pc)) {
        return;
    }
    if (!has_data_hook(address, size)) {
        if (!planted_pages_.empty()) {
            store_through_cache(address, size, value);
        }
        write_open(address, size, value, pc);
        return;
    }
    uint32_t old_value = 0;
    for (unsigned i = 0; i < size; i++) {
        const uint8_t* const byte = mem.direct_read_byte(address + i);
        old_value = (old_value << 8) | (byte != nullptr ? *byte : 0u);
    }
    if (!planted_pages_.empty()) {
        store_through_cache(address, size, value);
    }
    write_open(address, size, value, pc);
    call_data_hooks({.address = address,
                     .size = uint8_t(size),
                     .kind = access::kWrite,
                     .pc = pc,
                     .value = value,
                     .old_value = old_value});
}

// The access has changed the interrupts or moved an event: the quantum ends after the instruction, unless the look can
// be made here. An ldm, ldq, stm or stq first accesses all its words. lrw, jmpi and jsri, which read a literal, go on
// to the next look.
void Machine::after_load(uint32_t pc) {
    if (!literal_read_) {
        after_store(pc);
    }
}

void Machine::after_store(uint32_t pc) {
    if (register_list_ || !looked_in_place()) {
        pending = event(kResumeNext, pc);
    }
}

// ---------------------------------------------------------------------- hooks

void Machine::set_read_hook(std::vector<uint32_t> pages,
                            std::function<void(uint32_t address, unsigned size, uint32_t& value)> hook) {
    read_hook_ = std::move(hook);
    if (pages != read_hook_pages_) {
        read_hook_pages_ = std::move(pages);
        rebuild_pages();
    }
}

void Machine::set_snoop(Snoop snoop, uint64_t below) {
    snoop_ = std::move(snoop);
    snoop_below_ = snoop_ ? below : 0;
    if (jit_ != nullptr) {
        jit_->listeners_changed();
    }
}

int Machine::on_data(uint64_t begin, uint64_t end, uint8_t kinds, DataHook hook) {
    const int id = next_data_hook_++;
    end = std::min(end, uint64_t{1} << 32);
    data_hooks_.push_back({.id = id, .begin = begin, .end = end, .kinds = kinds, .hook = std::move(hook)});
    for (uint64_t page = begin >> kPageShift; page << kPageShift < end; page++) {
        data_hook_pages_.push_back(uint32_t(page));
    }
    rebuild_pages();
    return id;
}

int Machine::add_data_watch(common::DataWatch watch) {
    const auto kinds = uint8_t((watch.on_read ? access::kRead : 0) | (watch.on_write ? access::kWrite : 0));
    const uint64_t begin = watch.begin;
    const uint64_t end = watch.end;
    return on_data(begin, end, kinds, [watch = std::move(watch)](Machine& m, const DataAccess& a) {
        const bool write = a.kind == access::kWrite;
        for (unsigned i = 0; i < a.size; i++) {
            const uint32_t at = a.address + i;
            const auto byte = uint8_t(a.value >> (8 * (a.size - 1 - i)));
            if (watch.covers(at, write) && watch.fn && watch.fn(at, byte, write)) {
                m.request_break();
            }
        }
    });
}

void Machine::remove_data_watch(int id) {
    std::erase_if(data_hooks_, [id](const DataHookEntry& entry) { return entry.id == id; });
    data_hook_pages_.clear();
    for (const DataHookEntry& entry : data_hooks_) {
        for (uint64_t page = entry.begin >> kPageShift; page << kPageShift < entry.end; page++) {
            data_hook_pages_.push_back(uint32_t(page));
        }
    }
    rebuild_pages();
}

void Machine::call_data_hooks(const DataAccess& a) {
    for (const DataHookEntry& entry : data_hooks_) {
        if ((entry.kinds & a.kind) != 0 && a.address < entry.end && uint64_t{a.address} + a.size > entry.begin) {
            entry.hook(*this, a);
        }
    }
}

// ---------------------------------------------------------------------- the cache's contents

// What the JIT made was for the other mode.
void Machine::cache_mode_changed() {
    blocks_.drop_all();
}

// A line that the program has written through the cache's registers, and whose tag is valid, can differ from memory:
// the accesses to its page go by the cache.
void Machine::cache_lines_changed() {
    std::vector<uint32_t> pages;
    for (uint32_t index = 0; index < cache::kTagCount; index++) {
        if (cost.state.planted[index] != 0) {
            const uint32_t line = cache::line_address(cost.state.tags[index], index / cache::kWays);
            if (line != cache::kNoAddress && cost.cacheable(line)) {
                pages.push_back(line >> kPageShift);
            }
        }
    }
    std::ranges::sort(pages);
    const auto repeated = std::ranges::unique(pages);
    pages.erase(repeated.begin(), repeated.end());
    if (pages != planted_pages_) {
        planted_pages_ = std::move(pages);
        rebuild_pages();
    }
}

void Machine::restore_cost_state(const CostState& state) {
    const CacheMode before = cost.mode();
    cost.state = state;
    cost.rebuild_presence();
    cache_lines_changed();
    if (cost.mode() != before) {
        cache_mode_changed();
    }
}

void Machine::read_through_cache(uint32_t address, unsigned size, uint32_t& value) const {
    for (unsigned i = 0; i < size; i++) {
        const uint32_t at = address + i;
        if (const int way = cost.planted_hit(at); way >= 0) {
            const uint32_t offset = cache::data_offset(cache::set_of(at), uint32_t(way)) + at % cache::kLineBytes;
            const uint32_t shift = 8 * (size - 1 - i);
            value = (value & ~(0xFFu << shift)) | (uint32_t{cost.state.data[offset]} << shift);
        }
    }
}

// (it is written through)
void Machine::store_through_cache(uint32_t address, unsigned size, uint32_t value) {
    for (unsigned i = 0; i < size; i++) {
        const uint32_t at = address + i;
        if (const int way = cost.planted_hit(at); way >= 0) {
            const uint32_t offset = cache::data_offset(cache::set_of(at), uint32_t(way)) + at % cache::kLineBytes;
            cost.state.data[offset] = uint8_t(value >> (8 * (size - 1 - i)));
        }
    }
}

}  // namespace sim::mcore
