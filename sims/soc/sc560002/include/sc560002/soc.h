// The SC560002 as one part: the M·CORE machine with its memories, the
// peripherals at their addresses and what connects them. A board wires its
// chips to what is public here, and then calls reset().
//
// A member's path, such as "soc.qspi", is the one that a scenario names its
// fault points by. The devices are added in one order, which is that of
// snapshots and of events due at the same tick.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "common/can_bus.h"
#include "common/clock.h"
#include "common/faults.h"
#include "common/kline.h"
#include "common/net.h"
#include "common/part.h"
#include "mcore/machine.h"
#include "sc560002/can.h"
#include "sc560002/edge_port.h"
#include "sc560002/error_logic.h"
#include "sc560002/flash_controller.h"
#include "sc560002/intc.h"
#include "sc560002/map.h"
#include "sc560002/memory_upsets.h"
#include "sc560002/mios.h"
#include "sc560002/pll.h"
#include "sc560002/ports.h"
#include "sc560002/qspi.h"
#include "sc560002/reset_controller.h"
#include "sc560002/sci.h"
#include "sc560002/test_words.h"

namespace sim::sc560002 {

struct SocConfig {
    // Its code_size is not used: the code view has the flash's size.
    mcore::MachineConfig machine{};
    // The levels the board drives its pins to, until it says otherwise.
    std::array<uint8_t, Ports::kPorts> port_levels{};
    uint8_t edge_port_levels = 0;
    // The vector table that the core starts from after a reset.
    uint32_t reset_vbr = 0;
    // SYNCR after a reset, for a program that starts without the boot loader that
    // would have set it. Empty: the chip's.
    std::optional<uint32_t> syncr_after_reset{};
};

// What the memories hold when the chip is built. Shorter than the memory: the
// rest is erased.
struct SocImages {
    std::vector<uint8_t> flash{};       // from address 0
    std::vector<uint8_t> data_flash{};  // the page at map::kDataFlash
};

// SITE.kline
inline constexpr std::array kKLineEffects{common::named("low", common::LineFaultKind::ShortToGround),
                                          common::named("high", common::LineFaultKind::ShortToBattery),
                                          common::named("rx_open", common::LineFaultKind::ReceiveOpen)};

// SITE.bus: the data accesses that get a transfer error.
enum class BusErrorAccess : uint8_t { Read, Write, Any };
inline constexpr std::array kBusErrorEffects{common::named("read", BusErrorAccess::Read),
                                             common::named("write", BusErrorAccess::Write),
                                             common::named("any", BusErrorAccess::Any)};

class Sc560002 {
   public:
    // The fault points go into `faults`, which has to outlive the chip. Null:
    // into no list. Throws std::invalid_argument if an image does not fit.
    explicit Sc560002(const SocConfig& config, SocImages images = {}, common::FaultList* faults = nullptr);
    Sc560002(const Sc560002&) = delete;
    Sc560002& operator=(const Sc560002&) = delete;

    mcore::Machine& machine() {
        return *machine_;
    }
    common::Clock clock() const {
        return machine_->clock();
    }
    // Every device, and then the core.
    void reset() {
        machine_->reset(reset_block->reset_vbr);
    }

    std::array<common::CanBus, 2> can_bus;  // the one that each controller is on
    // The pin that tells the board of an error of the memories: true while there
    // is one.
    common::Net<bool>& error_line() {
        return *error_line_;
    }
    const std::shared_ptr<common::KLine>& k_line() const {
        return sci->line();
    }

    // What an image of the flash does not say, for who keeps the array over a
    // power cycle: whether the test words of the chip's maker are still there,
    // and the check bits that do not fit their data.
    struct FlashEcc {
        bool factory_words = true;
        std::vector<std::pair<uint32_t, uint8_t>> stale_checks{};
    };
    FlashEcc flash_ecc() const;
    void set_flash_ecc(const FlashEcc& ecc);

    common::Part<Intc> intc;                    // soc.intc
    common::Part<Mios> mios_f8;                 // soc.mios.f8
    common::Part<Mios> mios_d8;                 // soc.mios.d8
    common::Part<Ports> ports;                  // soc.ports
    std::array<common::Part<FlexCan>, 2> can;   // soc.can[0], soc.can[1]
    common::Part<FlashTestWords> test_words;    // soc.test_words
    common::Part<MemDefects> memory_defects;    // soc.ecc
    common::Part<MemoryUpsets> upsets;          // soc.ram
    common::Part<Qspi> qspi;                    // soc.qspi
    common::Part<ResetController> reset_block;  // soc.reset
    common::Part<EdgePort> edge_port;           // soc.eport
    common::Part<FlashController> flash;        // soc.flash
    common::Part<Pll> pll;                      // soc.pll
    common::Part<Sci> sci;                      // soc.sci

    // The fault points of the connections, for a caller that attaches its faults
    // directly.
    CanFaultPoints& can_faults(size_t number) {
        return *can_faults_.at(number);
    }
    common::FaultPointBase& k_line_point() {
        return k_line_fault_;
    }
    common::FaultPointBase& bus_error_point() {
        return bus_error_fault_;
    }

   private:
    common::FaultSite site(const char* path) const {
        return {.list = faults_, .prefix = path};
    }
    void add_memories(std::vector<uint8_t> flash);
    void add_error_logic();
    void connect_flash();
    void connect_resets(const SocConfig& config);
    void inject_line_fault(const common::FaultRecord& fault);
    void add_bus_error(const common::FaultRecord& fault);

    common::FaultList* faults_;
    std::unique_ptr<mcore::Machine> machine_;
    std::shared_ptr<common::Net<bool>> error_line_ = std::make_shared<common::Net<bool>>();
    std::array<std::unique_ptr<CanFaultPoints>, 2> can_faults_;
    common::FaultConfig k_line_fault_;
    common::FaultConfig bus_error_fault_;
};

}  // namespace sim::sc560002
