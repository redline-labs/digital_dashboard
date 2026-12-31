// A C166 as the shared debugger sees it (common/debug/target.h): its 24-bit addresses as they are, and what the program
// does recorded for `sim study` (c166/recorder.h).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "c166/machine.h"
#include "c166/recorder.h"
#include "common/debug/recording_target.h"

namespace sim::c166 {

inline constexpr common::CoreInfo kCoreInfo{
    .cpu = "c166", .address_digits = 6, .little_endian = true, .pc_mask = 0xFF'FFFF};

// Of the whole flash as it is now: which firmware this is, to whatever is kept about it.
std::string firmware_hash(const Core& core);

class Target : public common::RecordingTarget<Machine, kCoreInfo, Recorder> {
   public:
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;
    bool interrupted() const override {
        return interrupted_;
    }

    uint64_t data_address(uint64_t near) const override;
    uint64_t pointed_to(uint64_t pointer, size_t size) const override;

   protected:
    // `board`: as `sim` names it, for the profile. The machine has its firmware already.
    Target(Machine& machine, common::Symbols symbols, std::string board);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;
    std::unique_ptr<Recorder> make_recorder() const override {
        return std::make_unique<Recorder>();
    }

   private:
    bool interrupted_ = false;
};

}  // namespace sim::c166
