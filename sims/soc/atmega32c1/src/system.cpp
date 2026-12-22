#include "atmega32c1/system.h"

#include <algorithm>

#include <spdlog/spdlog.h>

#include "atmega32c1/registers.h"
#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::atmega32c1 {

namespace {
constexpr uint8_t kWde = 0x08, kWdce = 0x10, kWdie = 0x40, kWdif = 0x80, kWdp = 0x27;
constexpr uint8_t kWdrf = 0x08;                // MCUSR
constexpr uint8_t kIvce = 0x01, kIvsel = 0x02;  // MCUCR
constexpr uint8_t kSe = 0x01, kSm = 0x0E;       // SMCR
constexpr uint64_t kWindow = 5;                 // four cycles, and the write itself
constexpr uint64_t kWatchdogHz = 128'000;

sim::model_gap::Once<1> sleep_mode_gap;
}  // namespace

System::System(Fuses fuses) : Device("system", common::Timing::Timed), fuses_(fuses) {
}

void System::attach(avr::Machine& machine) {
    Device::attach(machine);
    using avr::Access;
    for (const uint16_t a : {reg::MCUSR, reg::MCUCR, reg::SMCR, reg::WDTCSR}) {
        machine.claim(a, *this, Access::Plain, Access::Device);
    }
    for (const uint16_t a : {reg::GPIOR0, reg::GPIOR1, reg::GPIOR2}) {
        machine.claim_storage(a);
    }
    machine.claim_vector(vector::kWatchdog, *this);
    machine.set_reset_pc(fuses_.reset_to_boot ? fuses_.boot_start : 0u);
}

uint64_t System::timeout() const {
    const uint8_t control = reg(reg::WDTCSR);
    const unsigned scale = std::min((control & 7u) | ((control >> 2) & 8u), 9u);  // 2 K cycles up to 1024 K
    return (uint64_t{2048} << scale) * m().cfg.clock_hz / kWatchdogHz;
}

void System::plan() {
    check_ = (reg(reg::WDTCSR) & (kWde | kWdie)) ? m().cpu().wdr_at + timeout() : kNever;
}

void System::sync(uint64_t now) {
    if (now < check_) {
        return;
    }
    plan();
    if (now < check_) {
        return;  // fed since
    }
    uint8_t& control = reg(reg::WDTCSR);
    m().cpu().wdr_at = now;  // it starts over
    if ((control & kWdie) && !(control & kWdif)) {
        control |= kWdif;
        m().set_line(vector::kWatchdog, true);
        plan();
        return;
    }
    if (control & kWde) {
        SPDLOG_WARN("atmega32c1: watchdog reset at {:.6f} s, pc 0x{:04X}", m().seconds(), 2 * m().cpu().pc);
        cause_ = Cause::Watchdog;
        watchdog_resets_++;
        check_ = kNever;
        m().request_reset();
        return;
    }
    plan();
}

void System::acknowledge(unsigned) {
    uint8_t& control = reg(reg::WDTCSR);
    control = uint8_t(control & ~kWdif);
    if (control & kWde) {
        control = uint8_t(control & ~kWdie);  // the next timeout resets
    }
    m().set_line(vector::kWatchdog, false);
    plan();
}

void System::reset() {
    reg(reg::MCUSR) = uint8_t(cause_);
    // after a watchdog reset it goes on running, at its shortest
    reg(reg::WDTCSR) = cause_ == Cause::Watchdog ? kWde : uint8_t{0};
    cause_ = Cause::PowerOn;
    watchdog_window_ = 0;
    vector_window_ = 0;
    m().set_line(vector::kWatchdog, false);
    plan();
}

void System::write_watchdog(uint8_t value) {
    const uint64_t now = m().now();
    uint8_t& control = reg(reg::WDTCSR);
    if ((value & (kWdce | kWde)) == (kWdce | kWde)) {
        watchdog_window_ = now + kWindow;
    }
    uint8_t next = uint8_t((control & (kWde | kWdp | kWdif)) | (value & kWdie));
    if (now < watchdog_window_ && !(value & kWdce)) {
        next = uint8_t((next & ~(kWde | kWdp)) | (value & (kWde | kWdp)));
    } else {
        next |= uint8_t(value & kWde);  // switching it on needs no ceremony
    }
    if (reg(reg::MCUSR) & kWdrf) {
        next |= kWde;
    }
    if (value & kWdif) {
        next = uint8_t(next & ~kWdif);
        m().set_line(vector::kWatchdog, false);
    } else {
        m().set_line(vector::kWatchdog, (next & kWdif) != 0 && (next & kWdie) != 0);
    }
    if (!(control & (kWde | kWdie)) && (next & (kWde | kWdie))) {
        m().cpu().wdr_at = now;
    }
    control = next;
    plan();
}

void System::write_control(uint8_t value) {
    const uint64_t now = m().now();
    uint8_t& control = reg(reg::MCUCR);
    uint8_t next = uint8_t((value & ~(kIvce | kIvsel)) | (control & kIvsel));
    if (value & kIvce) {
        vector_window_ = now + kWindow;
    } else if (now < vector_window_) {
        next = uint8_t((next & ~kIvsel) | (value & kIvsel));
        vector_window_ = 0;
    }
    control = next;
    if (on_pull_ups) {
        on_pull_ups();
    }
    m().set_vector_base((next & kIvsel) ? fuses_.boot_start : 0u);
}

void System::write(uint16_t address, uint8_t value) {
    switch (address) {
        case reg::MCUSR: reg(address) &= value; return;  // a zero clears a cause
        case reg::MCUCR: write_control(value); return;
        case reg::WDTCSR: write_watchdog(value); return;
        case reg::SMCR:
            reg(address) = uint8_t(value & (kSe | kSm));
            if ((value & kSe) && (value & kSm)) {
                sim::model_gap::warn(sleep_mode_gap, "atmega32c1: sleep mode {}, run as idle", (value & kSm) >> 1);
            }
            m().set_sleep_enabled((value & kSe) != 0);
            return;
        default: reg(address) = value; return;
    }
}

void System::save(std::vector<uint8_t>& out) const {
    common::put_value(out, cause_);
    for (const uint64_t v : {check_, watchdog_window_, vector_window_, watchdog_resets_}) {
        common::put_value(out, v);
    }
}

void System::load(const uint8_t*& in) {
    common::get_value(in, cause_);
    common::get_value(in, check_);
    common::get_value(in, watchdog_window_);
    common::get_value(in, vector_window_);
    common::get_value(in, watchdog_resets_);
}

}  // namespace sim::atmega32c1
