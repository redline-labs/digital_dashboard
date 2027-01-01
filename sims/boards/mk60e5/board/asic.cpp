#include "mk60e5/board/asic.h"

#include <algorithm>
#include <cmath>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mk60e5/board/safety_monitor.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

// The ASIC's bits of the status word.
constexpr uint16_t kStatusAlways = 1u << 5;
constexpr uint16_t kStatusMonitorOff = 1u << 6;
constexpr uint16_t kStatusDriversHeld = 1u << 8;

constexpr uint16_t kWssDirection = 1u << 4;
constexpr double kWssAtRestKmh = 0.05;  // slower than this a wheel gives no edges

// An open load on the output of bit 4 of the output control shows within 1 ms; it has no load here either.
constexpr double kOutputBit4FilterSeconds = 0.0005;
// The pump motor's terminal: 891 to 898 counts at 13.5 V, driven. At rest it reads a share of the battery, whatever
// the relay does.
constexpr double kPumpCountsPerVolt = 66.5;
constexpr double kPumpRestCountsPerVolt = 0.617;
// A regulated valve without current reads 8 to 11 counts.
constexpr uint32_t kNoCurrentCounts = 10;

// The level of an HSV, times 4, is what its node shows then, and that is its current at 505 counts per ampere.
constexpr double kSuctionCountsPerAmp = 505;
constexpr int kFrontSuctionValve = 10;
constexpr int kRearSuctionValve = 11;
double suction_level_amps(uint16_t value) {
    return double((value & 0xFF) << 2) / kSuctionCountsPerAmp;
}

// The valve whose setpoint or read-back is in the register, -1 if it is another.
constexpr int regulated_valve_at(uint32_t address) {
    for (size_t valve = 0; valve < kValveWiring.size(); valve++) {
        if (kValveWiring[valve].setpoint_register != 0 && kValveWiring[valve].setpoint_register == address) {
            return int(valve);
        }
    }
    return -1;
}

// ---------------------------------------------------------------------- what is not modelled

// The registers that a write changes more in than what they read, and those that answer by a model.
bool write_modelled(uint32_t address) {
    switch (address) {
        case asic_reg::kIdentification:
        case asic_reg::kSenseMux:
        case asic_reg::kAdcPeriod:
        case asic_reg::kSuctionLevelFront:
        case asic_reg::kSuctionLevelRear:
        case asic_reg::kCanMode:
        case asic_reg::kCanEnable:
        case asic_reg::kMonitorResetDelay:
        case asic_reg::kMonitorReplies:
        case asic_reg::kRelayFilter:
        case asic_reg::kPumpOpenLoadFilter:
        case asic_reg::kOutputControl: return true;
        default: return regulated_valve_at(address) >= 0;
    }
}

bool read_modelled(uint32_t address) {
    switch (address) {
        case 0:
        case asic_reg::kSenseReference:
        case asic_reg::kRailAdc:
        case asic_reg::kBatteryAdc:
        case asic_reg::kPumpMotorAdc: return true;
        default: return write_modelled(address) || std::ranges::contains(asic_reg::kStorageCells, address);
    }
}

model_gap::Once<Asic::kRegisterCount> g_unmodelled_write;
model_gap::Once<Asic::kRegisterCount> g_unmodelled_read;

void report_unmodelled_write(uint32_t idx, uint16_t value) {
    const uint32_t address = idx << 3;
    if (address >= asic_reg::kChannelConfigFirst && address <= asic_reg::kChannelConfigLast) {
        static model_gap::Once<1> channel_config;
        model_gap::warn(channel_config,
                        "asic: channel configuration registers 0x150..0x1D8 written (0x{:03x} := 0x{:03x} first): "
                        "0x188, 0x190, 0x1B0 and 0x1C8 configure the valve regulators, the others are only stored",
                        address, value);
    } else if (address == asic_reg::kHold) {
        if ((value & ~asic_reg::kHoldRelease) != 0) {
            model_gap::warn(g_unmodelled_write, idx,
                            "asic: register 0x260 (the self-hold) written 0x{:03x}: only bit 5, the release, acts; "
                            "the others change what the register reads",
                            value);
        }
    } else {
        model_gap::warn(g_unmodelled_write, idx,
                        "asic: register 0x{:03x} written 0x{:03x}, function unknown: only stored", address, value);
    }
}

