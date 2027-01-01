#include "sc560002/mios.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "mios_registers.h"

namespace sim::sc560002 {

using namespace mios;

namespace {

constexpr uint16_t kHighByte = 0xFF00;
constexpr uint16_t kLowByte = 0x00FF;

constexpr int kFlagsInGroup = 16;
constexpr int kMmcsm0Flag = 0;
constexpr int kMmcsm44Flag = 44;

constexpr uint16_t kUnit220Word2Reset = 1;  // in its low half (measured)

// What the registers of a compare with the 24-bit counter are, and its flag.
struct Compare24 {
    uint32_t data;
    uint32_t scr;
    int flag;
};
constexpr std::array<Compare24, 2> kCompares24{{{kMdasm32Data, kMdasm32Scr, 32}, {kMdasm34Data, kMdasm34Scr, 34}}};

// The two units of a pair: the mode is in B's register. A captures in the mode where it is on its own, and B in the
// other.
struct CaptureUnit {
    uint32_t data;
    uint32_t scr;
    int flag;
};
struct CaptureRegisters {
    CaptureUnit a;
    CaptureUnit b;
};
constexpr std::array<CaptureRegisters, Mios::kCapturePairs> kCaptures{{
    {.a = {kMdasm4Data, kMdasm4Scr, 4}, .b = {kMdasm16Data, kMdasm16Scr, 16}},
    {.a = {kMdasm8Data, kMdasm8Scr, 8}, .b = {kMdasm18Data, kMdasm18Scr, 18}},
}};

// Unit 24 has no partner. Its bits outside these have no known meaning.
constexpr uint16_t kUnit24Capture = 0x0003;
constexpr uint16_t kUnit24Known = mdasm::kFreezeEnable | mdasm::kEdgeHigh | mdasm::kPolarity | kUnit24Capture;

// The register that a halfword of a group of flags is, at this offset in the group.
constexpr bool is_flag_register(uint32_t offset) {
    const uint32_t in_group = (offset - kMirsm) % kMirsmStride;
    return offset >= kMirsm && offset < kMirsm + 3 * kMirsmStride &&
           (in_group == kMirsmSr || in_group == kMirsmEr || in_group == kMirsmRpr);
}

constexpr uint32_t without_duplicate(uint32_t offset) {
    return offset == kMmcsm44Scrd ? kMmcsm44Scr : offset == kMdasm46Scrd ? kMdasm46Scr : offset;
}

constexpr bool changes(uint16_t before, uint16_t after, uint16_t bits) {
    return ((before ^ after) & bits) != 0;
}

// The registers that do something, or hold what something did.
constexpr std::array<uint32_t, 29> kModelled{
    kMmcsm0Cnt,       kMmcsm0Cnt + 2, kMmcsm0Scr,  kMdasm4Data,  kMdasm4Data + 2,  kMdasm4Scr,       kMdasm8Data,
    kMdasm8Data + 2,  kMdasm8Scr,     kMdasm12Scr, kMdasm16Data, kMdasm16Data + 2, kMdasm16Scr,      kMdasm18Data,
    kMdasm18Data + 2, kMdasm18Scr,    kMdasm20Scr, kMdasm24Scr,  kMdasm32Data,     kMdasm32Data + 2, kMdasm34Data,
    kMdasm34Data + 2, kMmcsm44Cnt,    kMmcsm44Ml,  kMmcsm44Scr,  kMdasm46Ar,       kMdasm46Scr,      kMcr,
    kMcpsmScr,
};
constexpr bool is_modelled(uint32_t offset) {
    return std::ranges::find(kModelled, offset) != kModelled.end();
}

// Both units share these: the first to get there is reported.
model_gap::Once<kRegistersEnd / 2> register_written;
model_gap::Once<kRegistersEnd / 2> unit_without_input;
model_gap::Once<2> counter_clock_pin;
model_gap::Once<2> counter_load_pin;
model_gap::Once<Mios::kCapturePairs> capture_mode;
model_gap::Once<Mios::kCapturePairs> capture_edge_select;
model_gap::Once<Mios::kCapturePairs> capture_bus_select;
model_gap::Once<1> supervisor_space;
model_gap::Once<1> pwm_mode;
model_gap::Once<1> pwm_bus_select;

}  // namespace

Mios::Mios(std::string name, MiosUnit unit)
    : mcore::Device(std::move(name), common::Timing::Timed), registers_(kRegistersEnd), unit_(unit) {
    reset();
}

// ---------------------------------------------------------------------- flags and lines

void Mios::connect_irq(common::IrqSink& sink) {
    for (size_t i = 0; i < lines_.size(); ++i) {
        lines_[i] = common::IrqLine(&sink, kMiosSources[i].of(unit_));
    }
}

common::IrqLine* Mios::irq_line(int source) {
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (kMiosSources[i].of(unit_) == source) {
            return &lines_[i];
        }
    }
    return nullptr;
}

