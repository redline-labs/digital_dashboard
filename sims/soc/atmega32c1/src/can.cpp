#include "atmega32c1/can.h"

#include <algorithm>

#include <spdlog/spdlog.h>

#include "atmega32c1/registers.h"
#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::atmega32c1 {

namespace {

using common::CanFrame;

// CANGCON
constexpr uint8_t kSwres = 0x01, kEnable = 0x02, kTest = 0x04, kListen = 0x08, kTimeTriggered = 0x30, kAbort = 0x80;
// CANGSTA
constexpr uint8_t kEnabledFlag = 0x04, kRxBusy = 0x08, kTxBusy = 0x10;
// CANGIT; CANGIE has the enables of some of them at other bits
constexpr uint8_t kGeneralErrors = 0x0F, kBufferDone = 0x10, kTimerOverrun = 0x20, kBusOff = 0x40, kAny = 0x80;
constexpr uint8_t kEnTimer = 0x01, kEnGeneral = 0x02, kEnBuffer = 0x04, kEnError = 0x08, kEnTx = 0x10, kEnRx = 0x20,
                  kEnBusOff = 0x40, kEnAll = 0x80;
// CANSTMOB
constexpr uint8_t kMobErrors = 0x1F, kRxOk = 0x20, kTxOk = 0x40, kDlcDiffers = 0x80;
// CANCDMOB
constexpr uint8_t kDlc = 0x0F, kExtended = 0x10, kReply = 0x20;
constexpr unsigned kDisabled = 0, kTransmit = 1, kBuffer = 3;
// CANIDT4 / CANIDM4
constexpr uint8_t kRemote = 0x04, kExtendedMask = 0x01;
// CANPAGE
constexpr uint8_t kIndex = 0x07, kHold = 0x08;

constexpr size_t kMaxIncoming = 1024;

sim::model_gap::Once<8> mode_gap;

unsigned mode_of(uint8_t control) {
    return control >> 6;
}

// SOF to the end of EOF without stuff bits; three more until the next frame may start
uint64_t frame_bits(const CanFrame& frame) {
    return (frame.isExtended ? 64u : 44u) + 8u * common::classic_payload_bytes(frame);
}
constexpr uint64_t kIntermission = 3;

// What arbitration compares, lowest first: the identifier, a data frame before a remote one, and a standard frame
// before an extended one with the same first 11 bits.
uint64_t priority(const CanFrame& f) {
    if (f.isExtended) {
        return (uint64_t(f.id >> 18) << 21) | (uint64_t{3} << 19) | (uint64_t(f.id & 0x3FFFF) << 1) | (f.isRTR ? 1u : 0u);
    }
    return (uint64_t(f.id) << 21) | (uint64_t(f.isRTR ? 1 : 0) << 20);
}

// The identifier's bits where the tag and mask registers have them (CANIDT1 first), left-justified in 32.
uint32_t id_bits(const CanFrame& f) {
    return f.isExtended ? f.id << 3 : f.id << 21;
}

}  // namespace

Can::Can() : Device("can", common::Timing::Timed) {
}

void Can::attach_bus(common::CanBus& bus) {
    bus_ = &bus;
    bus.attach(*this);
}

void Can::attach(avr::Machine& machine) {
    Device::attach(machine);
    using avr::Access;
    for (uint16_t a = reg::CANGCON; a <= reg::CANMSG; a++) {
        const bool computed = a == reg::CANTIML || a == reg::CANTIMH || a == reg::CANMSG;
        machine.claim(a, *this, computed ? Access::Device : Access::Plain, Access::Device);
    }
    machine.claim_vector(vector::kCan, *this);
    machine.claim_vector(vector::kCanTimerOverrun, *this);
}

// ---------------------------------------------------------------------------------------------- the MObs

common::CanFrame Can::frame_of(const Mob& mob) {
    CanFrame f;
    const uint32_t bits = (uint32_t(mob.tag[3]) << 24) | (uint32_t(mob.tag[2]) << 16) | (uint32_t(mob.tag[1]) << 8) |
                          uint32_t(mob.tag[0]);
    f.isExtended = (mob.control & kExtended) != 0;
    f.id = f.isExtended ? bits >> 3 : bits >> 21;
    f.isRTR = (mob.tag[0] & kRemote) != 0;
    f.len = std::min<uint8_t>(mob.control & kDlc, 8);
    std::copy_n(mob.data.begin(), 8, f.data.begin());
    return f;
}

