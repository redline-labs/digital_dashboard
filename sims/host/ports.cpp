#include "host/ports.h"

#include <algorithm>
#include <span>

#include <spdlog/spdlog.h>

#include "common/time.h"
#include "helpers/hex.h"

namespace sim::common {

namespace {

CanFrame frame_param(const json& p) {
    CanFrame f{};
    f.id = uint32_t(std::min<uint64_t>(param_unsigned(p, "id"), UINT32_MAX));
    f.isExtended = p.value("extended", f.id > 0x7FF);
    if (f.id > (f.isExtended ? 0x1FFFFFFFu : 0x7FFu)) {
        throw ControlError(ControlErrorReason::BadParams, "id: does not fit the identifier");
    }
    const auto data = helpers::fromHex(optional_string(p, "data").value_or(""));
    if (!data || data->size() > 8) {
        throw ControlError(ControlErrorReason::BadParams, "data: up to 8 bytes as hex");
    }
    f.len = uint8_t(data->size());
    std::ranges::copy(*data, f.data.begin());
    return f;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- CAN

void CanPorts::add(std::string name, CanBus& bus) {
    nodes_.push_back(std::make_unique<Node>(*this, nodes_.size(), bus));
    names_.push_back(std::move(name));
    bus.attach(*nodes_.back());
}

bool CanPorts::Node::receive(const CanFrame& frame, const CanNode&, uint64_t now) {
    owner.log(index, frame, now, true);
    if (sink) {
        // in two parts: ticks times a million would not fit after some days
        sink(frame, now / owner.hz_ * 1'000'000 + now % owner.hz_ * 1'000'000 / owner.hz_);
    }
    return true;
}

void CanPorts::log(size_t port, const CanFrame& frame, uint64_t now, bool from_device) {
    log_.push_back({now, port, frame, from_device});
    logged_total_++;
    if (log_.size() > kLogLimit) {
        log_.pop_front();
    }
}

void CanPorts::send(size_t port, const CanFrame& frame, uint64_t now) {
    if (port < nodes_.size()) {
        log(port, frame, now, false);
        nodes_[port]->bus.send(*nodes_[port], frame, now);
    }
}

void CanPorts::set_sink(size_t port, Sink sink) {
    if (port < nodes_.size()) {
        nodes_[port]->sink = std::move(sink);
    }
}

size_t CanPorts::port_named(const std::string& name) const {
    const auto it = std::ranges::find(names_, name);
    if (it == names_.end()) {
        std::string known;
        for (const std::string& n : names_) {
            known += (known.empty() ? "" : ", ") + n;
        }
        throw ControlError(ControlErrorReason::BadParams, "port: one of " + known);
    }
    return size_t(it - names_.begin());
}

json CanPorts::received(const json& p) const {
    const uint64_t since = optional_unsigned(p, "since").value_or(0);
    const uint64_t limit = optional_unsigned(p, "limit").value_or(100);
    const auto id = optional_unsigned(p, "id");
    const auto port_name = optional_string(p, "port");
    const auto port = port_name ? std::optional(port_named(*port_name)) : std::nullopt;
    json frames = json::array();
    uint64_t index = logged_total_ - log_.size();
    for (const Logged& l : log_) {
        const uint64_t at = index++;
        if (at < since || (id && l.frame.id != *id) || (port && l.port != *port)) {
            continue;
        }
        if (frames.size() >= limit) {
            break;
        }
        const std::span<const uint8_t> data(l.frame.data.data(), classic_payload_bytes(l.frame));
        frames.push_back(json{{"index", at},
                              {"t", to_seconds(l.t, hz_)},
                              {"port", names_[l.port]},
                              {"from_device", l.from_device},
                              {"id", l.frame.id},
                              {"extended", l.frame.isExtended},
                              {"data", helpers::toHex(data, {}, helpers::HexCase::kUpper)}});
    }
    return json{{"next", logged_total_}, {"frames", frames}};
}

void CanPorts::add_methods(ControlMethods& methods, std::function<uint64_t()> now) {
    if (names_.empty()) {
        return;
    }
    methods.add("can.send", "{id, data: hex string, extended?, port=" + names_[0] + "}: a frame to the device",
                [this, clock = std::move(now)](const json& p) {
                    const size_t port = port_named(optional_string(p, "port").value_or(names_[0]));
                    send(port, frame_param(p), clock());
                    return json{{"ok", true}};
                });
    methods.add("can.recv",
                "{since=0, limit=100, id?, port?}: logged frames (port, from_device, t, id, data) with their index",
                [this](const json& p) { return received(p); }, agent_control::MethodKind::kReadOnly);
}

// ---------------------------------------------------------------------------------------------- serial

void ByteLog::push(uint8_t byte) {
    bytes_.push_back(byte);
    total_++;
    if (bytes_.size() > limit_) {
        bytes_.pop_front();
    }
}

std::vector<uint8_t> ByteLog::since(uint64_t position) const {
    const uint64_t first = total_ - bytes_.size();
    const uint64_t from = std::clamp(position, first, total_);
    return {bytes_.begin() + std::ptrdiff_t(from - first), bytes_.end()};
}

// ---------------------------------------------------------------------------------------------- the console

void Console::put(const std::string& port, uint8_t byte) {
    std::string& line = open_[port];
    if (byte >= 0x20 && byte < 0x7F) {
        line += char(byte);
    }
    if ((byte != '\n' || line.empty()) && line.size() < kLineLimit) {
        return;
    }
    lines_.push_back(port.empty() ? line : port + ": " + line);
    line.clear();
    SPDLOG_INFO("[{}] {}", device_, lines_.back());
    if (lines_.size() > kLines) {
        lines_.pop_front();
    }
}

std::vector<std::string> Console::last(size_t lines) const {
    return {lines_.end() - std::ptrdiff_t(std::min(lines, lines_.size())), lines_.end()};
}

}  // namespace sim::common
