#include "zynq7000/mpcore.h"

#include <algorithm>
#include <bit>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> watchdog_reset;
sim::model_gap::Once<1> sub_word_access;
sim::model_gap::Once<1> fiq_enable;
sim::model_gap::Once<0x800> unmodelled_register;

constexpr uint32_t kScu = 0x000, kCpuInterface = 0x100, kGlobalTimer = 0x200, kPrivateTimers = 0x600,
                   kDistributor = 0x1000;

bool in(uint32_t offset, uint32_t lo, uint32_t hi) {
    return offset >= lo && offset < hi;
}

}  // namespace

MpCore::MpCore(armv7::Machine& m) : MmioDevice("mpcore", common::Timing::Timed), m_(m), cores_(m.core_count()) {
    reset();
}

// ------------------------------------------------------------------------------------------------ timers

uint32_t MpCore::Timer::value(uint64_t now) const {
    if (!enabled() || now < base) {
        return enabled() ? 0 : counter;  // before `base`: just past a zero, about to reload
    }
    const uint64_t elapsed = (now - base) / divider();
    if (elapsed <= counter) {
        return static_cast<uint32_t>(counter - elapsed);
    }
    if ((control & 2) == 0 || !armed) {
        return 0;
    }
    const uint64_t period = uint64_t(load) + 1;
    return static_cast<uint32_t>(load - (elapsed - counter - 1) % period);
}

uint64_t MpCore::Timer::zero_at() const {
    return enabled() && armed ? base + uint64_t(counter) * divider() : kNever;
}

uint64_t MpCore::global_counter(uint64_t now) const {
    if (!gt_enabled_ || now < gt_base_) {
        return gt_counter_;
    }
    const uint64_t ticks = (now - gt_base_) / kPeriphDivider;
    return gt_counter_ + (gt_prescaler_ == 0 ? ticks : ticks / (gt_prescaler_ + 1));  // (firmware spins on this)
}

uint64_t MpCore::global_compare_at(const PerCore& c) const {
    if (!gt_enabled_ || !c.gt_armed || (c.gt_control & 2) == 0) {
        return kNever;
    }
    if (c.gt_compare <= gt_counter_) {
        return gt_base_;
    }
    const uint64_t ticks = c.gt_compare - gt_counter_;
    const uint64_t div = kPeriphDivider * (gt_prescaler_ + 1);
    return ticks > (kNever - gt_base_) / div ? kNever : gt_base_ + ticks * div;
}

uint64_t MpCore::next_event() const {
    return next_event_;
}

void MpCore::timers_changed() {
    static_assert(kPeriphDivider == 2);
    next_event_ = earliest_timer();
    global_timer_ = {.offset = kGlobalTimer,
                     .shift = 1,
                     .value = gt_counter_,
                     .base = gt_base_,
                     .until = gt_enabled_ && gt_prescaler_ == 0 ? next_event_ : 0};
}

uint64_t MpCore::earliest_timer() const {
    uint64_t next = kNever;
    for (unsigned k = 0; k < cores_; ++k) {
        const PerCore& c = core_[k];
        next = std::min({next, c.timer.zero_at(), c.watchdog.zero_at(), global_compare_at(c)});
    }
    return next;
}

void MpCore::sync(uint64_t now) {
    if (now >= next_event_) {
        run_timers(now);
        timers_changed();
    }
}

