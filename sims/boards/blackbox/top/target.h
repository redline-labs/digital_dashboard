// The Black Box as the shared debugger sees it (host/debug/target.h): the C166's 24-bit addresses as they are, and the
// board's own names:
//
//   supply.v  gate[1].position.v  gate[1].enable.v ...   the analog inputs (board/wiring.h); can be set
//   gate[1].pwm.hz  gate[1].pwm.duty                     a gate's PWM input, duty the share it is high; can be set
//   can.bit_rate  can.sent  can.received  can.missed
//   P2_IN  P2_OUT  P5_IN  P6_IN ...                      the ports
#pragma once

#include <memory>
#include <string>

#include "blackbox/board/blackbox.h"
#include "c166/recorder.h"
#include "host/debug/target.h"

namespace sim::blackbox {

class BlackboxTarget final : public common::DebugTarget {
   public:
    BlackboxTarget(Blackbox& box, common::Symbols symbols) : b_(box), symbols_(std::move(symbols)) {
    }
    ~BlackboxTarget() override {
        b_.soc.m.record(nullptr);
    }
    BlackboxTarget(const BlackboxTarget&) = delete;
    BlackboxTarget& operator=(const BlackboxTarget&) = delete;

    std::string cpu() const override {
        return "c166";
    }
    int address_digits() const override {
        return 6;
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
    bool interrupted() const override {
        return interrupted_;
    }
    void clear_exit() override;
    void reset() override;

    std::vector<uint64_t> return_addresses() override;

    std::any snapshot() override;
    void restore(const std::any& snapshot) override;

    const common::Symbols& symbols() const override {
        return symbols_;
    }
    std::string firmware() const override {
        return firmware_;
    }
    uint64_t data_address(uint64_t near) const override;
    uint64_t pointed_to(uint64_t pointer, size_t size) const override;
    std::optional<double> read_device_name(const std::string& name, std::string& error) override;
    std::optional<std::string> write_device_name(const std::string& name, const nlohmann::json& value) override;

    bool set_profiling(bool on) override;
    void clear_profile() override;
    nlohmann::json profile_status() const override;
    bool write_profile(const std::string& path, std::string& error) const override;

   private:
    std::optional<c166::Insn> insn(uint32_t address) const;

    Blackbox& b_;
    common::Symbols symbols_;
    bool stepped_ = false;
    bool interrupted_ = false;
    const std::string firmware_ = firmware_hash(b_.soc.m.core());  // as it was loaded
    std::unique_ptr<c166::Recorder> recorder_;                     // once asked for
};

// What was recorded of a box whose flash was `firmware`, to a file (common/profile.h). Throws std::runtime_error.
void save_profile(const std::string& path, const c166::Recorder& recorder, const std::string& firmware);

}  // namespace sim::blackbox
