// A Board (board.h) as the serve loop runs it: the debugger's session, the CAN and serial ports with their logs, and the
// agent methods every board has.
//
//   status                 time, pc, engine, each CAN port's counters, and the board's own
//   io                     every named signal with its value, unit and range (`read` and `set` take the names)
//   can.send, can.recv     host/ports.h
//   serial, serial.send    if it has a serial port
//   console                if it prints text
//
// beside the debugger's (host/debug/methods.h) and the board's own.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "host/board.h"
#include "host/debug/session.h"
#include "host/ports.h"
#include "host/serve_config.h"
#include "host/served_board.h"

namespace sim::common {

// What the board's serve config may contain.
ServeSchema serve_schema(const BoardSpec& spec);

class HostedBoard final : public ServedBoard {
   public:
    // Throws as make_board does. `spec` must outlive this.
    HostedBoard(const BoardSpec& spec, BoardSettings settings);

    Board& board() {
        return *board_;
    }
    DebugSession& debug() {
        return session_;
    }

    double seconds() const override;
    RunOutcome run_until(double t_seconds) override;
    const std::vector<std::string>& can_ports() const override;
    void can_send(size_t port, const helpers::CanFrame& frame) override;
    void set_can_sink(size_t port, std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink) override;
    uint32_t can_bitrate(size_t port) const override;
    void register_methods(agent_control::Dispatcher& dispatcher, const ServerHooks& hooks) override;
    nlohmann::json info() const override;

    nlohmann::json status();

   private:
    void drain_serial();
    size_t serial_port(const json& params) const;
    void add_serial_methods(ControlMethods& methods);

    const BoardSpec& spec_;
    BoardSettings settings_;
    std::unique_ptr<Board> board_;
    DebugSession session_;
    CanPorts can_;
    std::vector<ByteLog> serial_;
};

}  // namespace sim::common