// Every event due by `now`, in time order (a timer that reloads may be due more than once).
void MpCore::run_timers(uint64_t now) {
    for (;;) {
        uint64_t at = kNever;
        unsigned which = 0, kind = 0;
        for (unsigned k = 0; k < cores_; ++k) {
            const uint64_t t[3] = {core_[k].timer.zero_at(), core_[k].watchdog.zero_at(), global_compare_at(core_[k])};
            for (unsigned i = 0; i < 3; ++i) {
                if (t[i] < at) {
                    at = t[i];
                    which = k;
                    kind = i;
                }
            }
        }
        if (at > now) {
            return;
        }
        PerCore& c = core_[which];
        if (kind == 2) {
            c.gt_status = 1;
            if ((c.gt_control & 4) != 0) {
                raise_ppi(which, irq::kGlobalTimer);
            }
            if ((c.gt_control & 8) != 0 && c.gt_increment != 0) {
                c.gt_compare += c.gt_increment;
            } else {
                c.gt_armed = false;
            }
            continue;
        }
        Timer& t = kind == 0 ? c.timer : c.watchdog;
        const bool watchdog_mode = kind == 1 && (t.control & 8) != 0;
        if (watchdog_mode) {
            c.watchdog_reset = 1;
            sim::model_gap::warn(watchdog_reset, "mpcore: core {}'s watchdog expired: the reset is not modelled",
                                 which);
        } else {
            t.status = 1;
            if ((t.control & 4) != 0) {
                raise_ppi(which, kind == 0 ? irq::kPrivateTimer : irq::kPrivateWatchdog);
            }
        }
        if ((t.control & 2) != 0) {
            t.counter = t.load;
            t.base = at + t.divider();  // the count after 0 is the reload
            t.armed = true;
        } else {
            t.counter = 0;
            t.base = at;
            t.armed = false;
        }
    }
}

uint32_t MpCore::timer_read(unsigned core, uint32_t offset) {
    PerCore& c = core_[core];
    Timer& t = offset < 0x20 ? c.timer : c.watchdog;
    const uint64_t now = m_.now();
    switch (offset & 0x1F) {
        case 0x00:
            return t.load;
        case 0x04:
            return t.value(now);
        case 0x08:
            return t.control;
        case 0x0C:
            return t.status;
        case 0x10:
            return offset == 0x30 ? c.watchdog_reset : 0;
        default:
            return 0;
    }
}

void MpCore::timer_write(unsigned core, uint32_t offset, uint32_t value) {
    PerCore& c = core_[core];
    const bool watchdog = offset >= 0x20;
    Timer& t = watchdog ? c.watchdog : c.timer;
    const uint64_t now = m_.now();
    switch (offset & 0x1F) {
        case 0x00:  // load: also the counter
            t.load = value;
            t.set(now, value);
            break;
        case 0x04:
            t.set(now, value);
            break;
        case 0x08: {
            const uint32_t current = t.value(now);
            // watchdog mode is left only through the disable register
            t.control = watchdog ? (value & 0xFF0F) | (t.control & 8) | (value & 8) : value & 0xFF07;
            t.counter = current;
            t.base = now;
            t.armed = t.armed || current != 0;
            break;
        }
        case 0x0C:
            t.status &= ~value;
            break;
        case 0x10:
            if (offset == 0x30) {
                c.watchdog_reset &= ~value;
            }
            break;
        case 0x14:
            if (offset == 0x34) {
                if (value == 0x12345678) {
                    c.watchdog_disable_step = 1;
                } else if (value == 0x87654321 && c.watchdog_disable_step == 1) {
                    c.watchdog.control &= ~8u;
                    c.watchdog_disable_step = 0;
                } else {
                    c.watchdog_disable_step = 0;
                }
            }
            break;
        default:
            break;
    }
}

uint32_t MpCore::global_timer_read(unsigned core, uint32_t offset) {
    PerCore& c = core_[core];
    const uint64_t now = m_.now();
    switch (offset) {
        case 0x00:
            return static_cast<uint32_t>(global_counter(now));
        case 0x04:
            return static_cast<uint32_t>(global_counter(now) >> 32);
        case 0x08:
            return (gt_prescaler_ << 8) | c.gt_control | (gt_enabled_ ? 1u : 0u);
        case 0x0C:
            return c.gt_status;
        case 0x10:
            return static_cast<uint32_t>(c.gt_compare);
        case 0x14:
            return static_cast<uint32_t>(c.gt_compare >> 32);
        case 0x18:
            return c.gt_increment;
        default:
            return 0;
    }
}