void Mios::set_flag(int flag) {
    flags_[size_t(flag / kFlagsInGroup)].status |= uint16_t(1u << (flag % kFlagsInGroup));
}

void Mios::update_lines() {
    for (size_t i = 0; i < lines_.size(); ++i) {
        const int flag = kMiosSources[i].flag;
        const Flags& group = flags_[size_t(flag / kFlagsInGroup)];
        lines_[i].set(((group.status & group.enable) >> (flag % kFlagsInGroup) & 1) != 0, now_);
    }
}

// ---------------------------------------------------------------------- what the counters run on

uint64_t Mios::clock_ticks() const {
    return machine_ != nullptr ? machine_->ticks_per_core_cycle() : 1;
}

// The shared prescaler divides by PSL, and by 16 for 0: no value stops the clock, as one does in the MPC565 (measured).
uint32_t Mios::clocks_per_count(uint32_t scr) const {
    const uint32_t select = registers_.get16(kMcpsmScr) & mcpsm::kDivide;
    const uint32_t divide = select == 0 ? 16 : select;
    return divide * (0x100u - (registers_.get16(scr) & mmcsm::kPrescale));
}

// (MCR.FRZ does the same in the debug mode, which there is not.)
bool Mios::frozen(bool freeze_enable) const {
    return freeze_enable && (registers_.get16(kMcr) & mcr::kStop) != 0;
}

bool Mios::clock_runs(uint32_t scr) const {
    const uint16_t prescaler = registers_.get16(kMcpsmScr);
    const uint16_t control = registers_.get16(scr);
    return (prescaler & mcpsm::kEnable) != 0 && !frozen((prescaler & mcpsm::kFreezeEnable) != 0) &&
           (control & mmcsm::kClock) == mmcsm::kClockPrescaler && !frozen((control & mmcsm::kFreezeEnable) != 0);
}

// (Of several changes at one time the first counts: it is the one that the counter was something else before.)
void Mios::keep_counter() {
    if (counter_changed_at_ != now_) {
        counter_before_ = counter_;
        counter_changed_at_ = now_;
    }
}

void Mios::gate_counters() {
    const bool runs = clock_runs(kMmcsm0Scr);
    if (runs != counter_.running()) {
        keep_counter();
        counter_.run(now_, runs);
    }
    modulus_.run(now_, clock_runs(kMmcsm44Scr));
}

void Mios::core_clock_changed(uint64_t now) {
    sync(now);
    keep_counter();
    counter_.change_period(now_, counter_.clocks_per_count(), clock_ticks());
    modulus_.change_period(now_, modulus_.clocks_per_count(), clock_ticks());
    plan();
}

void Mios::reset() {
    reset_submodules();
    registers_.put16(kMcr, 0);
    registers_.put16(kUnit220Word2 + 2, kUnit220Word2Reset);
}

