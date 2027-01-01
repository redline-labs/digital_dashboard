// An M·CORE as the shared debugger sees it (common/debug/target.h), and what the program does recorded for `sim study`
// (mcore/recorder.h).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "common/debug/recording_target.h"
#include "mcore/machine.h"
#include "mcore/recorder.h"

namespace sim::mcore {

inline constexpr common::CoreInfo kCoreInfo{.cpu = "mcore", .address_digits = 8, .little_endian = false};

// Of the whole flash at 0 as it is now: which firmware this is, to whatever is kept about it.
std::string firmware_hash(Machine& machine);

class Target : public common::RecordingTarget<Machine, kCoreInfo, Recorder> {
   public:
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    // The core keeps no chain of frames: these are r15 and the words of the stack that point behind a call, so one that
    // a function has left there counts too.
    std::vector<uint64_t> return_addresses() override;
    bool interrupted() const override {
        return interrupted_;
    }

   protected:
    // `board`: as `sim` names it, for the profile. The machine has its firmware already.
    Target(Machine& machine, common::Symbols symbols, std::string board);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;
    std::unique_ptr<Recorder> make_recorder() const override {
        return std::make_unique<Recorder>(m_.cfg.code_size);
    }

   private:
    bool after_call(uint32_t address);

    bool interrupted_ = false;
};

}  // namespace sim::mcore
