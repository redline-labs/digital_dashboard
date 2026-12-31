// A CPU12 as the shared debugger sees it (common/debug/target.h). Beside the board's signals, every device's registers
// have names, DEVICE.REG (can.RFLG, tim.TCNT), read without side effects. What the program does is recorded for `sim study`
// (hcs12/recorder.h).
#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/debug/recording_target.h"
#include "hcs12/machine.h"
#include "hcs12/recorder.h"

namespace sim::hcs12 {

inline constexpr common::CoreInfo kCoreInfo{.cpu = "hcs12", .address_digits = 4, .pc_mask = 0xFFFF};

// SHA-256 of a firmware's code, hex: which firmware this is, to whatever is kept about it.
std::string firmware_hash(std::span<const uint8_t> code);

class Target : public common::RecordingTarget<Machine, kCoreInfo, Recorder> {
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
    Target(Machine& machine, common::Symbols symbols, Layout layout, Identity identity);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;
    std::unique_ptr<Recorder> make_recorder() const override;

   private:
    const Layout layout_;
};

}  // namespace sim::hcs12