// What MCR.RST does as well; it leaves the rest of MCR.
void Mios::reset_submodules() {
    const uint16_t module_control = registers_.get16(kMcr);
    const uint16_t prescale0 = registers_.get16(kMmcsm0Scr) & mmcsm::kPrescale;
    const uint16_t prescale44 = registers_.get16(kMmcsm44Scr) & mmcsm::kPrescale;
    registers_.fill(0);
    registers_.put16(kMcr, module_control);
    registers_.put16(kMmcsm0Scr, prescale0);
    registers_.put16(kMmcsm44Scr, prescale44);

    keep_counter();
    counter_.run(now_, false);
    counter_.set_period(clocks_per_count(kMmcsm0Scr), clock_ticks());
    modulus_.run(now_, false);
    modulus_.set_period(clocks_per_count(kMmcsm44Scr), clock_ticks());

    flags_ = {};
    pwm_.reset();
    for (CapturePair& pair : pairs_) {
        pair.edge_latched = false;
    }
    plan();
    update_lines();
}

// ---------------------------------------------------------------------- events

uint64_t Mios::next_match24(size_t unit, uint64_t after) const {
    const Compare24& compare = kCompares24[unit];
    if (frozen((registers_.get16(compare.scr) & mdasm::kFreezeEnable) != 0)) {
        return kNever;
    }
    return counter_.next_time_of(after, registers_.get32(compare.data));
}

void Mios::plan() {
    counter_overflow_ = counter_.next_overflow(now_);
    modulus_overflow_ = modulus_.next_overflow(now_);
    for (size_t i = 0; i < match24_.size(); ++i) {
        match24_[i] = next_match24(i, now_);
    }
    const bool pwm_compares = pwm_.armed() && !frozen((pwm_.control() & mdasm::kFreezeEnable) != 0);
    pwm_match_ = pwm_compares ? modulus_.next_time_of(now_, registers_.get16(kMdasm46Ar)) : kNever;
    plan_next_event();
}

void Mios::plan_next_event() {
    next_event_ = std::min({counter_overflow_, modulus_overflow_, match24_[0], match24_[1], pwm_match_,
                            pairs_[0].train.next_edge(), pairs_[1].train.next_edge()});
}

void Mios::sync(uint64_t now) {
    now_ = std::max(now_, now);
    if (next_event_ > now_) [[likely]] {
        return;
    }
    while (next_event_ <= now_) {
        take_events_at(next_event_);
        plan_next_event();
    }
    update_lines();
}

void Mios::take_events_at(uint64_t t) {
    if (counter_overflow_ == t) {
        set_flag(kMmcsm0Flag);
        counter_overflow_ = counter_.next_overflow(t);
    }
    if (modulus_overflow_ == t) {
        set_flag(kMmcsm44Flag);
        modulus_overflow_ = modulus_.next_overflow(t);
    }
    for (size_t i = 0; i < match24_.size(); ++i) {
        if (match24_[i] == t) {
            set_flag(kCompares24[i].flag);
            match24_[i] = next_match24(i, t);
        }
    }
    if (pwm_match_ == t) {
        if (const std::optional<int> flag = pwm_.match()) {
            set_flag(*flag);
        }
        pwm_match_ = kNever;
    }
    for (size_t i = 0; i < pairs_.size(); ++i) {
        if (pairs_[i].train.next_edge() == t) {
            capture(i, t);
            pairs_[i].train.take_edge();
        }
    }
}

// (The polarity says which edges these are, rising or falling: the train has those that are captured.)
void Mios::capture(size_t pair, uint64_t t) {
    const CaptureUnit& unit = kCaptures[pair].b;
    const uint16_t scr = registers_.get16(unit.scr);
    if (frozen((scr & mdasm::kFreezeEnable) != 0)) {
        return;
    }
    if ((scr & mdasm::kBus) != 0) {
        model_gap::warn(capture_bus_select, pair, "{}: +0x{:03x} BSL {}: known, but the counter at +0 is captured",
                        name(), unit.scr, (scr & mdasm::kBus) >> mdasm::kBusShift);
    }
    switch (scr & mdasm::kPairMode) {
        case mdasm::kPairOff: return;
        case mdasm::kPairSingle: capture_alone(pair, t); return;
        case mdasm::kPairBoth: break;
        default:
            model_gap::warn(capture_mode, pair, "{}: +0x{:03x} mode {} of the pair is not known, nothing is captured",
                            name(), unit.scr, scr & mdasm::kPairMode);
            return;
    }
    if ((scr & mdasm::kEdgeHigh) != 0) {
        model_gap::warn(capture_edge_select, pair,
                        "{}: +0x{:03x} bit 12 of the edge select is not known, every edge is captured", name(),
                        unit.scr);
    }
    registers_.put32(unit.data, count(t));
    set_flag(unit.flag);
}