void MpCore::global_timer_write(unsigned core, uint32_t offset, uint32_t value) {
    PerCore& c = core_[core];
    const uint64_t now = m_.now();
    // the counter is re-based on every write that could change its rate or value, so it never jumps
    gt_counter_ = global_counter(now);
    gt_base_ = now;
    switch (offset) {
        case 0x00:
            gt_counter_ = (gt_counter_ & ~uint64_t(0xFFFFFFFF)) | value;
            break;
        case 0x04:
            gt_counter_ = (gt_counter_ & 0xFFFFFFFF) | uint64_t(value) << 32;
            break;
        case 0x08:
            gt_enabled_ = (value & 1) != 0;
            gt_prescaler_ = (value >> 8) & 0xFF;
            c.gt_control = value & 0xE;
            c.gt_armed = true;
            break;
        case 0x0C:
            c.gt_status &= ~value;
            break;
        case 0x10:
            c.gt_compare = (c.gt_compare & ~uint64_t(0xFFFFFFFF)) | value;
            c.gt_armed = true;
            break;
        case 0x14:
            c.gt_compare = (c.gt_compare & 0xFFFFFFFF) | uint64_t(value) << 32;
            c.gt_armed = true;
            break;
        case 0x18:
            c.gt_increment = value;
            break;
        default:
            break;
    }
}

// --------------------------------------------------------------------------------------------------- GIC

bool MpCore::edge(unsigned id) const {
    if (id < 16) {
        return true;
    }
    if (id < 32) {
        return id == irq::kGlobalTimer || id == irq::kPrivateTimer || id == irq::kPrivateWatchdog;
    }
    return ((config_[id / 16] >> ((id % 16) * 2 + 1)) & 1) != 0;
}

bool MpCore::enabled(unsigned core, unsigned id) const {
    if (id < 16) {
        return true;
    }
    if (id < 32) {
        return ((core_[core].ppi_enabled >> (id - 16)) & 1) != 0;
    }
    return enabled_[id];
}

bool MpCore::pending(unsigned core, unsigned id) const {
    if (id < 16) {
        return core_[core].sgi_sources[id] != 0;
    }
    if (id < 32) {
        return ((core_[core].ppi_pending >> (id - 16)) & 1) != 0;
    }
    return latched_[id] || (!edge(id) && line_[id]);
}

bool MpCore::active(unsigned core, unsigned id) const {
    if (id < 16) {
        return ((core_[core].sgi_active >> id) & 1) != 0;
    }
    if (id < 32) {
        return ((core_[core].ppi_active >> (id - 16)) & 1) != 0;
    }
    return active_[id];
}

uint8_t MpCore::priority(unsigned core, unsigned id) const {
    return id < 32 ? core_[core].priority[id] : priority_[id];
}

void MpCore::raise_ppi(unsigned core, unsigned id) {
    core_[core].ppi_pending = static_cast<uint16_t>(core_[core].ppi_pending | (1u << (id - 16)));
    update();
}

void MpCore::set_line(int id, bool on) {
    const auto n = static_cast<unsigned>(id);
    if (n < 32 || n >= kInterrupts) {
        return;
    }
    if (on && !line_[n] && edge(n)) {
        latched_[n] = true;
    }
    line_[n] = on;
    update();
}

unsigned MpCore::highest_pending(unsigned core) const {
    unsigned best = 1023;
    unsigned best_priority = 0x100;
    for (unsigned id = 0; id < kInterrupts; ++id) {
        if (id >= 32 && ((targets_[id] >> core) & 1) == 0) {
            continue;
        }
        if (pending(core, id) && enabled(core, id) && !active(core, id) && priority(core, id) < best_priority) {
            best = id;
            best_priority = priority(core, id);
        }
    }
    return best;
}

uint32_t MpCore::running_priority(unsigned core) const {
    uint32_t p = 0xFF;
    const PerCore& c = core_[core];
    for (uint32_t i = 0; i < c.active_count; ++i) {
        p = std::min<uint32_t>(p, priority(core, c.active[i] & 0x3FF));
    }
    return p;
}