void Can::set_tag(Mob& mob, const CanFrame& f) {
    const uint32_t bits = id_bits(f);
    mob.tag[3] = uint8_t(bits >> 24);
    mob.tag[2] = uint8_t(bits >> 16);
    mob.tag[1] = uint8_t(bits >> 8);
    mob.tag[0] = uint8_t((bits & 0xF8) | (f.isRTR ? kRemote : 0));
}

bool Can::accepts(const Mob& mob, const CanFrame& f) {
    const bool extended = (mob.control & kExtended) != 0;
    if ((mob.mask[0] & kExtendedMask) && extended != f.isExtended) {
        return false;
    }
    if ((mob.mask[0] & kRemote) && ((mob.tag[0] & kRemote) != 0) != f.isRTR) {
        return false;
    }
    const auto word = [](const std::array<uint8_t, 4>& r) {
        return (uint32_t(r[3]) << 24) | (uint32_t(r[2]) << 16) | (uint32_t(r[1]) << 8) | uint32_t(r[0]);
    };
    const uint32_t compared = f.isExtended ? 0xFFFFFFF8u : 0xFFE00000u;
    return ((word(mob.tag) ^ id_bits(f)) & word(mob.mask) & compared) == 0;
}

Can::Mob* Can::selected() {
    // the numbers past the last MOb are reserved: their registers are taken to read 0 and ignore writes
    const size_t page = reg(reg::CANPAGE) >> 4;
    return page < kMobs ? &mobs_[page] : nullptr;
}

void Can::refresh() {
    const uint8_t enables = reg(reg::CANGIE);
    const uint8_t mob_flags = uint8_t(((enables & kEnError) ? kMobErrors : 0) | ((enables & kEnTx) ? kTxOk : 0) |
                                      ((enables & kEnRx) ? kRxOk : 0));
    uint8_t on = 0;
    uint8_t asking = 0;
    for (size_t k = 0; k < kMobs; k++) {
        on |= uint8_t((mobs_[k].enabled ? 1u : 0u) << k);
        asking |= uint8_t(((mobs_[k].status & mob_flags) ? 1u : 0u) << k);
    }
    asking &= reg(reg::CANIE2);
    reg(reg::CANEN2) = on;
    reg(reg::CANSIT2) = asking;
    const unsigned first = asking ? unsigned(std::countr_zero(asking)) : 0xFu;
    reg(reg::CANHPMOB) = uint8_t((first << 4) | (reg(reg::CANHPMOB) & 0x0F));

    uint8_t& flags = reg(reg::CANGIT);
    const bool general = ((flags & kGeneralErrors) && (enables & kEnGeneral)) ||
                         ((flags & kBufferDone) && (enables & kEnBuffer)) || ((flags & kBusOff) && (enables & kEnBusOff));
    const bool any = asking != 0 || general;
    flags = uint8_t(any ? flags | kAny : flags & ~kAny);
    m().set_line(vector::kCan, any && (enables & kEnAll));
    m().set_line(vector::kCanTimerOverrun, (flags & kTimerOverrun) && (enables & kEnTimer));

    static constexpr Mob kNoMob{};
    const Mob* const page = selected();
    const Mob& mob = page != nullptr ? *page : kNoMob;
    reg(reg::CANSTMOB) = mob.status;
    reg(reg::CANCDMOB) = mob.control;
    for (uint16_t k = 0; k < 4; k++) {
        reg(uint16_t(reg::CANIDT4 + k)) = mob.tag[k];
        reg(uint16_t(reg::CANIDM4 + k)) = mob.mask[k];
    }
    set_reg16(reg::CANSTML, mob.stamp);
}

// ---------------------------------------------------------------------------------------------- the wire

bool Can::enabled() const {
    return (reg(reg::CANGSTA) & kEnabledFlag) != 0;
}