// Unit A, in its own mode.
void Mios::capture_alone(size_t pair, uint64_t t) {
    const CaptureUnit& unit = kCaptures[pair].a;
    const uint16_t scr = registers_.get16(unit.scr);
    const uint16_t mode = scr & mdasm::kMode;
    if (mode == mdasm::kModeDisabled || frozen((scr & mdasm::kFreezeEnable) != 0)) {
        return;
    }
    if (mode != mdasm::kModePeriod && mode != mdasm::kModeCapture) {
        model_gap::warn(capture_mode, pair, "{}: +0x{:03x} mode {} is not modelled, nothing is captured", name(),
                        unit.scr, mode);
        return;
    }
    registers_.put32(unit.data, count(t));
    // (a period has two edges)
    bool& edge_latched = pairs_[pair].edge_latched;
    if (mode == mdasm::kModeCapture || edge_latched) {
        set_flag(unit.flag);
    }
    edge_latched = true;
}

void Mios::set_edge_period(int pair, uint64_t period, uint64_t at) {
    sync(at);
    if (pairs_[size_t(pair)].train.set_period(period, at)) {
        plan_next_event();
        sync(now_);
    }
}

// ---------------------------------------------------------------------- registers

// Every register is made of halfwords, and no read changes anything. A word access is the two halfword accesses, the
// high half first (measured), and a misaligned halfword the two bytes.
uint32_t Mios::read(uint32_t offset, unsigned size) {
    if (size == 4) {
        return read(offset, 2) << 16 | read(offset + 2, 2);
    }
    if (size == 2 && (offset & 1) != 0) {
        return read(offset, 1) << 8 | read(offset + 1, 1);
    }
    if (offset >= kRegistersEnd) {
        mcore::bus_note::beyond_registers();
        return 0;
    }
    const uint16_t value = halfword(offset & ~1u);
    if (size == 2) {
        return value;
    }
    return (offset & 1) != 0 ? value & kLowByte : value >> 8;
}

void Mios::write(uint32_t offset, unsigned size, uint32_t value) {
    if (size == 4) {
        // At the 16-bit counter the latch ends up with the count, as if it were written first (measured).
        const bool low_first = offset == kMmcsm44Cnt;
        write(offset + (low_first ? 2 : 0), 2, low_first ? value & 0xFFFF : value >> 16);
        write(offset + (low_first ? 0 : 2), 2, low_first ? value >> 16 : value & 0xFFFF);
        return;
    }
    if (size == 2 && (offset & 1) != 0) {
        write(offset, 1, value >> 8 & kLowByte);
        write(offset + 1, 1, value & kLowByte);
        return;
    }
    if (offset >= kRegistersEnd) {
        mcore::bus_note::beyond_registers();
        return;
    }
    if (size == 2) {
        write_halfword(offset, kHighByte | kLowByte, uint16_t(value));
    } else if ((offset & 1) != 0) {
        write_halfword(offset - 1, kLowByte, uint16_t(value & kLowByte));
    } else {
        write_halfword(offset, kHighByte, uint16_t(value << 8));
    }
}

uint16_t Mios::halfword(uint32_t offset) const {
    offset = without_duplicate(offset);
    if (is_flag_register(offset)) {
        const Flags& group = flags_[(offset - kMirsm) / kMirsmStride];
        switch ((offset - kMirsm) % kMirsmStride) {
            case kMirsmSr: return group.status;
            case kMirsmEr: return group.enable;
            default: return group.status & group.enable;
        }
    }
    switch (offset) {
        case kMmcsm0Cnt: return uint16_t(counter_.at(now_) >> 16);
        case kMmcsm0Cnt + 2: return uint16_t(counter_.at(now_));
        case kMmcsm44Cnt: return uint16_t(modulus_.at(now_));
        case kMmcsm44Ml: return uint16_t(modulus_.latch());
        case kMdasm46Scr: return pwm_.control();
        default: return registers_.get16(offset);
    }
}