void MpCore::update() {
    for (unsigned k = 0; k < cores_; ++k) {
        const unsigned id = highest_pending(k);
        const bool on = (dcr_ & 1) != 0 && (core_[k].ctlr & 1) != 0 && id != 1023 &&
                        priority(k, id) < core_[k].pmr && priority(k, id) < running_priority(k);
        if (on != signalled_[k]) {
            signalled_[k] = on;
            m_.set_irq(k, on);
        }
    }
}

uint32_t MpCore::cpu_interface_read(unsigned core, uint32_t offset, bool side_effects) {
    PerCore& c = core_[core];
    switch (offset) {
        case 0x00:
            return c.ctlr;
        case 0x04:
            return c.pmr;
        case 0x08:
            return c.bpr;
        case 0x0C: {  // ICCIAR
            const unsigned id = highest_pending(core);
            if ((dcr_ & 1) == 0 || (c.ctlr & 1) == 0 || id == 1023 || priority(core, id) >= c.pmr ||
                priority(core, id) >= running_priority(core)) {
                return 1023;
            }
            uint32_t value = id;
            if (id < 16) {
                const auto source = static_cast<unsigned>(std::countr_zero(c.sgi_sources[id]));
                value |= source << 10;
                if (side_effects) {
                    c.sgi_sources[id] = static_cast<uint8_t>(c.sgi_sources[id] & ~(1u << source));
                    c.sgi_active = static_cast<uint16_t>(c.sgi_active | (1u << id));
                    c.sgi_active_source[id] = static_cast<uint8_t>(source);
                }
            } else if (id < 32) {
                if (side_effects) {
                    c.ppi_pending = static_cast<uint16_t>(c.ppi_pending & ~(1u << (id - 16)));
                    c.ppi_active = static_cast<uint16_t>(c.ppi_active | (1u << (id - 16)));
                }
            } else if (side_effects) {
                latched_[id] = false;
                active_[id] = true;
            }
            if (side_effects && c.active_count < c.active.size()) {
                c.active[c.active_count++] = value;
                update();
            }
            return value;
        }
        case 0x14:
            return running_priority(core);
        case 0x18:
            return highest_pending(core);
        case 0xFC:
            return 0x3901243B;  // ICCIDR
        default:
            return 0;
    }
}

void MpCore::cpu_interface_write(unsigned core, uint32_t offset, uint32_t value) {
    PerCore& c = core_[core];
    switch (offset) {
        case 0x00:
            c.ctlr = value & 0x1F;
            if ((value & 0x8) != 0) {
                sim::model_gap::warn(fiq_enable, "mpcore: GIC FIQEn set: group 0 still signals IRQ");
            }
            break;
        case 0x04:
            c.pmr = value & 0xF8;
            break;
        case 0x08:
            c.bpr = std::max<uint32_t>(value & 7, 2);
            break;
        case 0x10: {  // ICCEOIR: the most recent acknowledge of this ID ends
            const uint32_t id = value & 0x3FF;
            for (uint32_t i = c.active_count; i-- > 0;) {
                if ((c.active[i] & 0x3FF) != id) {
                    continue;
                }
                std::copy(c.active.begin() + i + 1, c.active.begin() + c.active_count, c.active.begin() + i);
                c.active_count--;
                if (id < 16) {
                    c.sgi_active = static_cast<uint16_t>(c.sgi_active & ~(1u << id));
                } else if (id < 32) {
                    c.ppi_active = static_cast<uint16_t>(c.ppi_active & ~(1u << (id - 16)));
                } else if (id < kInterrupts) {
                    active_[id] = false;
                }
                break;
            }
            update();
            break;
        }
        default:
            break;
    }
}

