// The BD992 to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to make one.
//
// Its Ethernet reaches the host through a gateway that leases it 10.0.2.15, and `forward` names the host ports that
// lead to it ("5017:5017"). The serial ports are agent methods, not topics: what a real receiver's serial ports look
// like on the bus is not settled.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "bd992/board/bd992.h"
#include "bd992/board/signals.h"
#include "bd992/top/target.h"
#include "host/board.h"
#include "net/forwarder.h"
#include "net/gateway.h"
#include "net/link.h"

namespace sim::bd992 {

// uart1 first: it is the receiver's own port, and so the one meant when none is named.
inline constexpr auto kSerialPorts =
    std::to_array<std::string_view>({"uart1", "uart0", "pl.uart0", "pl.uart1", "pl.uart2"});
static_assert(kSerialPorts.size() == 2 + kPlUarts);

class Bd992Board final : public common::Board {
   public:
    explicit Bd992Board(const common::BoardSettings& settings);

    bd992::Board& bd992() {
        return *board_;
    }

    common::DebugTarget& target() override {
        return target_;
    }
    common::Engine engine() const override;
    void add_timed(std::shared_ptr<common::Timed> device) override;
    common::CanBus& can_bus(size_t port) override;
    common::CanStatus can_status(size_t port) const override;
    std::vector<uint8_t> take_serial(size_t port) override;
    void send_serial(size_t port, std::span<const uint8_t> bytes) override;
    const common::Console* console() const override {
        return &console_;
    }
    void after_run() override;
    nlohmann::json status() const override;

   private:
    peripherals::Ns16550* pl_uart(size_t port) const;
    nlohmann::json ethernet_status() const;

    std::string flash_file_;
    std::vector<host::net::Forward> forwards_;
    host::net::Gateway gateway_;  // before the board: the link in the board's schedule refers to it
    common::Console console_{"bd992"};
    std::array<std::vector<uint8_t>, kSerialPorts.size()> sent_;  // by the receiver, not yet taken
    std::unique_ptr<bd992::Board> board_;
    Bd992Target target_;
    host::net::Forwarder forwarder_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"timg", "The firmware (.timg); needed unless the file --flash names exists"},
    {"flash", "Keep the flash in FILE: created from the .timg, or loaded with the .timg installed over it"},
    {"forward", "Host ports to the receiver's Ethernet ports, host:device comma-separated (e.g. 5017:5017)"},
});
inline constexpr auto kCanPorts = std::to_array<common::BoardCanPort>({{"CAN1", "can0"}, {"CAN2", ""}});
static_assert(kCanPorts.size() == kCanPortCount);
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = "bd992",
    .summary = "A Trimble BD992 GNSS receiver running a .timg kept outside the tree",
    .options = kOptions,
    .can = kCanPorts,
    .serial = kSerialPorts,
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<Bd992Board>(settings);
    },
    .notes =
        "Two cores: registers and step follow the selected one, which is the one that stopped; write core to change it. "
        "console has what the serial ports printed. A blank unit's CAN pins are a serial port's: once the application runs "
        "(about 6 s simulated), serial.send {port: pl.uart0, data: 0200480300FE014A03}, the receiver's DCOL mux-select, "
        "answered 06, moves them to CAN, and it claims J1939 address 0xDA at 250 kbit/s.",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::bd992