// `lanes` are the bytes that are written, and `value` has nothing in the others.
void Mios::write_halfword(uint32_t offset, uint16_t lanes, uint16_t value) {
    offset = without_duplicate(offset);
    if (is_flag_register(offset)) {
        write_flags(offset, lanes, value);
        return;
    }
    const uint16_t before = halfword(offset);
    const uint16_t written = uint16_t((before & ~lanes) | value);
    switch (offset) {
        // A write of a count is the latch's as well, and 24 bits are kept (measured).
        case kMmcsm0Cnt:
            keep_counter();
            counter_.write_count(now_, (uint32_t{written} << 16 | uint16_t(counter_.at(now_))) & counter_.top());
            break;
        case kMmcsm0Cnt + 2:
            keep_counter();
            counter_.write_count(now_, (counter_.at(now_) & ~0xFFFFu) | written);
            break;
        case kMmcsm44Cnt: modulus_.write_count(now_, written); break;
        case kMmcsm44Ml: modulus_.write_latch(now_, written); break;

        case kMmcsm0Scr:
            registers_.put16(offset, written);
            if ((lanes & mmcsm::kPrescale) != 0) {
                keep_counter();
                restart_count(counter_, offset);
            }
            report_counter_scr(offset);
            break;
        case kMmcsm44Scr:
            registers_.put16(offset, written);
            if ((lanes & mmcsm::kPrescale) != 0) {
                restart_count(modulus_, offset);
            }
            report_counter_scr(offset);
            break;
        case kMcpsmScr:
            registers_.put16(offset, written);
            write_prescaler(lanes);
            break;

        case kMdasm46Ar:
            registers_.put16(offset, written);
            pwm_.arm();
            break;
        case kMdasm46Scr:
            pwm_.write_control(written);
            report_pwm_control();
            break;

        // The compares keep 24 bits, and what forces an output reads 0 (measured).
        case kMdasm32Data:
        case kMdasm34Data: registers_.put16(offset, written & kLowByte); break;
        case kMdasm32Scr:
        case kMdasm34Scr: registers_.put16(offset, uint16_t(written & ~(mdasm::kForceA | mdasm::kForceB))); break;

        case kMdasm4Scr:
        case kMdasm16Scr:
        case kMdasm8Scr:
        case kMdasm18Scr: {
            registers_.put16(offset, written);
            const bool of_pair = offset == kMdasm16Scr || offset == kMdasm18Scr;
            if (changes(before, written, of_pair ? mdasm::kPairMode : mdasm::kMode)) {
                pairs_[offset == kMdasm4Scr || offset == kMdasm16Scr ? 0 : 1].edge_latched = false;
            }
            break;
        }
        case kMdasm12Scr:
        case kMdasm20Scr:
        case kMdasm24Scr:
            registers_.put16(offset, written);
            report_unit_without_input(offset);
            break;

        case kMcr:
            registers_.put16(offset, uint16_t(written & ~mcr::kReset));
            if ((written & mcr::kReset) != 0) {
                reset_submodules();
            }
            if ((written & mcr::kSupervisor) != 0) {
                model_gap::warn(supervisor_space, "{}: MCR.SUPV is known, but users are not refused", name());
            }
            break;

        default: registers_.put16(offset, written); break;
    }
    if (!is_modelled(offset) && registers_.get16(offset) != before) {
        model_gap::warn(register_written, offset / 2, "{}: register +0x{:03x} written (0x{:04x}), only stored", name(),
                        offset, registers_.get16(offset));
    }
    gate_counters();
    plan();
}

// A 1 clears its flag. What is pending is read only.
void Mios::write_flags(uint32_t offset, uint16_t lanes, uint16_t value) {
    Flags& group = flags_[(offset - kMirsm) / kMirsmStride];
    switch ((offset - kMirsm) % kMirsmStride) {
        case kMirsmSr: group.status &= uint16_t(~value); break;
        case kMirsmEr: group.enable = uint16_t((group.enable & ~lanes) | value); break;
        default: break;
    }
    update_lines();
}