void report_unmodelled_read(uint32_t idx, uint32_t reply) {
    const uint32_t address = idx << 3;
    const bool pad_wear = address == asic_reg::kPadWearA || address == asic_reg::kPadWearB;
    model_gap::warn(g_unmodelled_read, idx, "asic: register 0x{:03x} read, {}: reads 0x{:03x}", address,
                    pad_wear ? "a brake pad wear sensor, not modelled" : "no model", reply);
}

}  // namespace

// ---------------------------------------------------------------------- fault points, wiring

bool apply_effect(ReadForce& forced, const common::Effect& effect, const common::FaultContext&) {
    if (effect.kind != common::EffectKind::Stuck || effect.select < 0) {
        return false;
    }

    forced.mask = effect.mask == common::kAllBits ? asic_reg::kDataMask : uint16_t(effect.mask);
    forced.value = uint16_t(effect.bits);
    return true;
}

Asic::Asic(const common::FaultSite& site)
    : read_fault_(
          site, "reg",
          "bits of the reply to reads of one register held at a level (select = register address >> 3, plus "
          "(valve channel + 1) << 8 to hold only while the sense mux selects that channel)",
          "stuck", ReadForce{},
          [this](int key, const ReadForce& forced) { set_read_fault(uint32_t(key), forced.mask, forced.value); }),
      status_fault_(site, "status", "bits of the status word (the first reply of every transaction) stuck at a level",
                    "stuck", common::StuckBits{}, [this](int, const common::StuckBits& held) {
                        force_status_bits(uint16_t(held.mask), uint16_t(held.value));
                    }) {
    read_fault_.begin = [this] { clear_read_faults(); };
    read_fault_.report_idle = false;
    load_power_up_registers();
}

void Asic::set_read_fault(uint32_t key, uint16_t mask, uint16_t value) {
    ReadForce& force = read_faults_[key];
    force.value = uint16_t((force.value & force.mask & ~mask) | (value & mask));
    force.mask = uint16_t(force.mask | mask);
}

void Asic::connect_monitor(SafetyMonitor* monitor) {
    monitor_ = monitor;
    if (monitor_ == nullptr) {
        return;
    }

    monitor_->on_error_entered = [this] { can_transceivers_.set(false, clock_.now()); };
    monitor_->replies_configured = [this] { return state_.configuration.monitor_replies; };
    monitor_->reset_delayed = [this] { return state_.configuration.monitor_reset_delay; };
    monitor_->report_over_voltage = [this] {
        // (a report while the supply is still over does not clear the latch)
        if (state_.over_voltage && !state_.over_voltage_now) {
            state_.over_voltage_reported = true;
        }
        return state_.over_voltage;
    };
    monitor_->hold_in_reset(state_.over_voltage_now);
}

// ---------------------------------------------------------------------- the supply

void Asic::on_ignition(bool on) {
    const uint32_t idx = asic_reg::index(asic_reg::kSupplyStatus);
    const auto others = uint16_t(state_.fixed[idx] & ~asic_reg::kIgnitionLow);
    set_fixed_register(idx, on ? others : uint16_t(others | asic_reg::kIgnitionLow));
}

void Asic::on_battery(double volts) {
    state_.battery_volts = volts;
    state_.supply_latched |= supply_bits(volts);
    state_.over_voltage = state_.over_voltage || volts > kOverVoltageVolts;
    set_over_voltage_now(volts > kOverVoltageVolts);
    const long counts = std::clamp(std::lround(volts / kAdcVolts), 0L, long(asic_reg::kDataMask));
    set_fixed_register(asic_reg::index(asic_reg::kBatteryAdc), uint16_t(counts));
}

