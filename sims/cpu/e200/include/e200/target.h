// An e200 as the shared debugger sees it (common/debug/target.h): registers and memory by effective address, through the
// MMU as the core sees them now, single steps through the interpreter, and the PowerPC stack's back chain.
#pragma once

#include <optional>
#include <vector>

#include "common/debug/core_target.h"
#include "e200/machine.h"

namespace sim::e200 {

inline constexpr common::CoreInfo kCoreInfo{.cpu = "e200", .address_digits = 8};

class Target : public common::CoreTarget<Machine, kCoreInfo> {
   public:
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;

   protected:
    Target(Machine& machine, common::Symbols symbols);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;

   private:
    std::optional<uint32_t> word(uint32_t ea);
    bool after_call(uint32_t ret);
};

}  // namespace sim::e200