// A new prescale starts a new count.
void Mios::restart_count(ModulusCounter& counter, uint32_t scr) {
    counter.restart_count(now_);
    counter.set_period(clocks_per_count(scr), clock_ticks());
}

// Another divide does not: the counters go on from where they are.
void Mios::write_prescaler(uint16_t lanes) {
    if ((lanes & mcpsm::kDivide) == 0) {
        return;
    }
    if (const uint32_t clocks = clocks_per_count(kMmcsm0Scr); clocks != counter_.clocks_per_count()) {
        keep_counter();
        counter_.change_period(now_, clocks, clock_ticks());
    }
    if (const uint32_t clocks = clocks_per_count(kMmcsm44Scr); clocks != modulus_.clocks_per_count()) {
        modulus_.change_period(now_, clocks, clock_ticks());
    }
}

// ---------------------------------------------------------------------- what has no model

void Mios::report_counter_scr(uint32_t scr) const {
    const size_t counter = scr == kMmcsm0Scr ? 0 : 1;
    const uint16_t control = registers_.get16(scr);
    const uint16_t clock = control & mmcsm::kClock;
    if (clock != mmcsm::kClockNone && clock != mmcsm::kClockPrescaler) {
        model_gap::warn(counter_clock_pin, counter,
                        "{}: +0x{:03x} CLS {}: the clock pin is known, but nothing drives it and the counter stands",
                        name(), scr, clock >> mmcsm::kClockShift);
    }
    if ((control & mmcsm::kLoadEdges) != 0) {
        model_gap::warn(counter_load_pin, counter,
                        "{}: +0x{:03x} EDGN, EDGP: the load pin is known, but nothing drives it", name(), scr);
    }
}

void Mios::report_pwm_control() const {
    const uint16_t control = pwm_.control();
    if ((control & mdasm::kMode) != 0 && !pwm_.compares()) {
        model_gap::warn(pwm_mode, "{}: MDASM46 mode {} is not modelled, nothing is compared", name(),
                        control & mdasm::kMode);
    }
    if ((control & mdasm::kBus) != 0) {
        model_gap::warn(pwm_bus_select, "{}: MDASM46 BSL {}: known, but MMCSM44 is compared with", name(),
                        (control & mdasm::kBus) >> mdasm::kBusShift);
    }
}

// Nothing is connected to these units: only one that is to capture is worth a word.
void Mios::report_unit_without_input(uint32_t scr) const {
    const uint16_t control = registers_.get16(scr);
    const bool captures = (control & (scr == kMdasm24Scr ? kUnit24Capture : mdasm::kPairMode)) != 0;
    const bool unknown_bits = scr == kMdasm24Scr && (control & ~kUnit24Known) != 0;
    if (captures || unknown_bits) {
        model_gap::warn(unit_without_input, scr / 2, "{}: +0x{:03x} written 0x{:04x}: the unit has no input{}", name(),
                        scr, control, unknown_bits ? ", and not all of these bits are known" : "");
    }
}

// ---------------------------------------------------------------------- snapshots

void Mios::save(std::vector<uint8_t>& out) const {
    registers_.save(out);
    for (const Flags& group : flags_) {
        common::put_value(out, group.status);
        common::put_value(out, group.enable);
    }
    counter_.save(out);
    counter_before_.save(out);
    common::put_value(out, counter_changed_at_);
    modulus_.save(out);
    pwm_.save(out);
    for (const CapturePair& pair : pairs_) {
        pair.train.save(out);
        common::put_value(out, pair.edge_latched);
    }
    common::put_value(out, now_);
}

void Mios::load(const uint8_t*& in) {
    registers_.load(in);
    for (Flags& group : flags_) {
        common::get_value(in, group.status);
        common::get_value(in, group.enable);
    }
    counter_.load(in);
    counter_before_.load(in);
    common::get_value(in, counter_changed_at_);
    modulus_.load(in);
    pwm_.load(in);
    for (CapturePair& pair : pairs_) {
        pair.train.load(in);
        common::get_value(in, pair.edge_latched);
    }
    common::get_value(in, now_);
    plan();
}

}  // namespace sim::sc560002