uint64_t Can::bit_cycles() const {
    const uint32_t prescaler = ((reg(reg::CANBT1) >> 1) & 0x3Fu) + 1;
    const uint32_t propagation = ((reg(reg::CANBT2) >> 1) & 7u) + 1;
    const uint32_t phase1 = ((reg(reg::CANBT3) >> 1) & 7u) + 1;
    const uint32_t phase2 = ((reg(reg::CANBT3) >> 4) & 7u) + 1;
    return uint64_t{prescaler} * (1 + propagation + phase1 + phase2);
}

uint32_t Can::bit_rate() const {
    return attached() && enabled() ? uint32_t(m().cfg.clock_hz / bit_cycles()) : 0;
}

bool Can::receive(const CanFrame& frame, const common::CanNode&, uint64_t now) {
    if (!enabled() || frame.isFD || incoming_.size() >= kMaxIncoming) {
        missed_++;
        return false;
    }
    sync(now);
    incoming_.push_back(frame);
    arbitrate(now);
    m().reschedule(next_event());
    return true;
}

void Can::arbitrate(uint64_t now) {
    if (wire_ != Wire::Idle || !enabled()) {
        return;
    }
    size_t ours = kMobs;
    if (!(reg(reg::CANGCON) & kListen)) {
        for (size_t k = kMobs; k-- > 0;) {
            if (mobs_[k].enabled && mode_of(mobs_[k].control) == kTransmit) {
                ours = k;  // the lowest number goes first, whatever its identifier
            }
        }
    }
    if (ours == kMobs && incoming_.empty()) {
        wire_event_ = kNever;
        return;
    }
    if (now < free_at_) {
        wire_event_ = free_at_;
        return;
    }
    if (ours != kMobs) {
        on_wire_ = frame_of(mobs_[ours]);
    }
    if (ours != kMobs && (incoming_.empty() || priority(on_wire_) < priority(incoming_.front()))) {
        wire_ = Wire::Sending;
        sender_ = ours;
        reg(reg::CANGSTA) |= kTxBusy;
    } else {
        on_wire_ = incoming_.front();
        incoming_.pop_front();
        wire_ = Wire::Receiving;
        reg(reg::CANGSTA) |= kRxBusy;
    }
    wire_event_ = now + frame_bits(on_wire_) * bit_cycles();
}

void Can::finish(uint64_t now) {
    const Wire was = wire_;
    wire_ = Wire::Idle;
    wire_event_ = kNever;
    free_at_ = now + kIntermission * bit_cycles();
    uint8_t& state = reg(reg::CANGSTA);
    state = uint8_t(state & ~(kTxBusy | kRxBusy));
    if (was == Wire::Sending) {
        Mob& mob = mobs_[sender_];
        mob.status |= kTxOk;
        mob.enabled = false;
        mob.stamp = timer(now);
        sent_++;
        if (bus_ != nullptr) {
            bus_->send(*this, on_wire_, now);
        }
    } else {
        deliver(on_wire_);
    }
    if (!(reg(reg::CANGCON) & kEnable)) {
        disable();  // it was asked for while the frame was on the wire
    }
}

void Can::deliver(const CanFrame& f) {
    for (Mob& mob : mobs_) {
        const unsigned mode = mode_of(mob.control);
        if (!mob.enabled || mode == kTransmit || !accepts(mob, f)) {
            continue;
        }
        received_++;
        set_tag(mob, f);
        const uint8_t length = std::min<uint8_t>(f.len, 8);
        if ((mob.control & kDlc) != length) {
            mob.status |= kDlcDiffers;
        }
        mob.control = uint8_t((mob.control & 0xC0) | (f.isExtended ? kExtended : 0) | length);
        if (!f.isRTR) {
            std::copy_n(f.data.begin(), length, mob.data.begin());
        }
        mob.stamp = timer(m().now());
        mob.status |= kRxOk;
        mob.enabled = false;
        if (mode == kBuffer && std::ranges::none_of(mobs_, [](const Mob& other) {
                return other.enabled && mode_of(other.control) == kBuffer;
            })) {
            reg(reg::CANGIT) |= kBufferDone;
        }
        return;
    }
    missed_++;
}