uint32_t MpCore::distributor_read(unsigned core, uint32_t offset) const {
    const PerCore& c = core_[core];
    const auto bits = [&](uint32_t base, auto&& test) {
        uint32_t v = 0;
        const uint32_t first = (offset - base) / 4 * 32;
        for (uint32_t i = 0; i < 32 && first + i < kInterrupts; ++i) {
            v |= test(first + i) ? 1u << i : 0u;
        }
        return v;
    };
    const auto bytes = [&](uint32_t base, auto&& value) {
        uint32_t v = 0;
        const uint32_t first = offset - base;
        for (uint32_t i = 0; i < 4 && first + i < kInterrupts; ++i) {
            v |= uint32_t(value(first + i)) << (8 * i);
        }
        return v;
    };
    if (offset == 0x000) return dcr_;
    if (offset == 0x004) return (kInterrupts / 32 - 1) | (cores_ - 1) << 5 | 1u << 10;  // ICDICTR
    if (offset == 0x008) return 0x0102043B;                                             // ICDIIDR
    if (in(offset, 0x080, 0x080 + kInterrupts / 8)) return security_[(offset - 0x080) / 4];
    if (in(offset, 0x100, 0x100 + kInterrupts / 8) || in(offset, 0x180, 0x180 + kInterrupts / 8)) {
        return bits(offset < 0x180 ? 0x100 : 0x180, [&](unsigned id) { return enabled(core, id); });
    }
    if (in(offset, 0x200, 0x200 + kInterrupts / 8) || in(offset, 0x280, 0x280 + kInterrupts / 8)) {
        return bits(offset < 0x280 ? 0x200 : 0x280, [&](unsigned id) { return pending(core, id); });
    }
    if (in(offset, 0x300, 0x300 + kInterrupts / 8)) {
        return bits(0x300, [&](unsigned id) { return active(core, id); });
    }
    if (in(offset, 0x400, 0x400 + kInterrupts)) {
        return bytes(0x400, [&](unsigned id) { return priority(core, id); });
    }
    if (in(offset, 0x800, 0x800 + kInterrupts)) {
        return bytes(0x800, [&](unsigned id) { return id < 32 ? uint8_t(1u << core) : targets_[id]; });
    }
    if (in(offset, 0xC00, 0xC00 + kInterrupts / 4)) {
        const uint32_t n = (offset - 0xC00) / 4;
        if (n == 0) return 0xAAAAAAAA;  // SGIs: edge
        if (n == 1) return 0x7DC00000;  // PPIs: the timers edge, the legacy nFIQ/nIRQ level
        return config_[n];
    }
    if (in(offset, 0xD04, 0xD04 + kInterrupts / 8 - 4)) {  // SPI status: the lines
        return bits(0xD04 - 4, [&](unsigned id) { return id >= 32 && line_[id]; });
    }
    (void)c;
    return 0;
}

void MpCore::distributor_write(unsigned core, uint32_t offset, uint32_t value) {
    PerCore& c = core_[core];
    const auto each = [&](uint32_t base, auto&& apply) {
        const uint32_t first = (offset - base) / 4 * 32;
        for (uint32_t i = 0; i < 32 && first + i < kInterrupts; ++i) {
            if ((value >> i) & 1) apply(first + i);
        }
    };
    const auto set_ppi = [](uint16_t& bits, unsigned id, bool on) {
        const auto bit = static_cast<uint16_t>(1u << (id - 16));
        bits = static_cast<uint16_t>(on ? bits | bit : bits & ~bit);
    };
    if (offset == 0x000) {
        dcr_ = value & 3;
    } else if (in(offset, 0x080, 0x080 + kInterrupts / 8)) {
        security_[(offset - 0x080) / 4] = value;
    } else if (in(offset, 0x100, 0x100 + kInterrupts / 8) || in(offset, 0x180, 0x180 + kInterrupts / 8)) {
        const bool on = offset < 0x180;
        each(on ? 0x100 : 0x180, [&](unsigned id) {
            if (id >= 32) enabled_[id] = on;
            else if (id >= 16) set_ppi(c.ppi_enabled, id, on);
        });
    } else if (in(offset, 0x200, 0x200 + kInterrupts / 8) || in(offset, 0x280, 0x280 + kInterrupts / 8)) {
        const bool on = offset < 0x280;
        each(on ? 0x200 : 0x280, [&](unsigned id) {
            if (id >= 32) latched_[id] = on;
            else if (id >= 16) set_ppi(c.ppi_pending, id, on);
        });
    } else if (in(offset, 0x400, 0x400 + kInterrupts)) {
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t id = offset - 0x400 + i;
            const auto p = static_cast<uint8_t>((value >> (8 * i)) & 0xF8);
            if (id < 32) c.priority[id] = p;
            else if (id < kInterrupts) priority_[id] = p;
        }
    } else if (in(offset, 0x800, 0x800 + kInterrupts)) {
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t id = offset - 0x800 + i;
            if (id >= 32 && id < kInterrupts) {
                targets_[id] = static_cast<uint8_t>((value >> (8 * i)) & ((1u << cores_) - 1));
            }
        }
    } else if (in(offset, 0xC08, 0xC00 + kInterrupts / 4)) {
        config_[(offset - 0xC00) / 4] = value;
    } else if (offset == 0xF00) {  // ICDSGIR
        const unsigned id = value & 0xF;
        uint32_t targets = (value >> 16) & 0xFF;
        switch ((value >> 24) & 3) {
            case 1:
                targets = ((1u << cores_) - 1) & ~(1u << core);
                break;
            case 2:
                targets = 1u << core;
                break;
            default:
                break;
        }
        for (unsigned k = 0; k < cores_; ++k) {
            if ((targets >> k) & 1) {
                core_[k].sgi_sources[id] = static_cast<uint8_t>(core_[k].sgi_sources[id] | (1u << core));
            }
        }
    } else {
        return;
    }
    update();
}