// Over the threshold the output control is cleared and takes no write, and the safety monitor stays in reset.
void Asic::set_over_voltage_now(bool over) {
    if (over == state_.over_voltage_now) {
        return;
    }

    state_.over_voltage_now = over;
    if (over) {
        valves_->integrate_to_now();
        valves_->advance_pump();
        write_register(asic_reg::index(asic_reg::kOutputControl), 0);
    }
    if (monitor_ != nullptr) {
        monitor_->hold_in_reset(over);
    }
}

uint16_t Asic::supply_bits(double volts) const {
    const uint16_t written = state_.stored[asic_reg::index(asic_reg::kMonitorReplies)];
    const double middle_volts = (written & asic_reg::kRepliesReadsConfigured) != 0 ? 8.25 : 7.4;
    unsigned bits = 0;
    bits |= volts < 9.9 ? asic_reg::kSupplyBelow9V9 : 0u;
    bits |= volts < 7.9 ? asic_reg::kSupplyBelow7V9 : 0u;
    bits |= volts < middle_volts ? asic_reg::kSupplyBelow7V4 : 0u;
    bits |= volts < 6.6 ? asic_reg::kSupplyBelow6V6 : 0u;
    return uint16_t(bits);
}

void Asic::power_reset() {
    valves_->power_lost();
    state_.configuration = {};
    valves_->set_rail_adc_period(kRailAdcConversionSeconds);
    load_power_up_registers();
    state_.supply_latched = asic_reg::kSupplyBitsPowerOn;
    state_.over_voltage = state_.battery_volts > kOverVoltageVolts;
    state_.over_voltage_now = false;
    state_.over_voltage_reported = false;
    set_over_voltage_now(state_.over_voltage);
    state_.output_bit4_since = kNever;
    can_transceivers_.set(false, clock_.now());
    sense_.power_lost();
    begin();
}

void Asic::power_on(uint64_t now) {
    state_.powered_at = now;
    valves_->power_on(now);
}

void Asic::load_power_up_registers() {
    for (size_t idx = 0; idx < kRegisterCount; idx++) {
        const asic_reg::RegisterSpec& spec = asic_reg::kRegisterFile[idx];
        state_.stored[idx] = spec.access == asic_reg::Access::Stored ? spec.power_up : 0;
    }
}

// The registers, the configuration, the outputs, the transceivers and the safety monitor; not the over-voltage latch,
// which is not measured.
void Asic::soft_reset() {
    load_power_up_registers();
    for (const uint32_t address : asic_reg::kSoftResetCleared) {
        state_.stored[asic_reg::index(address)] = 0;
    }
    state_.supply_latched = 0;
    state_.output_bit4_since = kNever;
    state_.configuration = {};

    valves_->advance_pump();
    valves_->set_output_control({});
    valves_->set_rail_adc_period(kRailAdcConversionSeconds);
    valves_->set_regulators_configured(0);
    valves_->set_suction_level(kFrontSuctionValve, 0);
    valves_->set_suction_level(kRearSuctionValve, 0);
    valves_->set_open_load_filter(false);
    valves_->set_relay_unanswered_filter(true);
    can_transceivers_.set(false, clock_.now());
    if (monitor_ != nullptr) {
        monitor_->asic_reset();
    }
    state_.quiet = true;
}

// ---------------------------------------------------------------------- the frames

void Asic::begin() {
    state_.addressed = kNoRegister;
    state_.data_follows = false;
    state_.first_frame = true;
    state_.quiet = false;
}

uint32_t Asic::xfer(uint32_t word, unsigned) {
    valves_->integrate_to_now();

    uint32_t reply = 0;
    if (state_.first_frame) {
        reply = status_now();
        state_.first_frame = false;
    } else if (state_.addressed > 0) {
        const auto idx = uint32_t(state_.addressed);
        reply = apply_read_faults(idx, reply_for(idx, !state_.data_follows));
    }
    if (state_.quiet) {
        reply = 0;
    }

    if (state_.data_follows) {
        take_data(uint16_t(word & asic_reg::kDataMask));
    } else {
        take_address(word);
    }
    return reply;
}