// ---------------------------------------------------------------------------------------------- time

uint64_t Can::timer_step() const {
    return 8ull * (reg(reg::CANTCON) + 1u);
}

uint16_t Can::timer(uint64_t now) const {
    return enabled() ? uint16_t((now - timer_base_) / timer_step()) : uint16_t{0};
}

uint64_t Can::next_event() const {
    return std::min({wire_event_, online_at_, timer_wraps_});
}

void Can::sync(uint64_t now) {
    if (now < next_event()) {
        return;
    }
    if (now >= online_at_) {
        online_at_ = kNever;
        reg(reg::CANGSTA) |= kEnabledFlag;
        timer_base_ = now;
        timer_wraps_ = now + 0x10000 * timer_step();
        free_at_ = now;
        SPDLOG_INFO("atmega32c1: CAN on the bus at {} bit/s", bit_rate());
    }
    while (now >= timer_wraps_) {
        timer_wraps_ += 0x10000 * timer_step();
        reg(reg::CANGIT) |= kTimerOverrun;
    }
    if (wire_ != Wire::Idle && now >= wire_event_) {
        finish(wire_event_);
    }
    arbitrate(now);
    refresh();
}

void Can::enable(uint64_t now) {
    if (!enabled() && online_at_ == kNever) {
        online_at_ = now + 11 * bit_cycles();  // it joins after eleven recessive bits
    }
}

void Can::disable() {
    online_at_ = kNever;
    if (wire_ != Wire::Idle) {
        return;  // after the frame
    }
    uint8_t& state = reg(reg::CANGSTA);
    state = uint8_t(state & ~kEnabledFlag);
    wire_event_ = kNever;
    timer_wraps_ = kNever;
    missed_ += incoming_.size();
    incoming_.clear();
}

void Can::reset() {
    wire_ = Wire::Idle;
    disable();
    free_at_ = 0;
    timer_high_ = 0;
    for (Mob& mob : mobs_) {
        // the MObs are RAM and keep the rest
        mob.status = 0;
        mob.control = 0;
        mob.enabled = false;
    }
    for (uint16_t a = reg::CANGCON; a <= reg::CANMSG; a++) {
        reg(a) = 0;
    }
    refresh();
}

// ---------------------------------------------------------------------------------------------- the registers

uint8_t Can::peek(uint16_t address) {
    if (address == reg::CANMSG) {
        const Mob* const mob = selected();
        return mob != nullptr ? mob->data[reg(reg::CANPAGE) & kIndex] : uint8_t{0};
    }
    if (address == reg::CANTIML) {
        return uint8_t(timer(m().now()));
    }
    if (address == reg::CANTIMH) {
        return uint8_t(timer(m().now()) >> 8);
    }
    return reg(address);
}

uint8_t Can::read(uint16_t address) {
    if (address == reg::CANTIMH) {
        return timer_high_;
    }
    const uint8_t value = peek(address);
    if (address == reg::CANTIML) {
        timer_high_ = uint8_t(timer(m().now()) >> 8);
    } else if (address == reg::CANMSG) {
        uint8_t& page_register = reg(reg::CANPAGE);
        if (!(page_register & kHold)) {
            page_register = uint8_t((page_register & ~kIndex) | ((page_register + 1) & kIndex));
        }
    }
    return value;
}

void Can::write_general(uint8_t value, uint64_t now) {
    if (value & kSwres) {
        reset();
        reg(reg::CANGCON) = kSwres;  // until the program clears it
        return;
    }
    if (value & kAbort) {
        for (size_t k = 0; k < kMobs; k++) {
            if (mode_of(mobs_[k].control) == kTransmit && !(wire_ == Wire::Sending && sender_ == k)) {
                mobs_[k].enabled = false;
            }
        }
    }
    if (value & (kTest | kTimeTriggered)) {
        sim::model_gap::warn(mode_gap, 0, "atmega32c1 can: CANGCON 0x{:02X}, test and time-triggered modes", value);
    }
    reg(reg::CANGCON) = value;
    if (value & kEnable) {
        enable(now);
    } else {
        disable();
    }
}