// --------------------------------------------------------------------------------------------------- SCU

uint32_t MpCore::scu_read(uint32_t offset) const {
    switch (offset) {
        case 0x00:
            return scu_control_;
        case 0x04: {  // configuration: the cores, which are in SMP mode (ACTLR.SMP), 16 KB tag RAMs
            uint32_t smp = 0;
            for (unsigned k = 0; k < cores_; ++k) {
                smp |= ((m_.core(k).state.cp15.actlr >> 6) & 1) << k;
            }
            return (cores_ - 1) | smp << 4;
        }
        case 0x08:
            return scu_power_;
        case 0x40:
            return scu_filter_start_;
        case 0x44:
            return scu_filter_end_;
        case 0x50:
            return scu_sac_;
        case 0x54:
            return scu_snsac_;
        default:
            return 0;
    }
}

void MpCore::scu_write(uint32_t offset, uint32_t value) {
    switch (offset) {
        case 0x00:
            scu_control_ = value & 0x7F;
            break;
        case 0x08:
            scu_power_ = value;
            break;
        case 0x0C:  // invalidate all: there are no tags
            break;
        case 0x40:
            scu_filter_start_ = value & 0xFFF00000;
            break;
        case 0x44:
            scu_filter_end_ = value & 0xFFF00000;
            break;
        case 0x50:
            scu_sac_ = value & 0xF;
            break;
        case 0x54:
            scu_snsac_ = value & 0xFFF;
            break;
        default:
            break;
    }
}

// ------------------------------------------------------------------------------------------------ the bus

uint32_t MpCore::read_word(uint32_t offset, bool side_effects) {
    const unsigned core = std::min(m_.requester(), cores_ - 1);
    if (offset < kCpuInterface) return scu_read(offset - kScu);
    if (offset < kGlobalTimer) return cpu_interface_read(core, offset - kCpuInterface, side_effects);
    if (offset < kGlobalTimer + 0x20) return global_timer_read(core, offset - kGlobalTimer);
    if (in(offset, kPrivateTimers, kPrivateTimers + 0x40)) return timer_read(core, offset - kPrivateTimers);
    if (in(offset, kDistributor, kDistributor + 0x1000)) return distributor_read(core, offset - kDistributor);
    sim::model_gap::warn(unmodelled_register, (offset / 4) % 0x800, "mpcore: register 0x{:04x} read, not modelled",
                         offset);
    return 0;
}

