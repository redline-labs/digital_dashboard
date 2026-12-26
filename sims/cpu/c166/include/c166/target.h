// A C166 as the shared debugger sees it (common/debug/target.h): its 24-bit addresses as they are, and what the program
// does recorded for `sim study` (c166/recorder.h).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "c166/machine.h"
#include "c166/recorder.h"
#include "common/debug/core_target.h"

namespace sim::c166 {

inline constexpr common::CoreInfo kCoreInfo{
    .cpu = "c166", .address_digits = 6, .little_endian = true, .pc_mask = 0xFF'FFFF};

// Of the whole flash as it is now: which firmware this is, to whatever is kept about it.
std::string firmware_hash(const Core& core);

class Target : public common::CoreTarget<Machine, kCoreInfo> {
   public:
    ~Target() override {
        m_.record(nullptr);
    }
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;

    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;
    bool interrupted() const override {
        return interrupted_;
    }

    std::string firmware() const override {
        return firmware_;
    }
    uint64_t data_address(uint64_t near) const override;
    uint64_t pointed_to(uint64_t pointer, size_t size) const override;

    bool set_profiling(bool on) override;
    void clear_profile() override;
    nlohmann::json profile_status() const override;
    bool write_profile(const std::string& path, std::string& error) const override;

   protected:
    // `board`: as `sim` names it, for the profile. The machine has its firmware already.
    Target(Machine& machine, common::Symbols symbols, std::string board);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;

   private:
    const std::string board_;
    const std::string firmware_;
    bool interrupted_ = false;
    std::unique_ptr<Recorder> recorder_;  // once asked for
};

}  // namespace sim::c166
