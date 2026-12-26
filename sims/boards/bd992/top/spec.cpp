#include "bd992/top/spec.h"

#include <stdexcept>
#include <string>
#include <utility>

namespace sim::bd992 {

namespace {

// Before the board is made: asking wrongly must not write a flash file first.
std::vector<host::net::Forward> forwards_of(const common::BoardSettings& settings) {
    if (settings.value("timg").empty() && settings.value("flash").empty()) {
        throw common::SettingsError("no timg: --timg, or timg: in the serve config");
    }
    auto forwards = host::net::parse_forwards(settings.value("forward"));
    if (!forwards) {
        throw common::SettingsError("forward: not host:device port pairs, comma-separated");
    }
    return *std::move(forwards);
}

}  // namespace

Bd992Board::Bd992Board(const common::BoardSettings& settings)
    : flash_file_(settings.value("flash")),
      forwards_(forwards_of(settings)),
      board_(std::make_unique<bd992::Board>(BoardConfig{.engine = settings.engine().value_or(common::Engine::Jit)})),
      target_(*board_, common::load_symbols(settings.symbol_files())),
      forwarder_(gateway_, forwards_) {
    if (flash_file_.empty()) {
        board_->install_file(settings.value("timg"));
    } else {
        board_->open_flash_file(flash_file_, settings.value("timg"));
    }
    for (size_t port = 0; port < kSerialPorts.size(); port++) {
        auto& uart_sends = port < 2 ? board_->soc.uart[1 - port]->on_transmit : pl_uart(port)->on_transmit;
        uart_sends = [this, port](uint8_t byte) {
            sent_[port].push_back(byte);
            console_.put(std::string(kSerialPorts[port]), byte);
        };
    }
    // the MAC's cable goes to a gateway that leases it an address
    auto& mac = *board_->soc.gem[0];
    const auto link = std::make_shared<host::net::Link>(
        gateway_, board_->soc.machine, [&mac](std::span<const uint8_t> frame) { return mac.receive(frame); });
    board_->soc.machine.add(link);  // which keeps it as long as there is a MAC
    mac.on_transmit = [to = link.get()](std::span<const uint8_t> frame) { to->from_mac(frame); };

    const zynq7000::boot::Plan plan = board_->power_on();
    if (plan.error != zynq7000::boot::Error::None) {
        throw std::runtime_error("the BootROM refused the flash: " +
                                 std::string(zynq7000::boot::describe(plan.error)));
    }
}

common::Engine Bd992Board::engine() const {
    return board_->soc.machine.cfg.engine;
}

void Bd992Board::add_timed(std::shared_ptr<common::Timed> device) {
    board_->soc.machine.add(std::move(device));
}

common::CanBus& Bd992Board::can_bus(size_t port) {
    return board_->soc.can_bus[port];
}

common::CanStatus Bd992Board::can_status(size_t port) const {
    const auto& can = *board_->soc.can[port];
    return {can.bit_rate(), can.frames_sent(), can.frames_received()};
}

peripherals::Ns16550* Bd992Board::pl_uart(size_t port) const {
    return board_->pl_uart[port - 2].get();
}

std::vector<uint8_t> Bd992Board::take_serial(size_t port) {
    return std::exchange(sent_[port], {});
}

void Bd992Board::send_serial(size_t port, std::span<const uint8_t> data) {
    const std::vector<uint8_t> bytes(data.begin(), data.end());
    if (port < 2) {
        board_->soc.uart[1 - port]->receive(bytes);
    } else {
        pl_uart(port)->receive(bytes);
    }
}

void Bd992Board::after_run() {
    forwarder_.poll(target_.seconds());
}

nlohmann::json Bd992Board::status() const {
    nlohmann::json cores = nlohmann::json::array();
    for (unsigned c = 0; c < zynq7000::kCores; ++c) {
        const auto& core = board_->soc.machine.core(c);
        cores.push_back({{"pc", core.state.pc},
                         {"where", target_.where(core.state.pc)},
                         {"cpsr", core.state.cpsr},
                         {"waiting", core.waiting}});
    }
    return nlohmann::json{{"cores", cores},
                          {"selected_core", target_.selected()},
                          {"pl_configured", board_->soc.devcfg->pl_configured()},
                          {"ethernet", ethernet_status()},
                          {"flash", {{"file", flash_file_}, {"error", board_->flash_file_error()}}}};
}

nlohmann::json Bd992Board::ethernet_status() const {
    nlohmann::json forwards = nlohmann::json::array();
    const std::vector<uint16_t> bound = forwarder_.bound_ports();
    for (size_t k = 0; k < bound.size(); ++k) {
        forwards.push_back({{"host_port", bound[k]}, {"device_port", forwards_[k].device_port}});
    }
    const auto& gem = *board_->soc.gem[0];
    const auto& c = gateway_.counts();
    return nlohmann::json{{"sent", gem.frames_sent()},
                          {"received", gem.frames_received()},
                          {"dropped", gem.frames_dropped()},
                          {"leased", gateway_.leased()},
                          {"address", "10.0.2.15"},
                          {"forwards", forwards},
                          {"connections", forwarder_.open_connections()},
                          {"established", gateway_.established()},
                          {"gateway", {{"offers", c.offers}, {"acks", c.acks}, {"malformed", c.malformed},
                                       {"ignored", c.ignored}, {"resets", c.resets}}}};
}

}  // namespace sim::bd992