void Asic::take_address(uint32_t word) {
    state_.addressed = int32_t(asic_reg::index(word) % kRegisterCount);
    state_.data_follows = (word & asic_reg::kWriteBit) != 0;
    reads_ += state_.data_follows ? 0 : 1;
}

void Asic::take_data(uint16_t value) {
    const auto idx = uint32_t(state_.addressed);
    const bool output_control = idx == asic_reg::index(asic_reg::kOutputControl);
    if (output_control) {
        valves_->advance_pump();
    }
    if (!write_modelled(idx << 3)) {
        report_unmodelled_write(idx, value);
    }
    if (!output_control || !state_.over_voltage_now) {
        write_register(idx, value);
    }

    writes_++;
    if (on_write) {
        on_write(idx, value);
    }
    state_.addressed = kNoRegister;
    state_.data_follows = false;
}

uint16_t Asic::status_now() {
    uint16_t status = status_;
    if (monitor_ != nullptr) {
        status = uint16_t(monitor_->read_status() | kStatusAlways);
        if (monitor_->state() != SafetyMonitor::State::Run) {
            status |= kStatusMonitorOff;
        } else {
            valves_->integrate_to_now();
            if (valves_->relay_closed() || valves_->test_supply_releases_drivers()) {
                monitor_->release_drivers();
            }
        }
        if (!monitor_->drivers_released()) {
            status |= kStatusDriversHeld;
        }
    }
    return uint16_t((status & ~status_force_.mask) | (status_force_.value & status_force_.mask));
}

// ---------------------------------------------------------------------- writing

void Asic::write_register(uint32_t idx, uint16_t value) {
    const uint32_t address = idx << 3;
    if (address == asic_reg::kIdentification) {
        if ((value & asic_reg::kSoftResetBit) != 0) {
            soft_reset();
        }
        return;
    }

    value = uint16_t(value & asic_reg::kRegisterFile[idx].write_mask);
    if (address == asic_reg::kCanMode) {
        value = uint16_t(value & ~asic_reg::kCanModeCommandBits);
    } else if (address == asic_reg::kMode238 && (value & asic_reg::kMode238LowBits) == 0) {
        value |= asic_reg::kMode238ZeroFlag;
    }

    uint16_t& stored = state_.stored[idx];
    const uint16_t before = stored;
    stored = address == asic_reg::kHold ? asic_reg::hold_reading_after(before, value) : value;

    Configuration& configuration = state_.configuration;
    switch (address) {
        case asic_reg::kSenseMux: sense_.mux_written(sense_inputs(), value != before); return;
        case asic_reg::kSuctionLevelFront:
            configuration.suction_levels |= 1u;
            valves_->set_suction_level(kFrontSuctionValve, suction_level_amps(value));
            return;
        case asic_reg::kSuctionLevelRear:
            configuration.suction_levels |= 2u;
            valves_->set_suction_level(kRearSuctionValve, suction_level_amps(value));
            return;
        case asic_reg::kCanEnable:
            can_transceivers_.set((value & asic_reg::kCanEnableBits) == asic_reg::kCanEnableBits, clock_.now());
            return;
        case asic_reg::kOutputControl: write_output_control(value); return;
        case asic_reg::kAdcPeriod:
            configuration.adc_period = value == asic_reg::kAdcPeriodConfigured;
            valves_->set_rail_adc_period(configuration.adc_period ? kRailAdcConfiguredConversionSeconds
                                                                  : kRailAdcConversionSeconds);
            return;
        case asic_reg::kMonitorResetDelay:
            configuration.monitor_reset_delay = value == asic_reg::kMonitorResetDelayConfigured;
            return;
        case asic_reg::kMonitorReplies:
            configuration.monitor_replies = value == asic_reg::kMonitorRepliesConfigured;
            return;
        case asic_reg::kPumpOpenLoadFilter:
            valves_->set_open_load_filter((value & asic_reg::kPumpOpenLoadFilterSlowBit) != 0);
            return;
        case asic_reg::kRelayFilter:
            valves_->set_relay_unanswered_filter((value & asic_reg::kRelayFilterSlowBit) != 0);
            return;
        default: break;
    }

    if (const int valve = regulated_valve_at(address); valve >= 0) {
        valves_->set_setpoint(valve, uint8_t(value & 0xFF));
    } else {
        configure_regulators(address, value);
    }
}

