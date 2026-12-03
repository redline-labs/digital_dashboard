// The simulated BD992 as host/server.h serves it: the board, its debug target and session (host/debug), and what
// `bd992_sim serve`'s config may say: two CAN ports, CAN1 (the PS's CAN 0) on can0 by default and CAN2 (CAN 1) off
// until named; the .timg, the flash file, symbol files and the engine; and `forward`, host ports to the receiver's Ethernet
// ("5017:5017"), which reaches the host through a gateway that leases it 10.0.2.15.
//
// The serial ports are agent methods (serial, serial.send, console), not topics: what a real receiver's serial
// ports look like on the bus is not settled.
#pragma once

#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bd992/board/bd992.h"
#include "bd992/top/target.h"
#include "host/debug/session.h"
#include "host/serve_config.h"
#include "net/forwarder.h"
#include "net/gateway.h"
#include "net/link.h"
#include "host/served_board.h"

namespace sim::bd992 {

const common::ServeSchema& bd992_serve_schema();

// "interp"/"interpreter", "block" or "jit"; nullopt otherwise.
std::optional<armv7::Engine> parse_engine(const std::string& name);

struct Bd992Options {
    std::string timg;   // with `flash`, installed over what the file holds; may be empty if the file exists
    std::string flash;  // a file the flash is kept in, or empty for a flash that lasts as long as the process
    std::vector<std::string> symbols;  // JSON tables or ELF files
    armv7::Engine engine = armv7::Engine::Jit;
    bool allow_write = false;          // agents may write memory and registers
    std::vector<host::net::Forward> forwards;  // host ports to the Ethernet's
};

class Bd992Served final : public common::ServedBoard {
   public:
    static constexpr size_t kCanPorts = 2;
    static constexpr size_t kSerialPorts = 2 + kPlUarts;  // uart0, uart1, pl.uart0..2
    static constexpr size_t kSerialLimit = 1 << 20;       // bytes kept per port

    // Installs the .timg and powers on. Throws std::runtime_error when it or a symbol file cannot be read, or the
    // BootROM refuses the flash.
    explicit Bd992Served(Bd992Options options);

    Board& board() {
        return *board_;
    }
    common::DebugSession& debug() {
        return *session_;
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
    static const std::array<std::string, kSerialPorts>& serial_ports();
    // What a serial port has sent: the bytes from `since` (a running count) and the count now.
    std::pair<std::vector<uint8_t>, uint64_t> serial_sent(size_t port, uint64_t since) const;
    void serial_receive(size_t port, const std::vector<uint8_t>& bytes);

   private:
    class Port final : public common::CanNode {
       public:
        Bd992Served* owner = nullptr;
        size_t index = 0;
        std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink;
        bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t now) override {
            owner->log(index, frame, now, true);
            if (sink) {
                sink(frame, uint64_t(double(now) * 1e6 / double(kCoreHz)));
            }
            return true;
        }
    };
    struct Serial {
        std::deque<uint8_t> bytes;
        uint64_t total = 0;
        std::string line;
    };
    struct Logged {
        uint64_t t;
        size_t port;
        common::CanFrame frame;
        bool from_receiver;
    };
    static constexpr size_t kLogLimit = 200'000;

    void log(size_t port, const common::CanFrame& frame, uint64_t now, bool from_receiver);
    void serial_byte(size_t port, uint8_t b);
    nlohmann::json ethernet_status() const;

    Bd992Options options_;
    host::net::Gateway gateway_;  // before the board: the link in the board's schedule refers to it
    std::unique_ptr<Board> board_;
    std::unique_ptr<Bd992Target> target_;
    std::unique_ptr<common::DebugSession> session_;
    host::net::Link* link_ = nullptr;  // owned by the machine
    std::unique_ptr<host::net::Forwarder> forwarder_;
    std::array<Port, kCanPorts> ports_;
    std::array<Serial, kSerialPorts> serial_;
    std::deque<std::string> console_;
    std::deque<Logged> log_;
    uint64_t logged_total_ = 0;
};

}  // namespace sim::bd992