void Can::write_page_register(uint16_t address, uint8_t value) {
    Mob* const page = selected();
    if (page == nullptr) {
        return;
    }
    Mob& mob = *page;
    switch (address) {
        case reg::CANSTMOB: mob.status &= value; return;  // a zero clears its flag, a one leaves it
        case reg::CANCDMOB:
            if ((value & kReply) && mode_of(value) == 2) {
                sim::model_gap::warn(mode_gap, 1, "atmega32c1 can: automatic reply");
            }
            mob.control = value;
            mob.enabled = mode_of(value) != kDisabled;
            return;
        case reg::CANMSG: {
            uint8_t& page_register = reg(reg::CANPAGE);
            mob.data[page_register & kIndex] = value;
            if (!(page_register & kHold)) {
                page_register = uint8_t((page_register & ~kIndex) | ((page_register + 1) & kIndex));
            }
            return;
        }
        default: break;
    }
    if (address >= reg::CANIDT4 && address <= reg::CANIDT1) {
        mob.tag[size_t(address - reg::CANIDT4)] = value;
    } else if (address >= reg::CANIDM4 && address <= reg::CANIDM1) {
        mob.mask[size_t(address - reg::CANIDM4)] = value;
    }
}

void Can::write(uint16_t address, uint8_t value) {
    const uint64_t now = m().now();
    switch (address) {
        case reg::CANGCON: write_general(value, now); break;
        case reg::CANGSTA: case reg::CANEN2: case reg::CANEN1: case reg::CANSIT2: case reg::CANSIT1:
        case reg::CANTIML: case reg::CANTIMH: case reg::CANTTCL: case reg::CANTTCH: case reg::CANTEC: case reg::CANREC:
        case reg::CANSTML: case reg::CANSTMH:
            return;  // read-only
        case reg::CANGIT: {
            uint8_t clear = uint8_t(value & ~kAny);
            const bool rearmed = std::ranges::all_of(
                mobs_, [](const Mob& mob) { return mob.enabled || mode_of(mob.control) != kBuffer; });
            if (!rearmed) {
                clear = uint8_t(clear & ~kBufferDone);  // only once every MOb of the buffer is set up again
            }
            reg(address) = uint8_t(reg(address) & ~clear);
            break;
        }
        case reg::CANHPMOB: reg(address) = uint8_t((reg(address) & 0xF0) | (value & 0x0F)); break;
        case reg::CANPAGE:
            reg(address) = value;
            break;
        case reg::CANGIE: case reg::CANIE2: case reg::CANIE1: case reg::CANBT1: case reg::CANBT2: case reg::CANBT3:
        case reg::CANTCON:
            reg(address) = value;
            break;
        default: write_page_register(address, value); break;
    }
    arbitrate(now);
    refresh();
}

// ---------------------------------------------------------------------------------------------- snapshots

void Can::save(std::vector<uint8_t>& out) const {
    common::put_value(out, mobs_);
    common::put_value(out, wire_);
    common::put_value(out, sender_);
    common::put_value(out, on_wire_);
    for (const uint64_t v : {wire_event_, free_at_, online_at_, timer_base_, timer_wraps_, sent_, received_, missed_}) {
        common::put_value(out, v);
    }
    common::put_value(out, timer_high_);
    common::put_value(out, incoming_.size());
    for (const CanFrame& f : incoming_) {
        common::put_value(out, f);
    }
}

void Can::load(const uint8_t*& in) {
    common::get_value(in, mobs_);
    common::get_value(in, wire_);
    common::get_value(in, sender_);
    common::get_value(in, on_wire_);
    for (uint64_t* v :
         {&wire_event_, &free_at_, &online_at_, &timer_base_, &timer_wraps_, &sent_, &received_, &missed_}) {
        common::get_value(in, *v);
    }
    common::get_value(in, timer_high_);
    size_t waiting = 0;
    common::get_value(in, waiting);
    incoming_.resize(waiting);
    for (CanFrame& f : incoming_) {
        common::get_value(in, f);
    }
}

}  // namespace sim::atmega32c1
