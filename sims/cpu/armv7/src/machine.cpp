#include "armv7/machine.h"

#include <new>

#include <algorithm>
#include <utility>

#include <spdlog/spdlog.h>

namespace sim::armv7 {

namespace {

// Context::vfp for the CpuState as it is.
inline uint32_t vfp_gate(const CpuState& s) {
    constexpr uint32_t kHostMode = 0x03C00000u;  // DN, FZ, RMode
    if (!vfp_enabled(s, false)) {
        return 0;
    }
    return 1u << jit::kVfpEnabledBit | ((s.fpscr & kHostMode) == 0 ? 1u << jit::kVfpNativeBit : 0u);
}

constexpr uint32_t kPage = 0x1000;

// The entry of `set` for `va`, when the access fills any.
SoftTlbEntry* fill_at(std::array<SoftTlbEntry, kSoftEntries>& set, uint32_t va, const SoftTlbEntry* fill) {
    return fill ? &set[(va >> 12) % kSoftEntries] : nullptr;
}

bool on_page(const SoftTlbEntry* e, uint32_t pa) {
    return e && e->phys == (pa & ~0xFFFu);
}

Fault external() {
    return {fs::kExternal, 0};
}

}  // namespace

// ================================================================================================== Core

Core::Core(Machine& m, unsigned i) : index(i), m_(m) {
    reset_core(state, i);
}

bool Core::read_phys(uint32_t pa, uint32_t* v) const {
    // a table walk's read: memory only (a descriptor in a device window is an external abort on the walk)
    Machine::Page* p = m_.page(pa);
    if (!p || !p->read || (pa & 0xFFF) > kPage - 4) {
        return false;
    }
    std::memcpy(v, p->read + (pa & 0xFFF), 4);
    return true;
}

Fault Core::walk(uint32_t va, Access access, bool user, Translation* t) const {
    return translate(state, va, access, user, [this](uint32_t pa, uint32_t* v) { return read_phys(pa, v); }, t);
}

bool Core::debug_translate(uint32_t va, uint32_t* pa) const {
    Translation t;
    if (walk(va, Access::Read, false, &t)) {
        return false;
    }
    *pa = t.pa;
    return true;
}

Fault Core::access_one(uint32_t va, unsigned size, uint32_t* v, Access access, bool user, SoftTlbEntry* fill,
                       SoftDeviceEntry* fill_device) {
    Translation t;
    if (const Fault f = walk(va, access, user, &t); f) {
        return f;
    }
    Machine::Page* p = m_.page(t.pa);
    const uint64_t at = state.cycles;
    switch (access) {
        case Access::Execute:
        case Access::Read:
            if (p && p->read) {
                *v = load_le(p->read + (t.pa & 0xFFF), size);
                if (access == Access::Read && !m_.data_watches_.empty()) {
                    m_.check_data_watch(va, size, *v, false);
                    if (m_.watched_page(va)) {
                        fill = nullptr;  // a watched page stays on this path
                    }
                }
                if (fill) {
                    *fill = SoftTlbEntry{va & ~0xFFFu, t.pa & ~0xFFFu, p->read};
                    if (access == Access::Read) {
                        soft_->read_normal[(va >> 12) & kSoftMask] = t.type == MemType::Normal;
                    }
                }
                return {};
            }
            if (p && p->device && access == Access::Read) {
                if (fill_device && m_.data_watches_.empty()) {
                    *fill_device = SoftDeviceEntry{va & ~0xFFFu, t.pa & ~0xFFFu, p};
                    const common::FreeRunningCounter* counter = p->device->free_running();
                    if (counter && counter->offset - p->device_offset < kPage) {
                        soft_->counter = {.va = (va & ~0xFFFu) + (counter->offset - p->device_offset),
                                          .counter = counter};
                    }
                }
                m_.requester_ = index;
                *v = m_.device_read(*p, t.pa, size, at);
                if (!m_.data_watches_.empty()) {
                    m_.check_data_watch(va, size, *v, false);
                }
                return {};
            }
            return external();
        case Access::Write:
            if (!m_.data_watches_.empty() && (p && (p->write || p->device))) {
                m_.check_data_watch(va, size, *v, true);
                if (m_.watched_page(va)) {
                    fill = nullptr;
                }
            }
            if (p && p->write) {
                m_.stored(t.pa);
                store_le(p->write + (t.pa & 0xFFF), size, *v);
                if (fill && !m_.code_pages_.test(t.pa >> 12)) {
                    *fill = SoftTlbEntry{va & ~0xFFFu, t.pa & ~0xFFFu, p->write};
                    soft_->write_normal[(va >> 12) & kSoftMask] = t.type == MemType::Normal;
                }
                return {};
            }
            if (p && p->device) {
                if (fill_device && m_.data_watches_.empty()) {
                    *fill_device = SoftDeviceEntry{va & ~0xFFFu, t.pa & ~0xFFFu, p};
                }
                m_.stored(t.pa);
                m_.requester_ = index;
                m_.device_write(*p, t.pa, size, *v, at);
                return {};
            }
            return external();
    }
    return external();
}

Fault Core::fetch_slow(uint32_t va, unsigned size, uint32_t* v) {
    return access_one(va, size, v, Access::Execute, !state.privileged(), &soft_->exec[(va >> 12) & kSoftMask]);
}

bool Core::load_known(uint32_t va, unsigned size, uint32_t* v) {
    const uint32_t page = va & ~0xFFFu;
    if ((va & (size - 1)) == 0) {
        const SoftDeviceEntry& d = soft_->device_read[device_slot(va)];
        if (d.tag != page) {
            return false;
        }
        m_.requester_ = index;
        *v = m_.device_read(*static_cast<Machine::Page*>(d.page), d.phys | (va & 0xFFF), size, state.cycles);
        return true;
    }
    const size_t slot = (va >> 12) & kSoftMask;
    const SoftTlbEntry& e = soft_->read[slot];
    if (e.tag != page || !soft_->read_normal[slot] || (va & 0xFFF) + size > kPage) {
        return false;
    }
    *v = load_le(e.host + (va & 0xFFF), size);
    return true;
}

bool Core::store_known(uint32_t va, unsigned size, uint32_t v) {
    const uint32_t page = va & ~0xFFFu;
    const bool aligned = (va & (size - 1)) == 0;
    const size_t slot = (va >> 12) & kSoftMask;
    const SoftTlbEntry& e = soft_->write[slot];
    if (e.tag == page) {
        if (!aligned && (!soft_->write_normal[slot] || (va & 0xFFF) + size > kPage)) {
            return false;
        }
        const uint32_t pa = e.phys | (va & 0xFFF);
        if (m_.monitors_set_ != 0) {
            m_.clear_monitors(pa);
            m_.clear_monitors(pa + size - 1);
        }
        store_le(e.host + (va & 0xFFF), size, v);
        return true;
    }
    const SoftDeviceEntry& d = soft_->device_write[device_slot(va)];
    if (!aligned || d.tag != page) {
        return false;
    }
    const uint32_t pa = d.phys | (va & 0xFFF);
    m_.stored(pa);
    m_.requester_ = index;
    m_.device_write(*static_cast<Machine::Page*>(d.page), pa, size, v, state.cycles);
    return true;
}

bool Core::load_exclusive_known(uint32_t va, unsigned size, uint32_t* v) {
    const SoftTlbEntry& e = soft_->read[(va >> 12) & kSoftMask];
    if (e.tag != (va & (~0xFFFu | (size - 1)))) {
        return false;
    }
    *v = load_le(e.host + (va & 0xFFF), size);
    set_monitor(e.phys | (va & 0xFFF));
    return true;
}

bool Core::store_exclusive_known(uint32_t va, unsigned size, uint32_t v) {
    const SoftTlbEntry& e = soft_->write[(va >> 12) & kSoftMask];
    if (e.tag != (va & (~0xFFFu | (size - 1)))) {
        return false;
    }
    const uint32_t pa = e.phys | (va & 0xFFF);
    const Machine::Monitor& mon = m_.monitors_[index];
    if (!mon.valid || mon.granule != (pa & Machine::kGranuleMask)) {
        return false;  // it fails, which ends this core's turn
    }
    exclusive_clear();
    if (m_.monitors_set_ != 0) {
        m_.clear_monitors(pa);
    }
    store_le(e.host + (va & 0xFFF), size, v);
    return true;
}

Fault Core::load_slow(uint32_t va, unsigned size, uint32_t* v, bool user) {
    if (!user && load_known(va, size, v)) {
        return {};
    }
    const bool as_user = user || !state.privileged();
    // only the set for the mode the core is in is filled: an LDRT from a privileged mode goes this way every time
    SoftTlbEntry* fill = user && state.privileged() ? nullptr : &soft_->read[(va >> 12) & kSoftMask];
    if ((va & (size - 1)) == 0) {
        return access_one(va, size, v, Access::Read, as_user, fill,
                          fill ? &soft_->device_read[device_slot(va)] : nullptr);
    }
    // Unaligned: Normal memory takes it (byte by byte, each translated); Device and Strongly-ordered fault.
    Translation t;
    if (const Fault f = walk(va, Access::Read, as_user, &t); f) {
        return f;
    }
    if (t.type != MemType::Normal) {
        return {fs::kAlignment, 0};
    }
    uint32_t r = 0;
    for (unsigned i = 0; i < size; ++i) {
        uint32_t b = 0;
        // (filling: the next one on this page is quick)
        if (const Fault f = access_one(va + i, 1, &b, Access::Read, as_user, fill_at(soft_->read, va + i, fill)); f) {
            return f;
        }
        r |= (b & 0xFF) << (8 * i);
    }
    *v = r;
    return {};
}

Fault Core::store_slow(uint32_t va, unsigned size, uint32_t v, bool user) {
    if (!user && store_known(va, size, v)) {
        return {};
    }
    const bool as_user = user || !state.privileged();
    SoftTlbEntry* fill = user && state.privileged() ? nullptr : &soft_->write[(va >> 12) & kSoftMask];
    if ((va & (size - 1)) == 0) {
        return access_one(va, size, &v, Access::Write, as_user, fill,
                          fill ? &soft_->device_write[device_slot(va)] : nullptr);
    }
    Translation t;
    if (const Fault f = walk(va, Access::Write, as_user, &t); f) {
        return f;
    }
    if (t.type != MemType::Normal) {
        return {fs::kAlignment, 0};
    }
    // every byte translated before any is written, so a fault leaves memory unchanged
    for (unsigned i = 1; i < size; ++i) {
        Translation tb;
        if (const Fault f = walk(va + i, Access::Write, as_user, &tb); f) {
            return f;
        }
    }
    for (unsigned i = 0; i < size; ++i) {
        uint32_t b = (v >> (8 * i)) & 0xFF;
        if (const Fault f = access_one(va + i, 1, &b, Access::Write, as_user, fill_at(soft_->write, va + i, fill)); f) {
            return f;
        }
    }
    return {};
}

Fault Core::exclusive_mark(uint32_t va, unsigned size) {
    (void)size;
    Translation t;
    if (const Fault f = walk(va, Access::Read, !state.privileged(), &t); f) {
        return f;
    }
    set_monitor(t.pa);
    return {};
}

void Core::set_monitor(uint32_t pa) {
    Machine::Monitor& mon = m_.monitors_[index];
    if (!mon.valid) {
        m_.monitors_set_++;
    }
    mon = {true, pa & Machine::kGranuleMask};
}

Fault Core::exclusive_check(uint32_t va, unsigned size, bool* pass) {
    (void)size;
    Translation t;
    if (const Fault f = walk(va, Access::Write, !state.privileged(), &t); f) {
        return f;
    }
    Machine::Monitor& mon = m_.monitors_[index];
    *pass = mon.valid && mon.granule == (t.pa & Machine::kGranuleMask);
    exclusive_clear();
    return {};
}

void Core::exclusive_clear() {
    Machine::Monitor& mon = m_.monitors_[index];
    if (mon.valid) {
        mon.valid = false;
        m_.monitors_set_--;
    }
}

void Core::translation_changed(bool broadcast) {
    if (broadcast) {
        m_.flush_all_soft_tlbs();
    } else {
        flush_soft_tlb();
    }
    select_soft_tlb();
}

void Core::send_event() {
    for (auto& c : m_.cores_) {
        c->state.event = true;
    }
}

bool Core::watching() const {
    return m_.watching();
}

bool Core::pc_watched(uint32_t pc) const {
    return m_.pc_watched(pc);
}

Stop Core::on_exception(Vector v, uint32_t pc) {
    m_.stats_.exceptions++;
    const unsigned n = unsigned(v) >> 2;
    if ((m_.caught_vectors_ >> n) & 1) {
        m_.caught_ = true;
        return Stop{StopKind::Break, pc, unsigned(v)};
    }
    return {};
}

void Core::protect_code_page(const uint8_t* host) {
    for (SoftTlb& t : soft_tlbs_) {
        for (SoftTlbEntry& w : t.write) {
            if (w.tag != kSoftInvalidTag && w.host == host) {
                w = SoftTlbEntry{};
            }
        }
    }
}

Fault Core::next_insn(uint32_t pc, Insn* in, uint32_t* fault_va) {
    // the physical page, through the exec soft TLB (filled by a fetch)
    const SoftTlbEntry* e = &soft_->exec[(pc >> 12) & kSoftMask];
    if (e->tag != (pc & ~0xFFFu)) {
        uint32_t w = 0;
        *fault_va = pc;
        if (const Fault f = fetch_slow(pc & ~1u, 2, &w); f) {
            return f;
        }
        if (e->tag != (pc & ~0xFFFu)) {
            // not memory the TLB can hold (a ROM controller page is still memory; this is a hole): decode directly
            return fetch_decode(state, *this, pc, in, fault_va);
        }
    }
    const uint32_t pa = e->phys | (pc & 0xFFF);
    Machine::CodePage* cp = m_.code_page(pa);
    if (!state.thumb()) {
        auto& arm = cp->arm;
        if (!arm) {
            arm = std::make_unique<std::array<Insn, 1024>>();
        }
        const size_t k = (pa & 0xFFF) >> 2;
        if (!cp->arm_valid.test(k)) {
            uint32_t w = 0;
            std::memcpy(&w, e->host + (pc & 0xFFC), 4);
            (*arm)[k] = decode_arm(w);
            cp->arm_valid.set(k);
            m_.stats_.decoded++;
        }
        *in = (*arm)[k];
        return {};
    }
    const size_t k = (pa & 0xFFF) >> 1;
    if ((pa & 0xFFF) == 0xFFE) {
        // a 32-bit instruction here would straddle two pages, and its cached decode would go stale with the second
        return fetch_decode(state, *this, pc, in, fault_va);
    }
    auto& thumb = cp->thumb;
    if (!thumb) {
        thumb = std::make_unique<std::array<Insn, 2048>>();
    }
    if (!cp->thumb_valid.test(k)) {
        uint16_t first = 0, second = 0;
        std::memcpy(&first, e->host + (pc & 0xFFE), 2);
        if (thumb_is_32bit(first)) {
            std::memcpy(&second, e->host + (pc & 0xFFE) + 2, 2);
        }
        (*thumb)[k] = decode_thumb(first, second);
        cp->thumb_valid.set(k);
        m_.stats_.decoded++;
    }
    *in = (*thumb)[k];
    return {};
}

// ================================================================================================ Machine

Machine::Machine(MachineConfig config) : cfg(config) {
    const unsigned n = std::clamp(cfg.cores, 1u, 4u);
    for (unsigned i = 0; i < n; ++i) {
        cores_.push_back(std::make_unique<Core>(*this, i));
    }
    monitors_.resize(n);
}

Machine::~Machine() = default;

// ------------------------------------------------------------------------------------------------ the bus

Machine::Page* Machine::page(uint32_t pa) {
    PageBlock* b = blocks_[pa >> 20].get();
    return b ? &b->pages[(pa >> 12) & 0xFF] : nullptr;
}

Machine::Page& Machine::page_for_map(uint32_t pa) {
    std::unique_ptr<PageBlock>& b = blocks_[pa >> 20];
    if (!b) {
        b = std::make_unique<PageBlock>();
    }
    return b->pages[(pa >> 12) & 0xFF];
}

void Machine::mapping_changed(uint32_t base, uint32_t size) {
    flush_all_soft_tlbs();
    for (uint64_t at = base; at < uint64_t(base) + size; at += kPage) {
        if (code_pages_.test(at >> 12)) {
            drop_code_page(uint32_t(at >> 12));
        }
    }
}

uint8_t* Machine::allocate(uint32_t size) {
    auto* mem = static_cast<uint8_t*>(std::calloc(size, 1));
    if (!mem) {
        throw std::bad_alloc();
    }
    storage_.emplace_back(mem);
    storage_sizes_.push_back(size);
    return mem;
}

uint8_t* Machine::map_ram(uint32_t base, uint32_t size) {
    uint8_t* mem = allocate(size);
    map_alias(base, size, mem, true);
    return mem;
}

uint8_t* Machine::map_rom(uint32_t base, uint32_t size, common::MmioDevice* controller) {
    uint8_t* mem = allocate(size);
    std::memset(mem, 0xFF, size);  // erased flash
    for (uint32_t off = 0; off < size; off += kPage) {
        page_for_map(base + off) = Page{mem + off, nullptr, controller, off};
    }
    if (controller) {
        controller->host = this;
    }
    mapping_changed(base, size);
    return mem;
}

void Machine::map_alias(uint32_t base, uint32_t size, uint8_t* storage, bool writable) {
    for (uint32_t off = 0; off < size; off += kPage) {
        page_for_map(base + off) = Page{storage + off, writable ? storage + off : nullptr, nullptr, 0};
    }
    mapping_changed(base, size);
}

void Machine::map(uint32_t base, uint32_t size, common::MmioDevice& device, uint32_t offset) {
    for (uint32_t off = 0; off < size; off += kPage) {
        page_for_map(base + off) = Page{nullptr, nullptr, &device, offset + off};
    }
    device.host = this;
    mapping_changed(base, size);
}

void Machine::unmap(uint32_t base, uint32_t size) {
    for (uint32_t off = 0; off < size; off += kPage) {
        if (Page* p = page(base + off)) {
            *p = Page{};
        }
    }
    mapping_changed(base, size);
}

uint8_t* Machine::host(uint32_t pa) {
    Page* p = page(pa);
    return (p && p->read) ? p->read + (pa & 0xFFF) : nullptr;
}

bool Machine::load_image(uint32_t pa, const uint8_t* bytes, size_t size) {
    for (size_t i = 0; i < size;) {
        const uint32_t at = pa + static_cast<uint32_t>(i);
        uint8_t* h = host(at);
        if (!h) {
            return false;
        }
        const size_t chunk = std::min<size_t>(size - i, kPage - (at & 0xFFF));
        std::memcpy(h, bytes + i, chunk);
        i += chunk;
    }
    memory_changed(pa, static_cast<uint32_t>(size));
    return true;
}

void Machine::memory_changed(uint32_t pa, uint32_t size) {
    for (uint64_t at = pa & ~0xFFFu; at < uint64_t(pa) + size; at += kPage) {
        code_written(static_cast<uint32_t>(at));
    }
}

void Machine::flush_all_soft_tlbs() {
    for (auto& c : cores_) {
        c->flush_soft_tlb();
        c->select_soft_tlb();
    }
}

void Machine::clear_monitors(uint32_t pa) {
    const uint32_t g = pa & kGranuleMask;
    for (Monitor& mon : monitors_) {
        if (mon.valid && mon.granule == g) {
            mon.valid = false;
            monitors_set_--;
        }
    }
}

// ------------------------------------------------------------------------------------------- devices

void Machine::add(std::shared_ptr<common::Timed> device) {
    if (auto* mmio = dynamic_cast<common::MmioDevice*>(device.get())) {
        mmio->host = this;
    }
    schedule_.add(*device);
    devices_.push_back(std::move(device));
}

common::Timed* Machine::find(std::string_view name) const {
    for (const auto& d : devices_) {
        if (d->name() == name) {
            return d.get();
        }
    }
    return nullptr;
}

uint32_t Machine::device_read(Page& p, uint32_t pa, unsigned size, uint64_t at) {
    access_time(at);
    common::MmioDevice& d = *p.device;
    d.sync(bus_now_);
    const uint32_t v = d.read(p.device_offset + (pa & 0xFFF), size);
    reschedule(d.next_event());
    if (on_device_access) {
        on_device_access(DeviceAccess{requester_, pa, size, false, v});
    }
    return v;
}

void Machine::device_write(Page& p, uint32_t pa, unsigned size, uint32_t value, uint64_t at) {
    access_time(at);
    common::MmioDevice& d = *p.device;
    d.sync(bus_now_);
    d.write(p.device_offset + (pa & 0xFFF), size, value);
    reschedule(d.next_event());
    if (on_device_access) {
        on_device_access(DeviceAccess{requester_, pa, size, true, value});
    }
}

void Machine::reschedule(uint64_t event) {
    // The slice ends at the event for the cores still to run it (and the one running now); a core that already ran
    // past it this slice has its overshoot, at most a slice.
    if (event < slice_end_) {
        slice_end_ = std::max(event, time_ + 1);
        for (auto& c : cores_) {
            c->limit_ = std::min(c->limit_, slice_end_);
        }
    }
}

void Machine::set_irq(unsigned c, bool on) {
    core(c).irq = on;
}

void Machine::set_fiq(unsigned c, bool on) {
    core(c).fiq = on;
}

// ------------------------------------------------------------------------------------- decoded code

Machine::CodePage* Machine::code_page(uint32_t pa) {
    const uint32_t pg = pa >> 12;
    if (pg == last_code_page_) {
        return last_code_;
    }
    auto [it, inserted] = code_.try_emplace(pg);
    if (inserted) {
        code_pages_.set(pg);
        // writes to this page must now go the slow way, which drops the decoded code
        if (Page* p = page(pa); p && p->write) {
            for (auto& c : cores_) {
                c->protect_code_page(p->write);
            }
        }
    }
    last_code_page_ = pg;
    last_code_ = &it->second;
    return last_code_;
}

void Machine::code_written(uint32_t pa) {
    const uint32_t pg = pa >> 12;
    if (code_pages_.test(pg)) {
        drop_code_page(pg);
    }
}

void Machine::drop_code_page(uint32_t pg) {
    if (jit_) {
        jit_->drop_page(pg);
        jit_dropped_ = true;
    }
    code_pages_.reset(pg);
    code_.erase(pg);
    if (last_code_page_ == pg) {
        last_code_page_ = ~0u;
        last_code_ = nullptr;
    }
    stats_.invalidated++;
}

void Machine::drop_decoded_code() {
    if (jit_) {
        jit_->clear();
        jit_dropped_ = true;
    }
    code_.clear();
    code_pages_.reset();
    last_code_page_ = ~0u;
    last_code_ = nullptr;
}

// ------------------------------------------------------------------------------------------- running

void Machine::reset() {
    for (auto& c : cores_) {
        reset_core(c->state, c->index);
        c->waiting = c->waiting_for_event = c->irq = c->fiq = false;
        c->flush_soft_tlb();
        c->select_soft_tlb();
    }
    for (Monitor& mon : monitors_) {
        mon = {};
    }
    monitors_set_ = 0;
    for (const auto& d : devices_) {
        d->reset();
    }
    drop_decoded_code();
    time_ = slice_end_ = bus_now_ = 0;
    next_core_ = 0;
}

bool Machine::wakes(const Core& c) const {
    // An interrupt input wakes either sleep, masked or not (the core then resumes after the WFI, or takes it); WFE
    // also wakes on the event register, which it consumes.
    return c.irq || c.fiq || (c.waiting_for_event && c.state.event);
}

Stop Machine::run_profiled(Core& c) {
    Profile& p = *profile_;
    CpuState& s = c.state;
    return run_core(
        s, c, [&c](uint32_t pc, Insn* in, uint32_t* fault_va) { return c.next_insn(pc, in, fault_va); },
        [&p, &s](uint32_t pc, uint32_t cpsr, const Insn& in) {
            const bool thumb = in.has(flag::kThumb);
            p.executed(pc, thumb, in.length);
            const BranchKind k = indirect_kind(in);
            if (k == BranchKind::None) {
                return;
            }
            // Taken when its condition (or its IT block's) passed -- not "the pc moved": a jump table's entry can be
            // the next instruction. In the same mode: an instruction that took an exception did not branch.
            CpuState before;
            before.cpsr = cpsr;
            const uint32_t cond = thumb && before.in_it_block() && in.op != Op::It ? before.itstate() >> 4 : in.cond;
            if (condition_passed(cpsr, cond) && ((s.cpsr ^ cpsr) & 0x1F) == 0) {
                p.branch(pc, thumb, s.pc | (s.thumb() ? 1u : 0u), k);
            }
        });
}

Stop Machine::run_engine(Core& c) {
    if (profile_) {
        return run_profiled(c);
    }
    switch (cfg.engine) {
        case Engine::Interpreter:
            return interpret(c.state, c);
        case Engine::Jit:
            if (jit::host_supported()) {
                return run_jit(c);
            }
            if (!jit_fallback_warned_) {
                SPDLOG_WARN("armv7: no JIT for this host; running the block engine");
                jit_fallback_warned_ = true;
            }
            [[fallthrough]];
        case Engine::Block:
            return run_core(c.state, c,
                            [&c](uint32_t pc, Insn* in, uint32_t* fault_va) { return c.next_insn(pc, in, fault_va); });
    }
    return interpret(c.state, c);
}

// ------------------------------------------------------------------------------------------------- the JIT

uint32_t Machine::jit_step(jit::Context* ctx, const Insn* insn, uint32_t pc, uint32_t k) {
    Core& c = *static_cast<Core*>(ctx->env);
    Machine& m = c.m_;
    CpuState& s = c.state;
    s.pc = pc;
    s.cycles = ctx->start_cycles + k;
    s.instructions = ctx->start_instructions + k;
    const Stop stop = execute_insn(s, c, *insn);
    if (stop.kind != StopKind::None) {
        m.jit_stop_ = stop;
        return 1;
    }
    ctx->budget = c.limit_;
    // leave when the instruction went elsewhere (a branch, an exception), dropped code, moved the limit inside what is
    // left of the block, or let an interrupt in
    if (s.pc != pc + insn->length || m.jit_must_leave(c, *ctx) || s.itstate() != 0) {
        return 1;
    }
    return 0;
}

bool Machine::jit_quick(jit::Context* ctx, uint32_t va, uint32_t size, jit::Quick kind, uint32_t* value, bool* leave) {
    Core& c = *static_cast<Core*>(ctx->env);
    Machine& m = c.m_;
    // (a trace of the accesses may look at the core, whose registers are elsewhere)
    if (m.on_device_access || ((c.state.cp15.sctlr & kSctlrA) != 0 && (va & (size - 1)) != 0)) {
        return false;
    }
    c.state.cycles = ctx->start_cycles + 1;  // execute_insn counts an instruction before it runs it
    c.state.instructions = ctx->start_instructions + 1;
    bool done = false;
    switch (kind) {
        case jit::Quick::Load: done = c.load_known(va, size, value); break;
        case jit::Quick::Store: done = c.store_known(va, size, *value); break;
        case jit::Quick::LoadExclusive: done = c.load_exclusive_known(va, size, value); break;
        case jit::Quick::StoreExclusive:
            done = c.store_exclusive_known(va, size, *value);
            *value = 0;  // it passed
            break;
        case jit::Quick::SendEvent:
            c.send_event();
            done = true;
            break;
    }
    if (!done) {
        return false;
    }
    ctx->budget = c.limit_;
    *leave = m.jit_must_leave(c, *ctx);
    return true;
}

const SoftTlbEntry* Machine::jit_page(Core& c) {
    const uint32_t pc = c.state.pc;
    const SoftTlbEntry* e = &c.soft_->exec[(pc >> 12) & Core::kSoftMask];
    if (e->tag != (pc & ~0xFFFu)) {
        uint32_t w = 0;
        if (c.fetch_slow(pc & ~1u, 2, &w) || e->tag != (pc & ~0xFFFu)) {
            return nullptr;  // the interpreted step raises the fault, or it is not memory
        }
    }
    return e;
}

jit::Block* Machine::jit_block(Core& c) {
    CpuState& s = c.state;
    const bool thumb = s.thumb();
    const uint32_t key = s.pc | (thumb ? 1u : 0u);
    const SoftTlbEntry* e = jit_page(c);
    if (!e) {
        return nullptr;
    }
    const uint32_t pa = e->phys | (s.pc & 0xFFF);
    if (jit::Block* b = jit_->find(key, pa)) {
        return b;
    }
    std::vector<Insn> insns;
    uint32_t at = s.pc;
    while (insns.size() < size_t(jit::kMaxBlockInstructions)) {
        if (thumb && (at & 0xFFF) == 0xFFE) {
            break;  // a 32-bit instruction could straddle the page
        }
        Insn in;
        uint32_t fault_va = 0;
        if (c.next_insn(at, &in, &fault_va)) {
            break;
        }
        insns.push_back(in);
        at += in.length;
        if (ends_block(in) || (at & 0xFFF) == 0) {
            break;
        }
    }
    if (insns.empty()) {
        return nullptr;
    }
    // a watch must see every load: no literal is a constant while there is one
    return jit_->insert(key, pa, std::move(insns), data_watches_.empty() ? e->host : nullptr);
}

Stop Machine::run_jit(Core& c) {
    CpuState& s = c.state;
    if (!jit_) {
        jit_ = std::make_unique<jit::JitCache>(static_cast<int32_t>(reinterpret_cast<std::byte*>(&c.jit_ctx_) -
                                                                    reinterpret_cast<std::byte*>(&c.state)));
    }
    jit::Context& ctx = c.jit_ctx_;
    ctx.state = &s;
    ctx.soft = &c.soft_;
    ctx.step = &Machine::jit_step;
    ctx.quick = &Machine::jit_quick;
    ctx.env = &c;
    ctx.table = jit_->table();
    ctx.bus_now = &bus_now_;
    if (on_device_access) {  // it is to see every access
        for (SoftTlb& t : c.soft_tlbs_) {
            t.counter = {};
        }
    }
    ctx.irq = &c.irq;
    ctx.fiq = &c.fiq;
    ctx.monitors = &monitors_set_;
    jit::JitStatistics& js = jit_->stats;
    jit::Link* left_by = nullptr;  // the exit the last run left by, if it can be linked to what runs next
    uint64_t generation = 0;
    for (;;) {
        if (s.cycles >= c.limit_) {
            return Stop{StopKind::Limit, s.pc, 0};
        }
        Stop stop;
        if (take_pending_interrupt(s, c, &stop)) {
            if (stop.kind != StopKind::None) {
                return stop;
            }
            left_by = nullptr;
            continue;
        }
        const bool watch = watching();
        if (watch && int64_t(s.pc) != s.skip_watch_pc && pc_watched(s.pc)) {
            return Stop{StopKind::Watch, s.pc, 0};
        }
        s.skip_watch_pc = -1;

        jit_->collect();
        jit::Block* b = nullptr;
        uint32_t k = 0;
        if (!watch && s.itstate() == 0) {
            const Core::Resume resume = std::exchange(c.resume_, {});
            if (resume.block && resume.key == (s.pc | (s.thumb() ? 1u : 0u)) &&
                resume.generation == jit_->generation() && on_page(jit_page(c), resume.block->pa)) {
                b = resume.block;
                k = resume.k;
            } else {
                b = jit_block(c);
            }
        }
        if (left_by && b && k == 0 && generation == jit_->generation()) {
            jit_->link(*left_by, *b);
        }
        left_by = nullptr;
        if (b && s.cycles + (b->count() - k) <= c.limit_) {
            ctx.start_cycles = s.cycles;
            ctx.start_instructions = s.instructions;
            ctx.block_end = s.cycles + (b->count() - k);
            ctx.budget = c.limit_;
            ctx.vfp = vfp_gate(s);
            jit_dropped_ = false;
            jit_stop_ = Stop{};
            generation = jit_->generation();
            jit_->run(*b, k, ctx);
            left_by = std::exchange(ctx.link, nullptr);
            js.blocks_run++;
            if (jit_stop_.kind != StopKind::None) {
                return jit_stop_;
            }
            continue;
        }

        if (b) {
            // the limit comes before the block's end: its instructions one by one to there
            generation = jit_->generation();
            jit_dropped_ = false;
            bool straight = true;  // the pc is still the block's
            while (k < b->count()) {
                const Insn& in = b->insns[k];
                const uint32_t next = s.pc + in.length;
                js.interpreted++;
                stop = execute_insn(s, c, in);
                k++;
                if (stop.kind != StopKind::None) {
                    return stop;
                }
                straight = s.pc == next;
                if (!straight || s.cycles >= c.limit_ || c.irq || c.fiq || jit_dropped_ || s.itstate() != 0) {
                    break;
                }
            }
            if (straight && k < b->count() && !b->at.empty() && !jit_dropped_) {
                c.resume_ = {b, k, s.pc | (s.thumb() ? 1u : 0u), generation};
            }
            continue;
        }

        // one instruction, interpreted (a watch is set, an IT block, or a fetch faults)
        js.interpreted++;
        Insn in;
        uint32_t fault_va = 0;
        if (const Fault fault = c.next_insn(s.pc, &in, &fault_va); fault) {
            s.cycles += 1;
            stop = prefetch_abort(s, c, fault, fault_va, s.pc, s.cpsr);
        } else {
            stop = execute_insn(s, c, in);
        }
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

// Runs core `c` to the slice's end (or a stop the caller must see).
Stop Machine::run_core_to(Core& c) {
    CpuState& s = c.state;
    while (s.cycles < slice_end_) {
        if (exit_requested_) {
            return Stop{StopKind::Exit, s.pc, 0};
        }
        if (c.waiting) {
            if (!wakes(c)) {
                s.cycles = slice_end_;  // asleep for the rest of the slice
                break;
            }
            if (c.waiting_for_event && s.event && !c.irq && !c.fiq) {
                s.event = false;
            }
            c.waiting = c.waiting_for_event = false;
        }
        c.limit_ = slice_end_;
        const Stop stop = run_engine(c);
        switch (stop.kind) {
            case StopKind::None:
            case StopKind::Limit:
                break;
            case StopKind::Wait:
                c.waiting = true;
                c.waiting_for_event = stop.detail == 1;
                break;
            case StopKind::Yield:
                if (cores_.size() > 1) {
                    s.cycles = std::max(s.cycles, slice_end_);  // it spins until the others have had their turn
                }
                break;
            case StopKind::Exit:
                if (exit_requested_) {
                    return stop;
                }
                break;
            case StopKind::Break:
                if (caught_ || break_requested_) {
                    caught_ = false;
                    break_requested_ = false;
                    return stop;
                }
                break;
            case StopKind::Watch:
                return stop;
        }
    }
    return Stop{StopKind::Limit, s.pc, 0};
}

Stop Machine::run_until(uint64_t until) {
    for (;;) {
        if (next_core_ == 0) {
            // a new slice
            if (time_ >= until) {
                break;
            }
            if (exit_requested_) {
                return Stop{StopKind::Exit, core(0).state.pc, 0};
            }
            if (break_requested_) {
                break_requested_ = false;
                return Stop{StopKind::Break, core(0).state.pc, 0};
            }
            access_time(time_);
            schedule_.sync_due(time_);
            slice_end_ = std::min({until, time_ + cfg.quantum_cycles, std::max(schedule_.earliest(), time_ + 1)});
        }
        while (next_core_ < cores_.size()) {
            Core& c = *cores_[next_core_];
            c.select_soft_tlb();
            const Stop stop = run_core_to(c);
            if (stop.kind != StopKind::Limit) {
                stopped_core_ = next_core_;
                return stop;  // the slice resumes with this core
            }
            next_core_++;
        }
        next_core_ = 0;
        time_ = slice_end_;
    }
    access_time(time_);
    schedule_.sync_due(time_);
    return Stop{StopKind::Limit, core(0).state.pc, 0};
}

Stop Machine::step_instruction(unsigned i, uint64_t max_ticks, bool* executed) {
    Core& c = core(i);
    CpuState& s = c.state;
    const uint64_t before = s.instructions;
    const uint64_t give_up = s.cycles + max_ticks;
    Stop stop{StopKind::Limit, s.pc, 0};
    c.select_soft_tlb();
    while (s.instructions == before && s.cycles < give_up) {
        schedule_.sync_due(std::max(bus_now_, s.cycles));
        if (c.waiting) {
            if (!wakes(c)) {
                s.cycles++;
                continue;
            }
            if (c.waiting_for_event && s.event && !c.irq && !c.fiq) {
                s.event = false;
            }
            c.waiting = c.waiting_for_event = false;
        }
        c.limit_ = s.cycles + 1;
        stop = interpret(s, c);
        if (stop.kind == StopKind::Watch) {
            s.skip_watch_pc = stop.pc;  // a step passes a watched pc
            continue;
        }
        if (stop.kind == StopKind::Wait) {
            c.waiting = true;
            c.waiting_for_event = stop.detail == 1;
            break;
        }
        if (stop.kind != StopKind::Limit && stop.kind != StopKind::None && stop.kind != StopKind::Yield) {
            break;
        }
    }
    *executed = s.instructions != before;
    return stop;
}

// ------------------------------------------------------------------------------------------- debugging

void Machine::watch_pc(uint32_t pc, bool on) {
    auto it = std::find(pc_watches_.begin(), pc_watches_.end(), pc);
    if (on && it == pc_watches_.end()) {
        pc_watches_.push_back(pc);
    } else if (!on && it != pc_watches_.end()) {
        pc_watches_.erase(it);
    }
}

void Machine::clear_pc_watches() {
    pc_watches_.clear();
}

bool Machine::pc_watched(uint32_t pc) const {
    return std::find(pc_watches_.begin(), pc_watches_.end(), pc) != pc_watches_.end();
}

bool Machine::watched_page(uint32_t va) const {
    const uint64_t start = va & ~0xFFFu;
    for (const auto& [id, w] : data_watches_) {
        if (w.begin < start + 0x1000 && w.end > start) {
            return true;
        }
    }
    return false;
}

void Machine::check_data_watch(uint32_t va, unsigned size, uint32_t value, bool write) {
    for (unsigned k = 0; k < size; ++k) {
        const uint64_t a = uint64_t(va) + k;
        const auto byte = static_cast<uint8_t>(value >> (8 * k));  // little-endian
        for (auto& [id, w] : data_watches_) {
            if (a < w.begin || a >= w.end || (write ? !w.on_write : !w.on_read)) {
                continue;
            }
            if (w.fn && w.fn(static_cast<uint32_t>(a), byte, write)) {
                request_break();  // after this instruction
            }
        }
    }
}

int Machine::add_data_watch(DataWatch watch) {
    const int id = next_data_watch_++;
    data_watches_.emplace_back(id, std::move(watch));
    flush_all_soft_tlbs();  // the watched pages leave the fast path
    if (jit_) {
        jit_->clear();  // (literal loads translated as constants)
        jit_dropped_ = true;
    }
    return id;
}

void Machine::remove_data_watch(int id) {
    std::erase_if(data_watches_, [id](const auto& w) { return w.first == id; });
    flush_all_soft_tlbs();
}

void Machine::catch_vector(Vector v, bool on) {
    const uint32_t bit = uint32_t(1) << (unsigned(v) >> 2);
    caught_vectors_ = on ? (caught_vectors_ | bit) : (caught_vectors_ & ~bit);
}

bool Machine::peek(unsigned c, uint32_t va, unsigned size, uint32_t* value) {
    uint32_t v = 0;
    for (unsigned i = 0; i < size; ++i) {
        uint32_t pa = 0;
        if (!core(c).debug_translate(va + i, &pa)) {
            return false;
        }
        Page* p = page(pa);
        uint32_t b = 0;
        if (p && p->read) {
            b = p->read[pa & 0xFFF];
        } else if (p && p->device) {
            requester_ = c;
            b = p->device->peek(p->device_offset + (pa & 0xFFF), 1);
        } else {
            return false;
        }
        v |= (b & 0xFF) << (8 * i);
    }
    *value = v;
    return true;
}

bool Machine::poke(unsigned c, uint32_t va, unsigned size, uint32_t value) {
    for (unsigned i = 0; i < size; ++i) {
        uint32_t pa = 0;
        if (!core(c).debug_translate(va + i, &pa)) {
            return false;
        }
        uint8_t* h = host(pa);
        if (!h) {
            return false;
        }
        *h = static_cast<uint8_t>(value >> (8 * i));
        code_written(pa);
    }
    return true;
}

bool Machine::bus_read(uint32_t pa, unsigned size, uint32_t* value, unsigned requester) {
    Page* p = page(pa);
    if (!p || ((pa & 0xFFF) + size) > 0x1000) {
        return false;
    }
    if (p->read) {
        *value = Core::load_le(p->read + (pa & 0xFFF), size);
        return true;
    }
    if (p->device) {
        requester_ = requester;
        *value = device_read(*p, pa, size, bus_now_);
        return true;
    }
    return false;
}

bool Machine::bus_write(uint32_t pa, unsigned size, uint32_t value, unsigned requester) {
    Page* p = page(pa);
    if (!p || ((pa & 0xFFF) + size) > 0x1000) {
        return false;
    }
    if (p->write) {
        stored(pa);
        Core::store_le(p->write + (pa & 0xFFF), size, value);
        return true;
    }
    if (p->device) {
        requester_ = requester;
        stored(pa);
        device_write(*p, pa, size, value, bus_now_);
        return true;
    }
    return false;
}

Machine::Snapshot Machine::snapshot() const {
    Snapshot s;
    for (const auto& c : cores_) {
        const Monitor& mon = monitors_[c->index];
        s.cores.push_back({c->state, c->waiting, c->waiting_for_event, c->irq, c->fiq, mon.valid, mon.granule});
    }
    for (size_t k = 0; k < storage_.size(); ++k) {
        s.memories.emplace_back(storage_[k].get(), storage_[k].get() + storage_sizes_[k]);
    }
    for (const auto& d : devices_) {
        d->save(s.devices);
    }
    s.time = time_;
    s.bus_now = bus_now_;
    return s;
}

void Machine::restore(const Snapshot& s) {
    monitors_set_ = 0;
    for (size_t k = 0; k < cores_.size() && k < s.cores.size(); ++k) {
        Core& c = *cores_[k];
        const CoreSnapshot& cs = s.cores[k];
        c.state = cs.state;
        c.waiting = cs.waiting;
        c.waiting_for_event = cs.waiting_for_event;
        c.irq = cs.irq;
        c.fiq = cs.fiq;
        monitors_[k] = {cs.monitor, cs.monitor_granule};
        monitors_set_ += cs.monitor ? 1u : 0u;
    }
    for (size_t k = 0; k < storage_.size() && k < s.memories.size(); ++k) {
        std::memcpy(storage_[k].get(), s.memories[k].data(), std::min<size_t>(storage_sizes_[k], s.memories[k].size()));
    }
    const uint8_t* p = s.devices.data();
    for (const auto& d : devices_) {
        d->load(p);
    }
    time_ = slice_end_ = s.time;
    bus_now_ = s.bus_now;
    next_core_ = 0;
    drop_decoded_code();
    flush_all_soft_tlbs();
}

}  // namespace sim::armv7