void Asic::write_output_control(uint16_t value) {
    if ((value & asic_reg::kOutputBit4) == 0) {
        state_.output_bit4_since = kNever;
    } else if (state_.output_bit4_since == kNever) {
        state_.output_bit4_since = clock_.now();
    }
    valves_->output_written(value);
    valves_->set_output_control(OutputControl::decode(value));
}

void Asic::configure_regulators(uint32_t address, uint16_t value) {
    Configuration& configuration = state_.configuration;
    unsigned configured = Valves::kRegulatedValves;
    for (size_t i = 0; i < asic_reg::kRegulatorConfiguration.size(); i++) {
        const asic_reg::ConfigWord& word = asic_reg::kRegulatorConfiguration[i];
        const auto bit = uint8_t(1u << i);
        const bool in_effect = (configuration.regulator_words & bit) != 0;
        if (address == word.address && value == word.value) {
            configuration.regulator_words |= bit;
            configuration.detuned = uint16_t(configuration.detuned & ~word.valves);
        } else if (address == word.address && in_effect) {
            switch (word.overwrite) {
                case asic_reg::ConfigOverwrite::Unconfigures:
                    configuration.regulator_words = uint8_t(configuration.regulator_words & ~bit);
                    break;
                case asic_reg::ConfigOverwrite::Detunes: configuration.detuned |= word.valves; break;
                case asic_reg::ConfigOverwrite::Ignored: break;
            }
        }
        if ((configuration.regulator_words & bit) == 0) {
            configured &= ~unsigned(word.valves);
        }
    }
    configuration.regulators = uint16_t(configured);
    valves_->set_regulators_configured(configuration.regulators);
}

// ---------------------------------------------------------------------- reading

void Asic::set_fixed_register(uint32_t idx, uint16_t value) {
    state_.fixed[idx] = value;
    state_.has_fixed[idx] = true;
}

void Asic::ramp_fixed_register(uint32_t idx, double value, double gain_counts, double offset_counts, uint64_t from_tick,
                               uint64_t to_tick) {
    const auto last = ramps_.find(idx);
    const double from_value = last == ramps_.end() ? value : last->second.to_value;
    const uint64_t end = std::max(to_tick, from_tick);
    ramps_[idx] = {from_value, value, gain_counts, offset_counts, from_tick, end};
    set_fixed_register(idx, ramped_reading(idx, end));
}

uint16_t Asic::ramped_reading(uint32_t idx, uint64_t tick) const {
    const auto found = ramps_.find(idx);
    if (found == ramps_.end()) {
        return fixed_register(idx);
    }

    const Ramp& ramp = found->second;
    double value = ramp.to_value;
    if (tick < ramp.to_tick) {
        const double done =
            tick <= ramp.from_tick ? 0.0 : double(tick - ramp.from_tick) / double(ramp.to_tick - ramp.from_tick);
        value = ramp.from_value + (ramp.to_value - ramp.from_value) * done;
    }
    const double counts = ramp.gain_counts * value + ramp.offset_counts;
    return uint16_t(std::clamp(std::lround(counts), 0L, long(asic_reg::kDataMask)));
}

// What the register reads by its entry in the register file, or by the level it has from outside.
uint32_t Asic::level_of(uint32_t idx) const {
    if (ramps_.contains(idx)) {
        return ramped_reading(idx, clock_.now());
    }
    if (state_.has_fixed[idx]) {
        return state_.fixed[idx];
    }

    switch (const asic_reg::RegisterSpec& spec = asic_reg::kRegisterFile[idx]; spec.access) {
        case asic_reg::Access::ReadConstant: return spec.power_up;
        case asic_reg::Access::WriteOnly: return 0;
        case asic_reg::Access::Stored: break;
    }
    const uint32_t reads_set =
        idx == asic_reg::index(asic_reg::kMonitorResetDelay) ? asic_reg::kMonitorResetDelayReadsSet : 0;
    return state_.stored[idx] | reads_set;
}

