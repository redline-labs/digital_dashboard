#include "sc560002/can.h"

#include <array>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "mcore/bad_access.h"
#include "mcore/machine.h"

namespace sim::sc560002 {

using common::BusErrorKind;
using common::BusFault;
using common::EffectKind;
using common::FaultRecord;
using mcore::DeviceRegister;
using peripherals::flexcan::Mcr;
using peripherals::flexcan::Variant;

namespace {

constexpr size_t kNamedRegisters = 18;

constexpr std::array<DeviceRegister, kNamedRegisters> named_registers(const Variant& variant) {
    using namespace peripherals::flexcan;
    const auto count = uint16_t(variant.buffers);
    return {{
        {"MCR", kMcr, 2},
        {"MAXMB", kMaxmb, 2},
        {"CR", kCr, 4},
        {"TIMER", kTimer, 4},
        {"RXGMASK", kRxGlobalMask, 4},
        {"RX14MASK", kRx14Mask, 4},
        {"RX15MASK", kRx15Mask, 4},
        {"ECR", kEcr, 4},
        {"ESR", kEsr, 4},
        {"IMRH", kImrh, 4},
        {"IMRL", kImrl, 4},
        {"IFRH", kIfrh, 4},
        {"IFRL", kIfrl, 4},
        {"MB_CS", kBuffers, 4, count, kBufferBytes},
        {"MB_ID", kBuffers + 4, 4, count, kBufferBytes},
        {"MB_DATA0", kBuffers + 8, 4, count, kBufferBytes},
        {"MB_DATA1", kBuffers + 12, 4, count, kBufferBytes},
        {"RXIMR", kIndividualMasks, 4, count, 4},
    }};
}

constexpr auto kRegisters64 = named_registers(kFlexCan64);
constexpr auto kRegisters32 = named_registers(kFlexCan32);

std::span<const DeviceRegister> registers_of(const Variant& variant) {
    return variant.buffers == kFlexCan64.buffers ? kRegisters64 : kRegisters32;
}

constexpr bool beyond_registers(uint32_t offset) {
    return offset >= FlexCan::kRegisterBytes;
}

constexpr std::array<std::pair<std::string_view, BusErrorKind>, 4> kErrorKinds{{{"bit", BusErrorKind::Bit},
                                                                                {"stuff", BusErrorKind::Stuff},
                                                                                {"form", BusErrorKind::Form},
                                                                                {"crc", BusErrorKind::Crc}}};

// A bit error for a name it does not know.
BusErrorKind error_kind_of(std::string_view name) {
    for (const auto& [text, kind] : kErrorKinds) {
        if (name == text) {
            return kind;
        }
    }
    return BusErrorKind::Bit;
}

BusFault::Mode wire_mode_of(const common::Effect& effect) {
    return effect.kind == EffectKind::Open ? BusFault::Mode::Open : effect.named_effect<BusFault::Mode>();
}

void set_wire_faults(common::CanBus& bus, const std::vector<FaultRecord>& faults) {
    std::vector<BusFault> wire;
    for (const FaultRecord& fault : faults) {
        wire.push_back({.mode = wire_mode_of(fault.effect),
                        .error = error_kind_of(fault.effect.detail),
                        .start_s = fault.activation.from,
                        .end_s = fault.activation.until,
                        .error_flags_per_s = fault.effect.value});
    }
    bus.set_faults(std::move(wire));
}

void check_wire_fault(const FaultRecord& fault) {
    if (fault.effect.kind != EffectKind::Open && fault.effect.kind != EffectKind::Named) {
        throw std::runtime_error(std::string("canbus: unknown mode ") + common::effect_name(fault.effect.kind));
    }
    if (wire_mode_of(fault.effect) == BusFault::Mode::Errors && !(fault.effect.value > 0)) {
        throw std::runtime_error("canbus: errors needs a level, the error flags per second (greater than 0)");
    }
}

void add_controller_fault(peripherals::FlexCan& can, const FaultRecord& fault) {
    const common::Effect& effect = fault.effect;
    const double from = fault.activation.from;
    const double until = fault.activation.until;
    const peripherals::FlexCan::Delay delay{.delay_us = effect.value, .polls = int(effect.arg("polls", -1))};
    switch (effect.named_effect<CanControllerFault>()) {
        case CanControllerFault::SoftResetStuck:
            can.hang_soft_reset(from, until);
            return;
        case CanControllerFault::BufferRamStuck:
            can.stick_buffer_bits(from, until, uint32_t(effect.arg("addr", 0)), effect.mask, effect.bits);
            return;
        case CanControllerFault::DisableAckLate:
            can.delay_disable_ack(from, until, delay);
            return;
        case CanControllerFault::FreezeAckLate:
            can.delay_freeze_ack(from, until, delay);
            return;
        case CanControllerFault::SoftResetLate:
            can.delay_soft_reset(from, until, delay);
            return;
    }
}

}  // namespace

FlexCan::FlexCan(std::string name, const CanModule& module, uint64_t tick_hz)
    : Device(name, common::Timing::Timed),
      sources_(module.sources),
      registers_(registers_of(module.variant)),
      tick_hz_(tick_hz),
      can_(std::move(name), module.variant,
           {.tick_hz = tick_hz, .system_hz = tick_hz, .oscillator_hz = kOscillatorHz}) {
    can_.host = &host_;
    can_.seed_error_flags(module.error_seed);
}

void FlexCan::connect_irq(common::IrqSink& sink) {
    can_.buffer_irq.front() = {&sink, sources_.buffers};
    can_.error_irq = {&sink, sources_.error};
    can_.bus_off_irq = {&sink, sources_.bus_off};
    can_.wake_irq = {&sink, sources_.wake};
}

void FlexCan::set_enabled_out_of_reset(bool enabled) {
    can_.set_mcr_out_of_reset(enabled ? kMcrEnabled : detail::kCanMcrDisabled);
}

bool FlexCan::refuses_user_access(uint32_t offset, unsigned) const {
    return offset < peripherals::flexcan::kCr || can_.mcr().supervisor_only();
}

// (Also as it is added to a machine, whose clock it cannot know before.)
void FlexCan::core_clock_changed(uint64_t now) {
    if (machine_->cfg.tick_hz != tick_hz_) {
        throw std::logic_error(name() + ": made for another tick than the machine's");
    }
    can_.set_system_clock(machine_->core_hz(), now);
}

uint32_t FlexCan::read(uint32_t offset, unsigned size) {
    if (beyond_registers(offset)) {
        mcore::bus_note::beyond_registers();
        return 0;
    }
    return can_.read(offset, size);
}

uint32_t FlexCan::peek(uint32_t offset, unsigned size) {
    return beyond_registers(offset) ? 0 : can_.peek(offset, size);
}

void FlexCan::write(uint32_t offset, unsigned size, uint32_t value) {
    if (beyond_registers(offset)) {
        mcore::bus_note::beyond_registers();
        return;
    }
    can_.write(offset, size, value);
}

CanFaultPoints::CanFaultPoints(const common::FaultSite& site, size_t number, FlexCan& can, common::CanBus& bus)
    : wire(
          site, "wire",
          "the wire of CAN bus " + std::to_string(number) +
              ": ECU disconnected, shorted, stuck dominant, a faulty node's error flags, a disturbance, the ECU alone "
              "with one other node",
          "open, noack, recessive, dominant, dominant_rx, errors, disturb, alone",
          [&bus](const std::vector<FaultRecord>& faults, size_t) { set_wire_faults(bus, faults); }, check_wire_fault),
      controller(site, "controller",
                 "the FlexCAN module: its soft reset never completes or completes late, a stuck cell in its buffer "
                 "RAM, its disable-mode or freeze acknowledge delayed or missing",
                 "softrst_stuck, mbram, lpmack, frzack, softrst_late",
                 [&can](const std::vector<FaultRecord>& faults, size_t known) {
                     for (const FaultRecord& fault : std::span(faults).subspan(known)) {
                         add_controller_fault(can.controller(), fault);
                     }
                 },
                 [&can](const FaultRecord& fault) {
                     if (fault.effect.named_effect<CanControllerFault>() == CanControllerFault::BufferRamStuck &&
                         !can.controller().has_cell(uint32_t(fault.effect.arg("addr", 0)))) {
                         throw std::runtime_error(fault.path + ": no buffer or mask at the stuck cell's addr");
                     }
                 }) {
    wire.name_effects(kCanWireEffects);
    controller.name_effects(kCanControllerEffects);
}

}  // namespace sim::sc560002
