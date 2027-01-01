// The SC560002's two CAN controllers: FlexCAN2 (peripherals/flexcan) with individual receive masks, a wake-up and a
// supervisor bit, one with 64 buffers and one with 32. FlexCan puts one of them on the M·CORE's bus.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "common/can_bus.h"
#include "common/faults.h"
#include "common/irq_line.h"
#include "flexcan/flexcan.h"
#include "flexcan/registers.h"
#include "flexcan/variant.h"
#include "mcore/device.h"
#include "sc560002/map.h"

namespace sim::sc560002 {

// A module's sources on the interrupt controller.
struct CanInterruptSources {
    int buffers;  // any buffer's flag with its bit in IMRH or IMRL
    int error;
    int bus_off;
    int wake;
};

struct CanModule {
    uint32_t base;
    const peripherals::flexcan::Variant& variant;
    CanInterruptSources sources;
    uint64_t error_seed;  // of a faulty node's random error flags
};

namespace detail {
// MCR's high half. Measured: bits 0x2022 (later modules' FEN, WRNEN and SRXDIS) are not there.
inline constexpr uint32_t kCanMcrBits = 0xFFFF & ~0x2022u;
// What a soft reset with MDIS set leaves (measured). The value at power-on is not known: FlexCan::kMcrEnabled.
inline constexpr uint32_t kCanMcrDisabled = 0xD890;

inline constexpr std::array<peripherals::flexcan::BufferGroup, 1> kAllOf64{{{0, 64}}};
inline constexpr std::array<peripherals::flexcan::BufferGroup, 1> kAllOf32{{{0, 32}}};
}  // namespace detail

inline constexpr peripherals::flexcan::Variant kFlexCan64{.buffers = 64,
                                                          .mcr_out_of_reset = detail::kCanMcrDisabled,
                                                          .mcr_bits = detail::kCanMcrBits,
                                                          .groups = detail::kAllOf64};
inline constexpr peripherals::flexcan::Variant kFlexCan32{.buffers = 32,
                                                          .mcr_out_of_reset = detail::kCanMcrDisabled,
                                                          .mcr_bits = detail::kCanMcrBits,
                                                          .groups = detail::kAllOf32};
static_assert(is_sound(kFlexCan64) && is_sound(kFlexCan32), "the SC560002's FlexCANs");
static_assert(kFlexCan64.has_individual_masks() && kFlexCan32.has_individual_masks());

// By number. Source 10, module 0's wake-up, follows from the layout of the other group; the rest was measured.
inline constexpr std::array<CanModule, 2> kCanModules{{
    {.base = map::kCan0,
     .variant = kFlexCan64,
     .sources = {.buffers = 11, .error = 9, .bus_off = 8, .wake = 10},
     .error_seed = 0x9E37'79B8'7F4A'7C15},
    {.base = map::kCan1,
     .variant = kFlexCan32,
     .sources = {.buffers = 3, .error = 1, .bus_off = 0, .wake = 2},
     .error_seed = 0x9E37'79BB'7F4A'7C15},
}};
static_assert(
    [] {
        uint32_t taken = 0;
        for (const CanModule& module : kCanModules) {
            const CanInterruptSources& s = module.sources;
            for (const int source : {s.buffers, s.error, s.bus_off, s.wake}) {
                if (source < 0 || source >= 32 || ((taken >> source) & 1) != 0) {
                    return false;
                }
                taken |= 1u << source;
            }
        }
        return true;
    }(),
    "two FlexCAN interrupts on one source");

class FlexCan final : public mcore::Device {
   public:
    static constexpr uint64_t kOscillatorHz = 8'000'000;
    static constexpr uint32_t kRegisterBytes = 0x980;  // past them nothing answers; the window is a page
    // The manual's MCR out of reset: enabled, in freeze mode.
    static constexpr uint32_t kMcrEnabled = 0x5980;

    // `tick_hz` is the rate of the machine it will be added to.
    FlexCan(std::string name, const CanModule& module, uint64_t tick_hz);

    static mcore::Placement placement(const CanModule& module) {
        return {.base = module.base, .size = map::kPage, .supervisor = {{0, map::kPage}}};
    }

    // The module itself: the bus it is on, the transceiver, its faults, counters and observers.
    peripherals::FlexCan& controller() {
        return can_;
    }
    const peripherals::FlexCan& controller() const {
        return can_;
    }

    // Its interrupts, to its sources on the interrupt controller.
    void connect_irq(common::IrqSink& sink);

    // Out of a reset of the chip enabled and in freeze mode, as the manual has it and as a boot loader that never
    // clears MDIS needs it. Without it, disabled: as such a boot loader leaves the module for the program after it.
    void set_enabled_out_of_reset(bool enabled);

    // ---- mcore::Device
    // Measured: a user's access of MCR is refused, and with MCR's SUPV set every one of the module.
    bool refuses_user_access(uint32_t offset, unsigned size) const override;
    void core_clock_changed(uint64_t now) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return registers_;
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override {
        return can_.next_event();
    }
    void sync(uint64_t now) override {
        can_.sync(now);
    }
    void reset() override {
        can_.reset();
    }
    void save(std::vector<uint8_t>& out) const override {
        can_.save(out);
    }
    void load(const uint8_t*& in) override {
        can_.load(in);
    }

   private:
    // The machine, which this device gets to know when it is added, as the module inside sees it.
    class Host final : public common::BusHost {
       public:
        explicit Host(const FlexCan& device) : device_(device) {
        }
        uint64_t now() const override {
            return device_.host != nullptr ? device_.host->now() : 0;
        }
        uint64_t hz() const override {
            return device_.tick_hz_;
        }
        void reschedule(uint64_t event) override {
            if (device_.host != nullptr) {
                device_.host->reschedule(event);
            }
        }

       private:
        const FlexCan& device_;
    };

    const CanInterruptSources sources_;
    const std::span<const mcore::DeviceRegister> registers_;
    const uint64_t tick_hz_;
    Host host_{*this};
    peripherals::FlexCan can_;
};

// ---- fault points

// The faults of the wire. The generic "open" is the board's stub cut off, and "noack" another name for it.
inline constexpr std::array kCanWireEffects{common::named("noack", common::BusFault::Mode::Open),
                                            common::named("recessive", common::BusFault::Mode::Recessive),
                                            common::named("dominant", common::BusFault::Mode::Dominant),
                                            common::named("dominant_rx", common::BusFault::Mode::DominantRx),
                                            common::named("errors", common::BusFault::Mode::Errors),
                                            common::named("disturb", common::BusFault::Mode::Disturb),
                                            common::named("alone", common::BusFault::Mode::Alone)};

enum class CanControllerFault : uint8_t {
    SoftResetStuck,
    BufferRamStuck,
    DisableAckLate,
    FreezeAckLate,
    SoftResetLate
};
inline constexpr std::array kCanControllerEffects{common::named("softrst_stuck", CanControllerFault::SoftResetStuck),
                                                  common::named("mbram", CanControllerFault::BufferRamStuck),
                                                  common::named("lpmack", CanControllerFault::DisableAckLate),
                                                  common::named("frzack", CanControllerFault::FreezeAckLate),
                                                  common::named("softrst_late", CanControllerFault::SoftResetLate)};

// SITE.wire and SITE.controller, of module `number`. Both outlive the points.
struct CanFaultPoints {
    CanFaultPoints(const common::FaultSite& site, size_t number, FlexCan& can, common::CanBus& bus);

    // `value` is the error flags per second of "errors", and `detail` the kind of error that it and "disturb" cause:
    // bit, stuff, form or crc.
    common::FaultConfig wire;
    // "mbram" takes the stuck bits' `mask`, their level `bits`, and the word's offset as the argument addr; the late
    // ones a delay in microseconds as `value` (negative: until the fault ends), or the argument polls, a number of
    // reads of MCR.
    common::FaultConfig controller;
};

}  // namespace sim::sc560002