uint32_t Asic::reply_for(uint32_t idx, bool is_read) {
    const uint32_t address = idx << 3;
    const uint32_t level = level_of(idx);
    if (is_read && !state_.has_fixed[idx] && !read_modelled(address)) {
        report_unmodelled_read(idx, level);
    }

    if (const int valve = regulated_valve_at(address); valve >= 0) {
        const bool detuned = ((state_.configuration.detuned >> valve) & 1) != 0;
        return std::max(regulated_counts(*valves_, valve, detuned, clock_), kNoCurrentCounts);
    }
    switch (address) {
        case asic_reg::kSenseReference: return sense_.reference(sense_inputs(), is_read);
        case asic_reg::kSenseMux: return sense_.node(sense_inputs(), is_read);
        case asic_reg::kRailAdc: return valves_->rail_adc();
        case asic_reg::kPumpMotorAdc: return pump_motor_counts();
        case asic_reg::kCanEnable: return can_enable_status();
        case asic_reg::kSupplyStatus: return supply_status(level, is_read);
        case asic_reg::kStageStatus: return stage_status(is_read);
        default: break;
    }

    if (const auto sequence = level_sequences_.find(idx);
        sequence != level_sequences_.end() && !sequence->second.empty() && clock_.hz() != 0) {
        const uint64_t step = std::max<uint64_t>(clock_.hz() / 1000 * kLevelStepMs, 1);
        return sequence->second[size_t(since_power_on() / step % sequence->second.size())];
    }
    if (const auto output = secondary_.find(idx); output != secondary_.end() && clock_.connected()) {
        return test_pulse_.level(output->second, level, since_power_on(), clock_.hz());
    }
    return level;
}

uint32_t Asic::pump_motor_counts() {
    const long rest = std::lround(state_.battery_volts * kPumpRestCountsPerVolt);
    const long terminal = std::lround(valves_->pump_terminal_filtered_volts() * kPumpCountsPerVolt);
    return std::min(uint32_t(std::max(terminal, rest)), uint32_t(asic_reg::kDataMask));
}

// A write's reply is the register before the write takes effect. In it the test supply's load shows without its filter;
// which of the two a unit does there is open.
uint32_t Asic::stage_status(bool is_read) {
    valves_->advance_pump();
    const bool loaded = is_read ? valves_->test_supply_loaded() : valves_->test_supply_loaded_lately();
    const bool bit4_open = state_.output_bit4_since != kNever && double(clock_.now() - state_.output_bit4_since) >=
                                                                     kOutputBit4FilterSeconds * double(clock_.hz());

    uint32_t status = state_.stored[asic_reg::index(asic_reg::kOutputControl)] & asic_reg::kStageWrittenBit7;
    status |= valves_->relay_request_unanswered() ? asic_reg::kStageRelayUnanswered : 0u;
    status |= valves_->pump_open_load() ? asic_reg::kStagePumpOpenLoad : 0u;
    status |= loaded ? asic_reg::kStageTestSupplyLoaded : 0u;
    status |= bit4_open ? asic_reg::kStageOutputBit4OpenLoad : 0u;
    status |= valves_->pump_conducting() ? 0u : asic_reg::kStageNoPumpCurrent;
    return status;
}

uint32_t Asic::can_enable_status() const {
    const bool error = monitor_ == nullptr || monitor_->state() == SafetyMonitor::State::Error;
    return (error ? asic_reg::kCanEnableReadsError : 0u) |
           (can_transceivers_.level() ? asic_reg::kCanEnableReadsOn : 0u);
}

// Every transfer, a write's reply as well, takes the latched bits and leaves set what still holds.
uint32_t Asic::supply_status(uint32_t level, bool is_read) {
    const uint16_t holds = supply_bits(state_.battery_volts);
    const uint32_t written = state_.stored[asic_reg::index(asic_reg::kMonitorReplies)];
    const uint32_t status = level | (written & asic_reg::kRepliesReadsConfigured) | state_.supply_latched | holds |
                            (state_.over_voltage ? asic_reg::kOverVoltage : 0u);
    state_.supply_latched = holds;
    if (is_read && state_.over_voltage_reported) {
        state_.over_voltage = state_.over_voltage_now;
        state_.over_voltage_reported = false;
    }
    return status;
}

