// An ARMv7 machine as the shared debugger sees it (common/debug/target.h). The debugger has one CPU and the machine may
// have several, so the target follows a selected core: its registers, its MMU for memory and decoding, its single steps. A
// stop at a watch selects the core that stopped. Watches are on every core.
//
// Return addresses walk the frame-pointer chain an A32 function built with frame pointers keeps ({fp, lr} pushed,
// fp pointing at the saved lr), each one kept only when the instruction before it is a call.
//
// Beside the board's signals, two names follow the selection:
//   core      the selected core (write its number to select)
//   waiting   whether it sleeps
#pragma once

#include <any>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "armv7/machine.h"
#include "armv7/profile.h"
#include "common/debug/core_target.h"

namespace sim::armv7 {

inline constexpr common::CoreInfo kCoreInfo{.cpu = "armv7", .address_digits = 8, .little_endian = true};

class Target : public common::CoreTarget<Machine, kCoreInfo, Core> {
   public:
    ~Target() override {
        m_.set_profile(nullptr);
    }
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;

    unsigned selected() const {
        return core_;
    }

    uint64_t now() const override {
        return m_.time();
    }
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;

    std::any snapshot() override;
    void restore(const std::any& snapshot) override;

    bool set_profiling(bool on) override;
    void clear_profile() override;
    nlohmann::json profile_status() const override;
    bool write_profile(const std::string& path, std::string& error) const override;

    std::optional<double> read_device_name(const std::string& name, std::string& error) override;
    std::optional<std::string> write_device_name(const std::string& name, const nlohmann::json& value) override;

   protected:
    Target(Machine& machine, common::Symbols symbols);

    Core& file() const override;
    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;
    void ran(const common::Stop& stop) override;

   private:
    std::optional<uint32_t> word(uint32_t va);
    std::optional<uint16_t> half(uint32_t va);
    bool after_call(uint32_t ret);

    unsigned core_ = 0;
    std::unique_ptr<Profile> profile_;  // made at the first start; attached to the machine while recording
};

}  // namespace sim::armv7
