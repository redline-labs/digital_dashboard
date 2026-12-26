// A CPU08 as the shared debugger sees it (common/debug/target.h). Beside the board's signals, every device's registers
// have names, DEVICE.REG (mscan.CTFLG, tim1.TSC), read without side effects.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "common/debug/core_target.h"
#include "hc08/machine.h"

namespace sim::hc08 {

inline constexpr common::CoreInfo kCoreInfo{.cpu = "hc08", .address_digits = 4, .pc_mask = 0xFFFF};

class Target : public common::CoreTarget<Machine, kCoreInfo> {
   public:
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;
    std::optional<double> read_device_name(const std::string& name, std::string& error) override;

   protected:
    // What tells a return address from any other word on the stack: where the firmware's stack begins, and its code.
    struct Layout {
        uint16_t stack_top = 0;
        uint16_t code_start = 0;
    };
    Target(Machine& machine, common::Symbols symbols, Layout layout);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;

   private:
    const Layout layout_;
};

}  // namespace sim::hc08
