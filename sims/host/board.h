// What a simulated board gives the host, and the host makes the rest from: a constexpr BoardSpec with everything that is
// known without building it, and a Board, the thing itself, powered on. Neither knows of zenoh, a socket or a command
// line: HostedBoard (hosted_board.h) puts the shared agent methods on a Board, and board_verbs.h makes `sim serve` and
// `sim run` of a BoardSpec.
//
// To add a board: its Board, its table of signals, its BoardSpec, and a row in app/boards.h.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "common/can_bus.h"
#include "common/engine.h"
#include "common/signal.h"
#include "common/timed.h"
#include "host/control.h"
#include "common/debug/symbols.h"
#include "common/debug/target.h"
#include "host/ports.h"

namespace sim::common {

// One setting: --key on the command line, and the same key in a serve config.
struct BoardOption {
    std::string_view key;
    std::string_view help;
    bool required = false;
    std::string_view fallback{};  // its value when it is not given
};

struct BoardCanPort {
    std::string_view name;  // "CAN", "CAN1"
    std::string_view bus;   // where it goes by default ("can0"); empty: nowhere
};

// What the user asked for, by key: the board's own options, and the two every board has, engine and symbols.
struct BoardSettings {
    std::map<std::string, std::string> values;
    bool allow_write = false;  // agents may write memory and registers

    std::string value(const std::string& key) const {
        const auto it = values.find(key);
        return it == values.end() ? std::string() : it->second;
    }
    std::optional<Engine> engine() const {
        return parse_engine(value("engine"));
    }
    std::vector<std::string> symbol_files() const {
        return split_paths(value("symbols"));
    }
};

// The settings do not make a board: the user asked wrongly, rather than something failing.
struct SettingsError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct CanStatus {
    uint32_t bit_rate = 0;  // 0 until the firmware sets one
    uint64_t sent = 0;
    uint64_t received = 0;
    std::optional<uint64_t> missed{};  // if the controller counts them
};

class Board {
   public:
    virtual ~Board() = default;

    // The CPU to the debugger. reset() on it is a power-on of the whole board.
    virtual DebugTarget& target() = 0;
    virtual Engine engine() const = 0;
    virtual void add_timed(std::shared_ptr<Timed> device) = 0;

    // The ports are numbered as in the BoardSpec.
    virtual CanBus& can_bus(size_t port) = 0;
    virtual CanStatus can_status(size_t port) const = 0;
    // What a serial port sent since the last call, and bytes to it.
    virtual std::vector<uint8_t> take_serial(size_t port) {
        (void)port;
        return {};
    }
    virtual void send_serial(size_t port, std::span<const uint8_t> bytes) {
        (void)port;
        (void)bytes;
    }

    // Its text, if it prints any: `console` answers with it.
    virtual const Console* console() const {
        return nullptr;
    }
    // After every slice of time: work that belongs to the host's side (an Ethernet cable).
    virtual void after_run() {
    }

    // What `status` says beside what it says of every board.
    virtual nlohmann::json status() const {
        return nlohmann::json::object();
    }
    // The agent methods only this board has.
    virtual void add_methods(ControlMethods& methods) {
        (void)methods;
    }
    // The run is over: write what the user wanted kept. Throws std::runtime_error.
    virtual void finish() {
    }
};

struct BoardSpec {
    std::string_view name;     // "blackbox": `sim serve blackbox`; the app is blackbox_sim
    std::string_view summary;  // one line, no full stop
    std::span<const BoardOption> options;  // the first is what `sim run BOARD` also takes without its key
    std::span<const BoardCanPort> can;
    std::span<const std::string_view> serial;  // the ports' names
    std::span<const SignalInfo> signals;
    // The board with its images in, powered on. Throws SettingsError, or std::runtime_error saying what failed.
    std::unique_ptr<Board> (*make)(const BoardSettings& settings);
    // For whoever drives it, an agent above all: what its options, signals and methods do not say of themselves.
    std::string_view notes{};

    std::string app() const {
        return std::string(name) + "_sim";
    }
};

// Options and ports named once each, none of the keys the host has its own use for, and a way to make it.
constexpr bool board_is_sound(const BoardSpec& spec) {
    constexpr std::string_view kTaken[] = {"config", "stepped", "allow-write", "mcp",        "engine", "symbols", "can",
                                           "seconds", "profile", "candump-in",  "debug", "json", "connect", "mode", "help"};
    const auto once = [](const auto& all, auto key_of) {
        for (size_t k = 0; k < all.size(); k++) {
            for (size_t other = 0; other < k; other++) {
                if (key_of(all[k]) == key_of(all[other])) {
                    return false;
                }
            }
            if (key_of(all[k]).empty()) {
                return false;
            }
        }
        return true;
    };
    for (const BoardOption& option : spec.options) {
        for (const std::string_view taken : kTaken) {
            if (option.key == taken) {
                return false;
            }
        }
        if (option.required && !option.fallback.empty()) {
            return false;
        }
    }
    return !spec.name.empty() && !spec.summary.empty() && spec.make != nullptr && !spec.options.empty() &&
           once(spec.options, [](const BoardOption& o) { return o.key; }) &&
           once(spec.can, [](const BoardCanPort& p) { return p.name; }) &&
           once(spec.serial, [](std::string_view name) { return name; });
}

// The settings with what was not given at its default.
BoardSettings with_defaults(const BoardSpec& spec, BoardSettings settings);

// The board, once its settings are seen to be complete, with the firmware's C loaded if a symbol file has it. Throws as
// BoardSpec::make does.
std::unique_ptr<Board> make_board(const BoardSpec& spec, const BoardSettings& settings);

// The symbols of every file, for a board's DebugTarget. Throws std::runtime_error.
Symbols load_symbols(const std::vector<std::string>& paths);

// The spec as `sim list --json` has it.
nlohmann::json to_json(const BoardSpec& spec);

}  // namespace sim::common
