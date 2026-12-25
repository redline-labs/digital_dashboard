#include "c166/machine.h"

#include <algorithm>
#include <bit>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "c166/cpu.h"
#include "c166/jit.h"
#include "c166/recorder.h"
#include "common/snapshot_io.h"

namespace sim::c166 {

namespace {

constexpr uint32_t kPageBytes = 1u << kPageShift;
constexpr uint16_t kBnksel0 = 0xEC20;
constexpr uint16_t kSrcp0 = 0xEC40;
constexpr uint16_t kPecseg0 = 0xEC80;
constexpr unsigned kEopNode = 0x6F;
constexpr uint32_t kPsramBase = 0xE0'0000;
constexpr uint32_t kPsramMirror = 0xE8'0000;

constexpr uint16_t kIcIr = 0x80;
constexpr uint16_t kIcIe = 0x40;

}  // namespace

Machine::Machine(MachineConfig config) : cfg(std::move(config)) {
    Core& c = *core_;
    for (const Range& r : cfg.ram) {
        if (r.end > 0x1'0000 || r.begin >= r.end || (r.begin | r.end) % kPageBytes != 0) {
            throw std::invalid_argument("c166: a RAM range outside segment 0 or off the page boundaries");
        }
        for (uint32_t a = r.begin; a < r.end; a += kPageBytes) {
            map_page(a, &c.io[a], &c.io[a]);
        }
    }
    for (uint32_t k = 0; k < c.psram.size(); k += kPageBytes) {
        map_page(kPsramBase + k, &c.psram[k], &c.psram[k]);
        map_page(kPsramMirror + k, &c.psram[k], &c.psram[k]);
    }
    for (uint32_t k = 0; k < kFlashSize; k += kPageBytes) {
        map_page(kFlashBase + k, &c.flash[k], nullptr);
    }
    c.flash.fill(0xFF);

    for (uint32_t a = sfr::kDpp0; a <= sfr::kCpucon2; a += 2) {
        if (a != 0xFE0A) {
            c.read_access[a / 2] = c.write_access[a / 2] = Access::Core;
        }
    }
    for (const uint32_t a : {sfr::kSpseg, sfr::kMdc, sfr::kPsw, sfr::kVecseg, sfr::kZeros, sfr::kOnes, sfr::kTfr}) {
        c.read_access[a / 2] = c.write_access[a / 2] = Access::Core;
    }
    // the interrupt controller's: storage, looked at when a request is served
    claim_storage(sfr::kPecc0, sfr::kPecc0 + 14);
    claim_storage(sfr::kPecisnc, sfr::kPecisnc);
    claim_storage(kBnksel0, kBnksel0 + 6);
    claim_storage(kSrcp0, kSrcp0 + 30);
    claim_storage(kPecseg0, kPecseg0 + 14);
    remap();
}

Machine::~Machine() = default;

void Machine::add(std::shared_ptr<Device> device) {
    device->attach(*this);
    schedule(*device, device.get());
    devices_.push_back(std::move(device));
}

void Machine::add_timed(std::shared_ptr<common::Timed> device) {
    schedule(*device, nullptr);
    devices_.push_back(std::move(device));
}

void Machine::schedule(common::Timed& device, Device* registers) {
    const auto entry = Scheduled{.device = &device, .registers = registers};
    switch (device.timing()) {
        case common::Timing::Passive:
            return;
        case common::Timing::Input:
            schedule_.insert(std::ranges::find_if(schedule_, [](const Scheduled& s) {
                                 return s.device->timing() != common::Timing::Input;
                             }), entry);
            break;
        case common::Timing::Timed:
            schedule_.push_back(entry);
            break;
    }
    for (size_t k = 0; k < schedule_.size(); k++) {
        if (schedule_[k].registers != nullptr) {
            schedule_[k].registers->slot_ = k;
        }
    }
}

void Machine::ask_events() {
    for (Scheduled& s : schedule_) {
        s.next = s.device->next_event();
    }
    events_stale_ = false;
}

// Brings every due device up to date; returns when the next one is due. Again from the start only when a device synced made
// another due, which it says by reschedule().
uint64_t Machine::sync_due(uint64_t t) {
    constexpr int kMaxPasses = 64;
    for (int pass = 0; pass < kMaxPasses; pass++) {
        if (events_stale_) {
            ask_events();
        }
        uint64_t earliest = kNever;
        for (Scheduled& s : schedule_) {
            if (s.next <= t) {
                s.device->sync(t);
                s.next = s.device->next_event();
            }
            earliest = std::min(earliest, s.next);
        }
        if (!events_stale_ && earliest > t) {
            return earliest;
        }
    }
    SPDLOG_WARN("c166: devices still due after {} passes at cycle {}", kMaxPasses, t);
    return t;
}

void Machine::claim(uint32_t first, uint32_t last, Device& device, Access on_read, Access on_write) {
    for (uint32_t a = first; a <= last; a += 2) {
        const uint32_t word = io_offset(a) / 2;
        if (!in_io(a) || (a & 1) != 0 || core_->read_access[word] != Access::Unclaimed) {
            throw std::logic_error(fmt::format("c166: register {:06X} claimed twice, or not a register", a));
        }
        owner_[word] = &device;
        core_->read_access[word] = on_read;
        core_->write_access[word] = on_write;
    }
}

void Machine::claim_storage(uint32_t first, uint32_t last) {
    for (uint32_t a = first; a <= last; a += 2) {
        const uint32_t word = io_offset(a) / 2;
        if (!in_io(a) || core_->read_access[word] != Access::Unclaimed) {
            throw std::logic_error(fmt::format("c166: register {:06X} claimed twice, or not a register", a));
        }
        core_->read_access[word] = core_->write_access[word] = Access::Plain;
    }
}

void Machine::claim_node(unsigned node, uint32_t ic_address) {
    claim_storage(ic_address, ic_address);
    core_->write_access[ic_address / 2] = Access::Ic;
    node_ic_.at(node) = ic_address;
    ic_node_.at(ic_address / 2) = uint8_t(node);
}

void Machine::erase_flash() {
    core_->flash.fill(0xFF);
    decode_cache_.clear();
    idle_pc_ = ~0u;
    if (jit_) {
        jit_->reset();
    }
}

void Machine::load_flash(uint32_t address, std::span<const uint8_t> image) {
    if (address < kFlashBase || address - kFlashBase > kFlashSize || image.size() > kFlashSize - (address - kFlashBase)) {
        throw std::invalid_argument(fmt::format("c166: {} bytes at {:06X} do not fit the flash", image.size(), address));
    }
    std::ranges::copy(image, core_->flash.begin() + std::ptrdiff_t(address - kFlashBase));
    decode_cache_.clear();
    idle_pc_ = ~0u;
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
    const uint64_t cycles = s.cycles;
    s = CpuState{};
    s.cycles = cycles;
    s.sp = 0xFC00;
    s.cp = 0xFC00;
    s.dpp = {0, 1, 2, 3};
    s.stkov = 0xFA00;
    s.stkun = 0xFC00;
    s.cpucon1 = 0x0007;
    s.vecseg = uint16_t(kFlashBase >> 16);
    s.pc = kFlashBase;
    // every register goes to 0 and each device then sets its own; the RAM keeps what it held
    for (uint32_t word = 0; word < core_->read_access.size(); word++) {
        if (core_->read_access[word] != Access::Unclaimed) {
            core_->set_io_word(word * 2, 0);
        }
    }
    pending_ = {};
    sleeping_ = false;
    load_bank(0);
    remap();
    arbitrate();
    for (const auto& device : devices_) {
        device->reset();
    }
    if (on_reset) {
        on_reset();
    }
}

// ---------------------------------------------------------------------------------------------- the mapping

void Machine::map_page(uint32_t address, uint8_t* read, uint8_t* write) {
    core_->page_read[address >> kPageShift] = read;
    core_->page_write[address >> kPageShift] = write;
}

// The pages the register bank lies in, and what the 16-bit addresses reach.
void Machine::remap() {
    Core& c = *core_;
    const CpuState& s = c.s;
    for (const Range& r : cfg.ram) {
        for (uint32_t a = r.begin; a < r.end; a += kPageBytes) {
            const bool holds_bank = s.bank() < 2 && s.cp < a + kPageBytes && s.cp + 32u > a;
            map_page(a, holds_bank ? nullptr : &c.io[a], holds_bank ? nullptr : &c.io[a]);
        }
    }
    for (uint32_t k = 0; k < kNearPages; k++) {
        const uint32_t a = k << kPageShift;
        const uint32_t page = ((uint32_t(s.dpp[a >> 14] & 0x3FF) << 14) | (a & 0x3FFF)) >> kPageShift;
        uint8_t* const read = c.page_read[page];
        uint8_t* const write = c.page_write[page];
        c.near_read[k] = read == nullptr ? nullptr : read - a;
        c.near_write[k] = write == nullptr ? nullptr : write - a;
    }
    mapping_serial_++;
}

void Machine::store_bank(unsigned bank) {
    CpuState& s = cpu();
    if (bank >= 2) {
        s.local[bank - 2] = s.r;
        return;
    }
    for (uint32_t k = 0; k < 16; k++) {
        const uint32_t a = (s.cp + 2 * k) & 0xFFFE;
        core_->set_io_word(a, s.r[k]);
    }
}

void Machine::load_bank(unsigned bank) {
    CpuState& s = cpu();
    if (bank >= 2) {
        s.r = s.local[bank - 2];
        return;
    }
    for (uint32_t k = 0; k < 16; k++) {
        s.r[k] = core_->io_word((s.cp + 2 * k) & 0xFFFE);
    }
}

void Machine::write_psw(uint16_t value) {
    CpuState& s = cpu();
    const unsigned from = std::max(1u, s.bank());  // 0 and 1 are both the global one
    const unsigned to = std::max(1u, unsigned(value & psw::kBank) >> 8);
    if (from != to) {
        store_bank(from);
        s.psw = value;
        load_bank(to);
        remap();
    }
    s.psw = value;
    update_due();
}

// ---------------------------------------------------------------------------------------------- the CPU's registers

uint16_t Machine::read_core_register(uint16_t address) {
    CpuState& s = cpu();
    switch (address) {
        case sfr::kDpp0: case sfr::kDpp0 + 2: case sfr::kDpp0 + 4: case sfr::kDpp3:
            return s.dpp[(address - sfr::kDpp0) / 2u];
        case sfr::kCsp: return uint16_t(s.pc >> 16);
        case sfr::kMdh: return s.mdh;
        case sfr::kMdl:
            s.mdc = uint16_t(s.mdc & ~0x10);  // MDRIU: MD is free again
            return s.mdl;
        case sfr::kCp: return s.cp;
        case sfr::kSp: return s.sp;
        case sfr::kStkov: return s.stkov;
        case sfr::kStkun: return s.stkun;
        case sfr::kCpucon1: return s.cpucon1;
        case sfr::kCpucon2: return s.cpucon2;
        case sfr::kSpseg: return s.spseg;
        case sfr::kMdc: return s.mdc;
        case sfr::kPsw: return s.psw;
        case sfr::kVecseg: return s.vecseg;
        case sfr::kOnes: return 0xFFFF;
        case sfr::kTfr: return s.tfr;
        default: return 0;  // ZEROS
    }
}

void Machine::write_core_register(uint16_t address, uint16_t value) {
    CpuState& s = cpu();
    switch (address) {
        case sfr::kDpp0: case sfr::kDpp0 + 2: case sfr::kDpp0 + 4: case sfr::kDpp3: {
            uint16_t& dpp = s.dpp[(address - sfr::kDpp0) / 2u];
            if (dpp != (value & 0x3FF)) {
                dpp = value & 0x3FF;
                remap();
            }
            return;
        }
        case sfr::kMdh: s.mdh = value; s.mdc |= 0x10; return;
        case sfr::kMdl: s.mdl = value; s.mdc |= 0x10; return;
        case sfr::kCp:
            if (value != s.cp) {
                const bool global = s.bank() < 2;
                if (global) {
                    store_bank(1);
                }
                s.cp = uint16_t(0xF000 | (value & 0x0FFE));
                if (global) {
                    load_bank(1);
                }
                remap();
            }
            return;
        case sfr::kSp: s.sp = value & 0xFFFE; return;
        case sfr::kStkov: s.stkov = value & 0xFFFE; return;
        case sfr::kStkun: s.stkun = value & 0xFFFE; return;
        case sfr::kCpucon1: s.cpucon1 = value & 0x7F; return;
        case sfr::kCpucon2: s.cpucon2 = value; return;
        case sfr::kSpseg: s.spseg = value & 0xFF; return;
        case sfr::kMdc: s.mdc = value & 0xFF; return;
        case sfr::kPsw: write_psw(value); return;
        case sfr::kVecseg: s.vecseg = value & 0xFF; return;
        case sfr::kTfr: {
            // A flag that software sets is a trap like the hardware's. (One left set is not taken again after RETI.)
            struct Flags {
                uint16_t mask;
                uint8_t trap;
            };
            constexpr std::array<Flags, 5> kTraps{{{0x8000, 2}, {0x4000, 4}, {0x2000, 6}, {0x1000, 8}, {0x009C, 0x0A}}};
            value &= 0xF09C;
            const auto set = uint16_t(value & ~s.tfr);
            s.tfr = value;
            for (const Flags& f : kTraps) {
                if ((set & f.mask) != 0) {
                    raise_trap(f.trap, 0);
                    return;
                }
            }
            return;
        }
        default: return;  // CSP, ZEROS and ONES cannot be written
    }
}

// ---------------------------------------------------------------------------------------------- accesses

uint16_t Machine::read_word(uint32_t address) {
    Core& c = *core_;
    if (const uint8_t* const page = c.page_read[address >> kPageShift]) {
        return uint16_t(page[address & kPageMask] | (page[(address & kPageMask) + 1] << 8));
    }
    if (in_io(address)) {
        const uint32_t offset = io_offset(address);
        switch (c.read_access[offset / 2]) {
            case Access::Plain: case Access::Ic:
                return c.io_word(offset);
            case Access::Core:
                return read_core_register(uint16_t(address));
            case Access::Device: {
                Device& device = *owner_[offset / 2];
                device.sync(now());
                const uint16_t value = device.read(address);
                after_access(device);
                return value;
            }
            case Access::Unclaimed:
                break;
        }
        if (in_global_bank(address)) {
            return c.s.r[(address - c.s.cp) / 2];
        }
        for (const Range& r : cfg.ram) {
            if (address >= r.begin && address < r.end) {
                return c.io_word(offset);
            }
        }
        if (on_unmodelled) {
            on_unmodelled(address, false, 0);
        }
        return c.io_word(offset);
    }
    if (on_unmodelled) {
        on_unmodelled(address, false, 0);
    }
    return 0;
}

void Machine::write_word(uint32_t address, uint16_t value, uint16_t mask) {
    Core& c = *core_;
    if (uint8_t* const page = c.page_write[address >> kPageShift]) {
        const uint32_t k = address & kPageMask;
        if ((mask & 0x00FF) != 0) {
            page[k] = uint8_t(value);
        }
        if ((mask & 0xFF00) != 0) {
            page[k + 1] = uint8_t(value >> 8);
        }
        return;
    }
    if (in_io(address)) {
        const uint32_t offset = io_offset(address);
        if (in_sfr_area(address)) {
            mask = 0xFFFF;
        }
        const auto merge = [&](uint16_t old) { return uint16_t((old & ~mask) | value); };
        switch (c.write_access[offset / 2]) {
            case Access::Plain:
                c.set_io_word(offset, merge(c.io_word(offset)));
                return;
            case Access::Ic:
                write_ic(offset, value);
                return;
            case Access::Core:
                write_core_register(uint16_t(address), value);
                return;
            case Access::Device: {
                Device& device = *owner_[offset / 2];
                device.sync(now());
                device.write(address, value, mask);
                after_access(device);
                return;
            }
            case Access::Unclaimed:
                break;
        }
        if (in_global_bank(address)) {
            uint16_t& r = c.s.r[(address - c.s.cp) / 2];
            r = merge(r);
            return;
        }
        for (const Range& r : cfg.ram) {
            if (address >= r.begin && address < r.end) {
                c.set_io_word(offset, merge(c.io_word(offset)));
                return;
            }
        }
        if (on_unmodelled) {
            on_unmodelled(address, true, value);
        }
        if (address >= 0xE000) {
            c.set_io_word(offset, merge(c.io_word(offset)));  // a register nobody models is at least storage
        }
        return;
    }
    if (in_flash(address)) {
        if (on_flash_write) {
            on_flash_write(address, value);
        }
        return;
    }
    if (on_unmodelled) {
        on_unmodelled(address, true, value);
    }
}

uint16_t Machine::read16_slow(uint32_t address) {
    if ((address & 1) != 0) {
        raise_trap(0x0A, 0x0004);
        address &= ~1u;
    }
    const uint16_t value = read_word(address);
    if (!data_watches_.empty()) {
        check_data_watch(address, uint8_t(value), false);
        check_data_watch(address + 1, uint8_t(value >> 8), false);
    }
    return value;
}

uint8_t Machine::read8_slow(uint32_t address) {
    const auto value = uint8_t(read_word(address & ~1u) >> (8 * (address & 1)));
    if (!data_watches_.empty()) {
        check_data_watch(address, value, false);
    }
    return value;
}

void Machine::write16_slow(uint32_t address, uint16_t value) {
    if ((address & 1) != 0) {
        raise_trap(0x0A, 0x0004);
        address &= ~1u;
    }
    write_word(address, value, 0xFFFF);
    if (!data_watches_.empty()) {
        check_data_watch(address, uint8_t(value), true);
        check_data_watch(address + 1, uint8_t(value >> 8), true);
    }
}

void Machine::write8_slow(uint32_t address, uint8_t value) {
    const unsigned shift = 8 * (address & 1);
    write_word(address & ~1u, uint16_t(value << shift), uint16_t(0xFF << shift));
    if (!data_watches_.empty()) {
        check_data_watch(address, value, true);
    }
}

void Machine::after_access(const Device& device) {
    if (device.slot_ == Device::kNoSlot) {
        return;
    }
    const uint64_t next = device.next_event();
    schedule_[device.slot_].next = next;
    if (next < quantum_end_) {
        end_quantum();
    }
}

bool Machine::peek(uint32_t address, uint8_t& value) {
    address &= 0xFF'FFFF;
    const Core& c = *core_;
    if (const uint8_t* const page = c.page_read[address >> kPageShift]) {
        value = page[address & kPageMask];
        return true;
    }
    if (!in_io(address)) {
        return false;
    }
    const uint32_t offset = io_offset(address & ~1u);
    uint16_t word = c.io_word(offset);
    if (in_global_bank(address)) {
        word = c.s.r[(address - c.s.cp) / 2];
    } else if (c.read_access[offset / 2] == Access::Core) {
        const uint16_t mdc = c.s.mdc;
        word = read_core_register(uint16_t(address & ~1u));
        core_->s.mdc = mdc;
    } else if (Device* const device = owner_[offset / 2]) {
        device->sync(now());
        word = device->peek(address & ~1u);
    }
    value = uint8_t(word >> (8 * (address & 1)));
    return true;
}

uint16_t Machine::peek16(uint32_t address) {
    uint8_t low = 0;
    uint8_t high = 0;
    peek(address, low);
    peek(address + 1, high);
    return uint16_t(low | (high << 8));
}

bool Machine::poke(uint32_t address, uint8_t value) {
    address &= 0xFF'FFFF;
    if (!in_io(address) && core_->page_write[address >> kPageShift] == nullptr) {
        return false;
    }
    const unsigned shift = 8 * (address & 1);
    if (in_sfr_area(address)) {
        const uint16_t other = uint16_t(peek16(address & ~1u) & ~(0xFF << shift));
        write_word(address & ~1u, uint16_t(other | (value << shift)), 0xFFFF);
    } else {
        write_word(address & ~1u, uint16_t(value << shift), uint16_t(0xFF << shift));
    }
    return true;
}

// ---------------------------------------------------------------------------------------------- interrupts, PEC, traps

void Machine::arbitrate() {
    unsigned best = 0;
    unsigned winner = 0;
    for (size_t half = 0; half < pending_.size(); half++) {
        for (uint64_t left = pending_[half]; left != 0; left &= left - 1) {
            const auto node = unsigned(64 * half) + unsigned(std::countr_zero(left));
            const uint16_t ic = core_->io_word(node_ic_[node]);
            const unsigned priority = priority_of(ic);
            if (priority > best) {
                best = priority;
                winner = node;
            }
        }
    }
    irq_priority_ = best;
    core_->irq_level = best == 0 ? uint8_t{0} : uint8_t((best - 1) >> 3);
    core_->irq_node = uint8_t(winner);
    update_due();
}

void Machine::write_ic(uint32_t offset, uint16_t value) {
    core_->set_io_word(offset, value & 0x1FF);
    const unsigned node = ic_node_[offset / 2];
    const uint64_t bit = uint64_t(1) << (node & 63);
    uint64_t& word = pending_[node >> 6];
    const bool now_pending = (value & (kIcIr | kIcIe)) == (kIcIr | kIcIe);
    word = now_pending ? word | bit : word & ~bit;
    // Only the winner's going, or another as strong or stronger, changes who wins.
    const bool was_winner = irq_priority_ != 0 && core_->irq_node == node;
    if (was_winner ? !now_pending || priority_of(value) != irq_priority_ : now_pending && priority_of(value) >= irq_priority_) {
        arbitrate();
    }
}

void Machine::request(unsigned node) {
    const uint32_t offset = node_ic_.at(node);
    if (offset != 0) {
        write_ic(offset, uint16_t(core_->io_word(offset) | kIcIr));
    }
}

void Machine::raise_trap(unsigned number, uint16_t tfr_bit) {
    core_->s.trap = uint8_t(number);
    core_->s.tfr |= tfr_bit;
}

void Machine::enter_trap(unsigned number, bool hardware) {
    CpuState& s = cpu();
    const uint16_t old = s.psw;
    if (hardware) {
        s.cycles += 6;
        write_psw(uint16_t((old & ~psw::kBank) | psw::kIlvl));
    }
    push(old);
    if ((s.cpucon1 & 0x08) == 0) {
        push(uint16_t(s.pc >> 16));
    }
    push(uint16_t(s.pc));
    s.pc = vector(number);
}

bool Machine::serve_pec(unsigned node) {
    Core& c = *core_;
    const uint32_t ic_offset = node_ic_[node];
    const uint16_t ic = c.io_word(ic_offset);
    const unsigned level = ic >> 2 & 0xF;
    if (level < 8 || (ic & 0x100) != 0) {
        return false;  // PEC channels are for GPX = 0
    }
    const unsigned channel = (level & 1) << 2 | (ic & 3u);
    const uint32_t pecc = sfr::kPecc0 + 2 * channel;
    const uint16_t control = c.io_word(pecc);
    const unsigned count = control & 0xFF;
    if (count == 0 || (15 - level) / 2 != (control >> 12 & 3u)) {
        return false;
    }
    const uint32_t srcp = kSrcp0 + 4 * channel;
    const uint32_t dstp = srcp + 2;
    const uint16_t segments = c.io_word(kPecseg0 + 2 * channel);
    const uint32_t source = uint32_t(segments >> 8) << 16 | c.io_word(srcp);
    const uint32_t destination = uint32_t(segments & 0xFF) << 16 | c.io_word(dstp);
    const bool byte = (control & 0x100) != 0;

    c.s.cycles += 1;
    pec_transfers_++;
    // The request is taken before the data moves: the transfer may raise the next one (a transmit buffer emptied).
    const bool last = count == 1;
    const bool keep_request = last && (control & 0x4000) == 0;
    if (count != 0xFF) {
        c.set_io_word(pecc, uint16_t(control - 1));
    }
    if (!keep_request) {
        write_ic(ic_offset, uint16_t(ic & ~kIcIr));
    }
    const auto step = [&c, byte](uint32_t pointer) {
        const uint16_t old = c.io_word(pointer);
        const uint16_t top = byte ? 0xFFFF : 0xFFFE;
        if (old < top) {
            c.set_io_word(pointer, uint16_t(old + (byte ? 1 : 2)));
        }
    };
    if ((control & 0x0200) != 0) {
        step(dstp);
    }
    if ((control & 0x0400) != 0) {
        step(srcp);
    }
    if (recorder_ != nullptr) {
        recorder_->moved(source, destination, byte ? 1 : 2);
    }
    if (byte) {
        write8(destination, read8(source));
    } else {
        write16(destination, read16(source));
    }
    if (last && !keep_request) {
        const uint16_t isnc = c.io_word(sfr::kPecisnc);
        c.set_io_word(sfr::kPecisnc, uint16_t(isnc | (2u << (2 * channel))));
        if ((isnc >> (2 * channel) & 1) != 0) {
            request(kEopNode);
        }
    }
    return true;
}

void Machine::take_request() {
    Core& c = *core_;
    CpuState& s = c.s;
    const unsigned node = c.irq_node;
    if (serve_pec(node)) {
        return;
    }
    const uint32_t ic_offset = node_ic_[node];
    const uint16_t ic = c.io_word(ic_offset);
    const unsigned level = ic >> 2 & 0xF;
    unsigned bank = 0;
    if (level >= 12) {
        const unsigned group = (ic >> 8 & 1u) << 2 | (ic & 3u);
        const uint32_t select = kBnksel0 + 4 * (group >> 2) + 2 * (level >> 1 & 1);
        bank = c.io_word(select) >> (2 * ((level & 1) << 2 | (group & 3))) & 3u;
    }
    interrupts_taken_++;
    s.cycles += 8;
    const uint16_t old = s.psw;
    s.psw = uint16_t(s.psw & ~psw::kIen);  // nothing is due while the state is being saved
    write_ic(ic_offset, uint16_t(ic & ~kIcIr));
    s.psw = old;
    write_psw(uint16_t((old & ~uint32_t{psw::kIlvl | psw::kBank}) | (level << 12) | (bank << 8)));
    push(old);
    if ((s.cpucon1 & 0x08) == 0) {
        push(uint16_t(s.pc >> 16));
    }
    push(uint16_t(s.pc));
    s.pc = vector(node);
}

// ---------------------------------------------------------------------------------------------- watches

void Machine::watch_pc(uint32_t pc, bool on) {
    std::erase(pc_watches_, pc);
    if (on) {
        pc_watches_.push_back(pc);
    }
}

void Machine::clear_pc_watches() {
    pc_watches_.clear();
}

bool Machine::pc_watched(uint32_t pc) const {
    return std::ranges::find(pc_watches_, pc) != pc_watches_.end();
}

int Machine::add_data_watch(DataWatch watch) {
    const int id = next_watch_id_++;
    data_watches_.emplace_back(id, std::move(watch));
    return id;
}

void Machine::remove_data_watch(int id) {
    std::erase_if(data_watches_, [id](const auto& entry) { return entry.first == id; });
}

void Machine::check_data_watch(uint32_t address, uint8_t value, bool write) {
    for (auto& [id, watch] : data_watches_) {
        if (address < watch.begin || address >= watch.end || !(write ? watch.on_write : watch.on_read)) {
            continue;
        }
        if (watch.fn && watch.fn(address, value, write)) {
            request_break();
        }
    }
}

// ---------------------------------------------------------------------------------------------- running

// Most quanta are a PEC transfer while the program waits, and need no engine.
bool Machine::idles() {
    Core& c = *core_;
    CpuState& s = c.s;
    while (s.cycles < c.limit && (c.irq_due || s.trap != 0) && take_pending(c, *this)) {
    }
    if (s.cycles < c.limit && s.ext_left == 0 && s.trap == 0) {
        if (s.pc != idle_pc_) {
            return false;
        }
        s.cycles = std::max(s.cycles + decode_cache_.get(c, s.pc).cycles, c.limit);  // as execute() has it
    }
    return s.cycles >= c.limit;
}

Stop Machine::run_engine() {
    // (the interpreter does without: it is what the others are compared to)
    if (cfg.engine != Engine::Interpreter && pc_watches_.empty() && data_watches_.empty()) {
        if (idles()) {
            return Stop{StopKind::Limit, cpu().pc};
        }
        if (in_flash(cpu().pc) && (cpu().pc & 1) == 0) {
            const Insn& in = decode_cache_.get(*core_, cpu().pc);
            if (in.op == Op::Jmpr && in.cc == cc::kUc && in.target == uint16_t(cpu().pc)) {
                idle_pc_ = cpu().pc;
            }
        }
    }
    if (recorder_ != nullptr) {
        return run_recorded(*core_, *this, *recorder_);
    }
    switch (cfg.engine) {
        case Engine::Interpreter:
            return interpret(*core_, *this);
        case Engine::Jit:
            if (kHostHasJit && pc_watches_.empty() && data_watches_.empty()) {
                if (!jit_) {
                    jit_ = std::make_unique<jit::JitEngine>(*core_, *this);
                    jit_->set_threshold(cfg.jit_threshold);
                }
                return jit_->run();
            }
            [[fallthrough]];
        case Engine::Block:
            return run_blocks(*core_, *this);
    }
    return Stop{StopKind::Limit, cpu().pc};
}

Stop Machine::run_until(uint64_t until) {
    CpuState& s = cpu();
    break_requested_ = false;
    ask_events();  // anything may have happened since the last run

    while (s.cycles < until) {
        if (exit_requested_.load(std::memory_order_relaxed)) {
            return Stop{StopKind::Exit, s.pc};
        }
        if (reset_pending_) {
            reset_pending_ = false;
            reset();
            events_stale_ = true;
        }
        const uint64_t next = sync_due(s.cycles);
        if (reset_pending_) {
            continue;  // the watchdog
        }

        const uint64_t end = std::min({until, next, s.cycles + cfg.max_quantum});
        if (sleeping_) {
            // any enabled request wakes the CPU, whether or not it may then be taken
            if ((pending_[0] | pending_[1]) == 0 && s.trap == 0) {
                s.cycles = std::max(end, s.cycles + 1);
                continue;
            }
            sleeping_ = false;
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
            case StopKind::None:
            case StopKind::Break:
            case StopKind::Exit:
                break;
        }
        if (break_requested_) {
            break_requested_ = false;
            return Stop{StopKind::Break, s.pc};
        }
    }

    if (reset_pending_) {
        reset_pending_ = false;
        reset();
        events_stale_ = true;
    }
    sync_due(s.cycles);
    return Stop{StopKind::Limit, s.pc};
}

// ---------------------------------------------------------------------------------------------- snapshots

Machine::Snapshot Machine::snapshot() const {
    Snapshot out;
    out.cpu = cpu();
    out.memory.assign(core_->io.begin(), core_->io.end());
    out.memory.insert(out.memory.end(), core_->psram.begin(), core_->psram.end());
    for (const auto& device : devices_) {
        device->save(out.devices);
    }
    common::put_value(out.devices, pending_);
    out.sleeping = sleeping_;
    return out;
}

void Machine::restore(const Snapshot& in) {
    cpu() = in.cpu;
    const auto split = in.memory.begin() + std::ptrdiff_t(core_->io.size());
    std::copy(in.memory.begin(), split, core_->io.begin());
    std::copy(split, in.memory.end(), core_->psram.begin());
    const uint8_t* p = in.devices.data();
    for (const auto& device : devices_) {
        device->load(p);
    }
    common::get_value(p, pending_);
    sleeping_ = in.sleeping;
    reset_pending_ = false;
    remap();
    arbitrate();
}

}  // namespace sim::c166
