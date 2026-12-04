// The BD992 as the shared debugger sees it (host/debug/target.h). The debugger has one CPU and the Zynq has two, so
// the target follows a selected core: its registers, its MMU for memory and decoding, its single steps. A stop at a
// watch selects the core that stopped; the device name `core` reads and selects it. Watches are on every core.
//
// Return addresses walk the frame-pointer chain an A32 function built with frame pointers keeps ({fp, lr} pushed,
// fp pointing at the saved lr), each one kept only when the instruction before it is a call.
//
// The board's own names:
//   core                               the selected core (write 0 or 1 to select)
//   can0.bit_rate  can0.sent  can0.received   (can0, can1: the PS CAN controllers)
//   pl_configured  waiting             whether devcfg has configured the PL; whether the selected core sleeps
#pragma once

#include <memory>

#include "armv7/profile.h"
#include "bd992/board/bd992.h"
#include "host/debug/target.h"

namespace sim::bd992 {

class Bd992Target final : public common::DebugTarget {
   public:
    Bd992Target(Board& board, common::Symbols symbols) : b_(board), symbols_(std::move(symbols)) {
    }

    unsigned selected() const {
        return core_;
    }

    std::string cpu() const override {
        return "armv7";
    }
    int address_digits() const override {
        return 8;
    }
    bool little_endian() const override {
        return true;
    }
    double seconds() const override;
    uint64_t now() const override;
    uint64_t ticks(double seconds) const override;

    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    nlohmann::json registers() const override;
    std::optional<uint64_t> read_register(const std::string& name) const override;
    bool write_register(const std::string& name, uint64_t value) override;

    bool peek(uint64_t address, uint8_t* out, size_t size) override;
    bool poke(uint64_t address, const uint8_t* in, size_t size) override;
    common::Decoded decode(uint64_t address) override;

    void watch_pc(uint64_t pc, bool on) override;
    void skip_pc_once(uint64_t pc) override;
    int add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) override;
    void remove_data_watch(int id) override;
    common::TargetStop run_until(uint64_t tick) override;
    common::TargetStop step_instruction(uint64_t max_ticks) override;
    bool stepped() const override {
        return stepped_;
    }
    void clear_exit() override;
    void reset() override;

    std::vector<uint64_t> return_addresses() override;

    std::any snapshot() override;
    void restore(const std::any& snapshot) override;

    const common::Symbols& symbols() const override {
        return symbols_;
    }
    bool set_profiling(bool on) override;
    void clear_profile() override;
    nlohmann::json profile_status() const override;
    bool write_profile(const std::string& path, std::string& error) const override;

    std::optional<double> read_device_name(const std::string& name, std::string& error) override;
    std::optional<std::string> write_device_name(const std::string& name, const nlohmann::json& value) override;

   private:
    armv7::CpuState& state() const;
    std::optional<uint32_t> word(uint32_t va);
    bool after_call(uint32_t ret);
    common::TargetStop from(const armv7::Stop& stop);

    Board& b_;
    common::Symbols symbols_;
    unsigned core_ = 0;
    bool stepped_ = false;
    std::unique_ptr<armv7::Profile> profile_;  // made at the first start; attached to the machine while recording
};

}  // namespace sim::bd992