uint32_t Asic::apply_read_faults(uint32_t idx, uint32_t reply) const {
    if (read_faults_.empty()) {
        return reply;
    }

    const uint32_t channel = state_.stored[asic_reg::index(asic_reg::kSenseMux)] & 7u;
    for (const uint32_t key : {idx, idx | (channel + 1) << 8}) {
        if (const auto fault = read_faults_.find(key); fault != read_faults_.end()) {
            const auto& [mask, value] = fault->second;
            reply = (reply & ~uint32_t(mask)) | (value & mask);
        }
    }
    return reply;
}

DriverSense::Inputs Asic::sense_inputs() const {
    const uint32_t battery = asic_reg::index(asic_reg::kBatteryAdc);
    const auto level = [&](uint32_t address, uint8_t written) -> std::optional<uint8_t> {
        if ((state_.configuration.suction_levels & written) == 0) {
            return std::nullopt;
        }
        return uint8_t(state_.stored[asic_reg::index(address)] & 0xFF);
    };
    return {.valves = *valves_,
            .clock = clock_,
            .powered_at = state_.powered_at,
            .battery_volts = state_.has_fixed[battery] ? state_.fixed[battery] * kAdcVolts : kNominalBatteryVolts,
            .mux = state_.stored[asic_reg::index(asic_reg::kSenseMux)],
            .detuned = state_.configuration.detuned,
            .suction_levels = {level(asic_reg::kSuctionLevelFront, 1u), level(asic_reg::kSuctionLevelRear, 2u)}};
}

// ---------------------------------------------------------------------- the sensors

void Asic::set_secondary(std::initializer_list<uint32_t> indices) {
    for (const uint32_t idx : indices) {
        secondary_.emplace(idx, secondary_.size() % PressureTest::kSensors);
    }
}

void Asic::wheel_rotation(int wheel, double kmh) {
    if (wheel < 0 || wheel >= int(kWssStatusReg.size()) || std::abs(kmh) <= kWssAtRestKmh) {
        return;
    }

    const bool forward_high = ((wss_forward_high_ >> wheel) & 1) != 0;
    const bool high = (kmh > 0) == forward_high;
    const uint32_t idx = asic_reg::index(kWssStatusReg[size_t(wheel)]);
    const auto others = uint16_t(state_.fixed[idx] & ~kWssDirection);
    set_fixed_register(idx, high ? uint16_t(others | kWssDirection) : others);
}

// ---------------------------------------------------------------------- snapshot

// The fault points' values too: a snapshot of an earlier time must not keep a later fault until they are set again.
void Asic::save(std::vector<uint8_t>& out) const {
    put_value(out, state_);
    sense_.save(out);
    put_value(out, can_transceivers_.level());
    put_value(out, status_);
    put_value(out, status_force_);
    put_value(out, uint32_t(read_faults_.size()));
    for (const auto& [key, force] : read_faults_) {
        put_value(out, key);
        put_value(out, force);
    }
    put_value(out, uint32_t(ramps_.size()));
    for (const auto& [idx, ramp] : ramps_) {
        put_value(out, idx);
        put_value(out, ramp);
    }
}

void Asic::load(const uint8_t*& in) {
    get_value(in, state_);
    sense_.load(in);
    bool transceivers_on = false;
    get_value(in, transceivers_on);
    can_transceivers_.restore(transceivers_on);
    get_value(in, status_);
    get_value(in, status_force_);

    const auto load_map = [&in](auto& map) {
        map.clear();
        uint32_t count = 0;
        get_value(in, count);
        for (uint32_t i = 0; i < count; i++) {
            uint32_t key = 0;
            get_value(in, key);
            get_value(in, map[key]);
        }
    };
    load_map(read_faults_);
    load_map(ramps_);
}

}  // namespace sim::mk60e5
