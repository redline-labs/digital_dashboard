#include "mc9s12p/cpmu.h"

#include <algorithm>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mc9s12p/flash.h"

namespace sim::mc9s12p {

namespace {

constexpr uint16_t kSynr = 0x00;
constexpr uint16_t kRefdiv = 0x01;
constexpr uint16_t kPostdiv = 0x02;
constexpr uint16_t kFlg = 0x03;
constexpr uint16_t kInt = 0x04;
constexpr uint16_t kClks = 0x05;
constexpr uint16_t kPll = 0x06;
constexpr uint16_t kRti = 0x07;
constexpr uint16_t kCop = 0x08;
constexpr uint16_t kArmcop = 0x0B;
constexpr uint16_t kIrctrimh = Cpmu::kHigh + 0x08;
constexpr uint16_t kIrctriml = Cpmu::kHigh + 0x09;
constexpr uint16_t kOsc = Cpmu::kHigh + 0x0A;
constexpr uint16_t kProt = Cpmu::kHigh + 0x0B;

constexpr hcs12::DeviceRegister kRegisters[] = {
    {"SYNR", kSynr}, {"REFDIV", kRefdiv}, {"POSTDIV", kPostdiv}, {"FLG", kFlg}, {"INT", kInt},           {"CLKS", kClks},
    {"PLL", kPll},   {"RTI", kRti},       {"COP", kCop},         {"HTCTL", Cpmu::kHigh}, {"LVCTL", Cpmu::kHigh + 1}, {"APICTL", Cpmu::kHigh + 2},
    {"OSC", kOsc},   {"PROT", kProt}};

// FLG
constexpr uint8_t kRtif = 0x80;
constexpr uint8_t kPorf = 0x40;
constexpr uint8_t kLvrf = 0x20;
constexpr uint8_t kLockif = 0x10;
constexpr uint8_t kLock = 0x08;
constexpr uint8_t kIlaf = 0x04;

constexpr uint8_t kPllsel = 0x80;
constexpr uint8_t kWcop = 0x80;
constexpr uint8_t kWrtmask = 0x20;

constexpr uint64_t kTicksPerReference = kTickHz / kReferenceHz;

model_gap::Once<32> stored;
model_gap::Once<1> no_crystal;
model_gap::Once<1> uneven_clock;

}  // namespace

std::span<const hcs12::DeviceRegister> Cpmu::registers() const {
    return kRegisters;
}

void Cpmu::apply_clock() {
    const uint64_t vco = 2 * kReferenceHz * ((regs_[kSynr] & 0x3Fu) + 1);
    const uint64_t pll_divider = locked_ ? (regs_[kPostdiv] & 0x1Fu) + 1 : 4;
    const uint64_t divider = 2 * pll_divider;  // the bus runs at half the PLL's clock
    const uint64_t ticks = std::max<uint64_t>(1, (kTickHz * divider + vco / 2) / vco);
    if (ticks * vco != kTickHz * divider) {
        model_gap::warn(uneven_clock, "cpmu: a bus clock of {} Hz is run at {} Hz, the nearest there is", vco / divider, kTickHz / ticks);
    }
    m->set_ticks_per_cycle(uint32_t(ticks));
}

// LOCK is lost and comes back after t_lock = 150 us + 256 / f_REF.
void Cpmu::relock(uint64_t now) {
    if (locked_) {
        regs_[kFlg] |= kLockif;
    }
    locked_ = false;
    lock_at_ = now + (150 + 256) * kTickHz / 1'000'000;
    apply_clock();
}

uint64_t Cpmu::rti_period() const {
    const uint8_t r = regs_[kRti];
    const uint32_t rate = (r >> 4) & 7;
    const uint64_t modulus = (r & 0x0Fu) + 1;
    if ((r & 0x80) != 0) {
        constexpr std::array<uint32_t, 8> kDecimal{1, 2, 5, 10, 20, 50, 100, 200};
        return modulus * kDecimal[rate] * 1000 * kTicksPerReference;
    }
    return rate == 0 ? 0 : (modulus << (9 + rate)) * kTicksPerReference;
}

uint64_t Cpmu::cop_period() const {
    constexpr std::array<uint32_t, 8> kExponent{0, 14, 16, 18, 20, 22, 23, 24};
    const uint32_t rate = regs_[kCop] & 7;
    return rate == 0 ? 0 : (uint64_t{1} << kExponent[rate]) * kTicksPerReference;
}

void Cpmu::restart_cop(uint64_t now) {
    const uint64_t period = cop_period();
    cop_armed_ = false;
    cop_start_ = now;
    cop_deadline_ = period == 0 ? kNever : now + period;
}

void Cpmu::watchdog_reset() {
    cop_deadline_ = kNever;
    SPDLOG_WARN("cpmu: the watchdog resets the part at t={:.6f} s", m->seconds());
    m->request_reset(hcs12::ResetCause::Cop);
}

void Cpmu::arm_cop(uint64_t now, uint8_t value) {
    if (cop_deadline_ == kNever) {
        return;
    }
    const bool too_early = (regs_[kCop] & kWcop) != 0 && (now - cop_start_) * 4 < cop_period() * 3;
    if (too_early || (value != 0x55 && value != 0xAA)) {
        watchdog_reset();
    } else if (value == 0x55) {
        cop_armed_ = true;
    } else if (cop_armed_) {
        restart_cop(now);
    }
}

uint64_t Cpmu::next_event() const {
    // (an RTI nobody has acknowledged yet changes nothing)
    return std::min({lock_at_, (regs_[kFlg] & kRtif) != 0 ? kNever : rti_at_, cop_deadline_});
}

void Cpmu::sync(uint64_t now) {
    if (now >= lock_at_) {
        lock_at_ = kNever;
        locked_ = true;
        regs_[kFlg] |= kLockif;
        apply_clock();
    }
    if (now >= rti_at_) {
        const uint64_t period = rti_period();
        rti_at_ += ((now - rti_at_) / period + 1) * period;
        regs_[kFlg] |= kRtif;
    }
    if (now >= cop_deadline_) {
        watchdog_reset();
    }
    update_irqs(now);
}

void Cpmu::update_irqs(uint64_t now) {
    rti_irq.set((regs_[kFlg] & regs_[kInt] & kRtif) != 0, now);
    lock_irq.set((regs_[kFlg] & regs_[kInt] & kLockif) != 0, now);
}

void Cpmu::reset() {
    regs_.fill(0);
    regs_[kSynr] = 0x5F;
    regs_[kRefdiv] = 0x0F;
    regs_[kPostdiv] = 0x03;
    regs_[kClks] = kPllsel;
    regs_[kIrctriml] = 0x80;
    regs_[kIrctrimh] = 0x02;
    switch (m->last_reset()) {
        case hcs12::ResetCause::PowerOn: reset_flags_ = kPorf | kLvrf; break;
        case hcs12::ResetCause::LowVoltage: reset_flags_ |= kLvrf; break;
        case hcs12::ResetCause::IllegalAddress: reset_flags_ |= kIlaf; break;
        case hcs12::ResetCause::Cop: case hcs12::ResetCause::ClockMonitor: case hcs12::ResetCause::Pin: break;
    }
    unprotected_ = false;
    cop_written_ = false;
    rti_at_ = kNever;
    // the option byte has the watchdog's settings, inverted: erased is off
    const uint8_t option = flash_.option_byte();
    regs_[kCop] = uint8_t(((option & 0x08) != 0 ? 0 : kWcop) | (~option & 0x07));
    const uint64_t now = m->now();
    restart_cop(now);
    locked_ = false;
    relock(now);
    update_irqs(now);
}

uint8_t Cpmu::read(uint16_t offset) {
    switch (offset) {
        case kFlg: return uint8_t(regs_[kFlg] | reset_flags_ | (locked_ ? kLock : 0));
        case kArmcop: return 0;
        case kProt: return unprotected_ ? 0 : 1;
        default: return offset < regs_.size() ? regs_[offset] : uint8_t{0};
    }
}

void Cpmu::write(uint16_t offset, uint8_t value) {
    const uint64_t now = m->now();
    switch (offset) {
        case kSynr:
        case kRefdiv:
        case kPll:
            // (PLLSEL cannot be cleared here: there is no crystal to run from)
            if (unprotected_) {
                constexpr std::array<uint8_t, 7> kMask{0xFF, 0xCF, 0, 0, 0, 0, 0x30};
                regs_[offset] = value & kMask[offset];
                relock(now);
            }
            break;
        case kPostdiv:
            regs_[kPostdiv] = value & 0x1F;
            apply_clock();
            break;
        case kFlg:
            regs_[kFlg] = uint8_t(regs_[kFlg] & ~value);
            reset_flags_ = uint8_t(reset_flags_ & ~value);
            break;
        case kInt: regs_[kInt] = value & 0x92; break;
        case kClks:
            if (unprotected_) {
                if ((value & kPllsel) == 0 || (value & 0x03) != 0) {
                    model_gap::warn(no_crystal, "cpmu: CLKS=${:02x} selects the crystal, and there is none", value);
                }
                regs_[kClks] = uint8_t((value & 0x4C) | kPllsel);
            }
            break;
        case kRti: {
            regs_[kRti] = value;
            const uint64_t period = rti_period();
            rti_at_ = period == 0 ? kNever : now + period;
            break;
        }
        case kCop: {
            const bool stop_in_debug = ((regs_[kCop] | value) & 0x40) != 0;
            if ((value & kWrtmask) == 0 && !cop_written_) {
                cop_written_ = true;
                // zeros leave what the option byte set
                const uint8_t rate = (value & 7) != 0 ? value & 7 : regs_[kCop] & 7;
                regs_[kCop] = uint8_t(((regs_[kCop] | value) & kWcop) | rate);
                if ((value & (kWcop | 7)) != 0) {
                    restart_cop(now);
                }
            }
            regs_[kCop] = uint8_t((regs_[kCop] & ~0x40) | (stop_in_debug ? 0x40 : 0));
            break;
        }
        case kArmcop: arm_cop(now, value); break;
        case kProt: unprotected_ = value == 0x26; break;
        case kIrctrimh:
        case kIrctriml:
            if (unprotected_) {
                regs_[offset] = value;
            }
            break;
        case kOsc:
            if (unprotected_) {
                regs_[kOsc] = value;
                if ((value & 0x80) != 0) {
                    model_gap::warn(no_crystal, "cpmu: OSCE is set, and there is no crystal: UPOSC stays 0");
                }
            }
            break;
        default:
            if (offset >= kHigh && offset < regs_.size()) {
                if (value != 0) {
                    model_gap::warn(stored, offset, "cpmu: ${:02x} written to register ${:04x}, which is only stored", value, 0x2E0 + offset);
                }
                regs_[offset] = value;
            }
            break;
    }
    update_irqs(now);
}

void Cpmu::save(std::vector<uint8_t>& out) const {
    common::put_value(out, regs_);
    common::put_value(out, reset_flags_);
    for (const bool flag : {locked_, unprotected_, cop_written_, cop_armed_}) {
        common::put_value(out, flag);
    }
    for (const uint64_t t : {lock_at_, rti_at_, cop_start_, cop_deadline_}) {
        common::put_value(out, t);
    }
}

void Cpmu::load(const uint8_t*& in) {
    common::get_value(in, regs_);
    common::get_value(in, reset_flags_);
    for (bool* flag : {&locked_, &unprotected_, &cop_written_, &cop_armed_}) {
        common::get_value(in, *flag);
    }
    for (uint64_t* t : {&lock_at_, &rti_at_, &cop_start_, &cop_deadline_}) {
        common::get_value(in, *t);
    }
}

}  // namespace sim::mc9s12p
