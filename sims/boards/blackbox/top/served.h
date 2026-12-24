// The simulated Black Box as host/server.h serves it: the board, its debug target and session (host/debug), its CAN port
// on can0 by default, and the agent methods for what is wired to its connector and for the serial port behind its USB.
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "blackbox/board/blackbox.h"
#include "blackbox/top/target.h"
#include "host/debug/session.h"
#include "host/serve_config.h"
#include "host/served_board.h"

namespace sim::blackbox {

const common::ServeSchema& serve_schema();

struct BlackboxOptions {
    std::string dump{};                  // the directory with flash_C00000.bin and the others
    std::string eeprom{};                // a raw image; empty: erased
    std::vector<std::string> symbols{};  // JSON tables or ELF files
    c166::Engine engine = c166::kDefaultEngine;
    bool allow_write = false;  // agents may write memory and registers
};

// The board with its images in, powered on. Throws std::runtime_error saying what is wrong.
std::unique_ptr<Blackbox> make_blackbox(const BlackboxOptions& options);

class BlackboxServed final : public common::ServedBoard {
   public:
    explicit BlackboxServed(BlackboxOptions options);

    Blackbox& blackbox() {
        return *box_;
    }

    double seconds() const override;
    common::RunOutcome run_until(double t_seconds) override;
    const std::vector<std::string>& can_ports() const override;
    void can_send(size_t port, const helpers::CanFrame& frame) override;
    void set_can_sink(size_t port, std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink) override;
    uint32_t can_bitrate(size_t port) const override;
    void register_methods(agent_control::Dispatcher& dispatcher, const common::ServerHooks& hooks) override;
    nlohmann::json info() const override;

    nlohmann::json status();
    nlohmann::json inputs();

   private:
    // The outside world on the bus.
    class PortNode final : public common::CanNode {
       public:
        BlackboxServed* owner = nullptr;
        std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink;
        bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t now) override;
    };
    struct Logged {
        uint64_t t;
        common::CanFrame frame;
        bool from_box;
    };
    static constexpr size_t kLogLimit = 200'000;
    static constexpr size_t kSerialLimit = 1 << 20;

    void log(const common::CanFrame& frame, uint64_t now, bool from_box);
    void drain_serial();

    BlackboxOptions options_;
    std::unique_ptr<Blackbox> box_;
    std::unique_ptr<BlackboxTarget> target_;
    std::unique_ptr<common::DebugSession> session_;
    PortNode port_;
    std::deque<Logged> log_;
    uint64_t logged_total_ = 0;
    std::deque<uint8_t> serial_;  // what the box sent, the last kSerialLimit bytes of serial_total_
    uint64_t serial_total_ = 0;
};

}  // namespace sim::blackbox