void MpCore::write_word(uint32_t offset, uint32_t value) {
    const unsigned core = std::min(m_.requester(), cores_ - 1);
    if (offset < kCpuInterface) return scu_write(offset - kScu, value);
    if (offset < kGlobalTimer) return cpu_interface_write(core, offset - kCpuInterface, value);
    if (offset < kGlobalTimer + 0x20) {
        global_timer_write(core, offset - kGlobalTimer, value);
        timers_changed();
        return;
    }
    if (in(offset, kPrivateTimers, kPrivateTimers + 0x40)) {
        timer_write(core, offset - kPrivateTimers, value);
        timers_changed();
        return;
    }
    if (in(offset, kDistributor, kDistributor + 0x1000)) return distributor_write(core, offset - kDistributor, value);
    sim::model_gap::warn(unmodelled_register, (offset / 4) % 0x800,
                         "mpcore: register 0x{:04x} written (0x{:x}), not modelled", offset, value);
}

uint32_t MpCore::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, true), offset, size);
}

uint32_t MpCore::peek(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, false), offset, size);
}

void MpCore::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    if (size == 4) {
        write_word(at, value);
        return;
    }
    // Only the priority and target registers are byte-accessible; the rest take a narrower write as one to the
    // bytes it covers, the others zero (which leaves a set/clear register's other bits alone).
    const bool byte_registers = in(at, kDistributor + 0x400, kDistributor + 0x900);
    if (!byte_registers) {
        sim::model_gap::warn(sub_word_access, "mpcore: {}-byte write at 0x{:04x}", size, offset);
    }
    write_word(at, Word::merge(byte_registers ? read_word(at, false) : 0, offset, size, value));
}

// ---------------------------------------------------------------------------------------- reset, snapshots

void MpCore::reset() {
    core_ = {};
    signalled_ = {};
    scu_control_ = 0;
    scu_power_ = 0;
    scu_filter_start_ = 0x00100000;
    scu_filter_end_ = 0xFFE00000;
    scu_sac_ = 0xF;
    scu_snsac_ = 0;
    dcr_ = 0;
    enabled_ = {};
    latched_ = {};
    line_ = {};
    active_ = {};
    priority_ = {};
    targets_ = {};
    config_ = {};
    config_.fill(0x55555555);
    security_ = {};
    gt_enabled_ = false;
    gt_prescaler_ = 0;
    gt_counter_ = 0;
    gt_base_ = 0;
    timers_changed();
    for (unsigned k = 0; k < cores_; ++k) {
        m_.set_irq(k, false);
    }
}

void MpCore::save(std::vector<uint8_t>& out) const {
    common::put_value(out, core_);
    common::put_value(out, signalled_);
    for (uint32_t v : {scu_control_, scu_power_, scu_filter_start_, scu_filter_end_, scu_sac_, scu_snsac_, dcr_}) {
        common::put_value(out, v);
    }
    common::put_value(out, enabled_);
    common::put_value(out, latched_);
    common::put_value(out, line_);
    common::put_value(out, active_);
    common::put_value(out, priority_);
    common::put_value(out, targets_);
    common::put_value(out, config_);
    common::put_value(out, security_);
    common::put_value(out, gt_enabled_);
    common::put_value(out, gt_prescaler_);
    common::put_value(out, gt_counter_);
    common::put_value(out, gt_base_);
}

void MpCore::load(const uint8_t*& in) {
    common::get_value(in, core_);
    common::get_value(in, signalled_);
    for (uint32_t* v : {&scu_control_, &scu_power_, &scu_filter_start_, &scu_filter_end_, &scu_sac_, &scu_snsac_,
                        &dcr_}) {
        common::get_value(in, *v);
    }
    common::get_value(in, enabled_);
    common::get_value(in, latched_);
    common::get_value(in, line_);
    common::get_value(in, active_);
    common::get_value(in, priority_);
    common::get_value(in, targets_);
    common::get_value(in, config_);
    common::get_value(in, security_);
    common::get_value(in, gt_enabled_);
    common::get_value(in, gt_prescaler_);
    common::get_value(in, gt_counter_);
    common::get_value(in, gt_base_);
    timers_changed();
    for (unsigned k = 0; k < cores_; ++k) {
        m_.set_irq(k, signalled_[k]);
    }
}

}  // namespace sim::zynq7000
