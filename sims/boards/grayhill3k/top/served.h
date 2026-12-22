// The simulated keypad as host/server.h serves it: the board, its debug target and session (host/debug), one CAN port on
// can0 by default, and the agent methods for what a hand and an eye do with a keypad.
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "grayhill3k/board/keypad.h"
#include "grayhill3k/top/target.h"
#include "host/debug/session.h"
#include "host/serve_config.h"
#include "host/served_board.h"

namespace sim::grayhill3k {

const common::ServeSchema& serve_schema();

struct KeypadOptions {
    std::string flash;                 // a raw image
    std::string eeprom;                // likewise; empty: erased
    std::string variant = "15";
    std::vector<std::string> symbols;  // ELF files or JSON tables
    avr::Engine engine = avr::kDefaultEngine;
    bool allow_write = false;  // agents may write memory and registers
};

// The board with its images in, powered on. Throws std::runtime_error or std::invalid_argument saying what is wrong.
std::unique_ptr<Keypad> make_keypad(const KeypadOptions& options);

class KeypadServed final : public common::ServedBoard {
   public:
    explicit KeypadServed(KeypadOptions options);

    Keypad& keypad() {
        return *keypad_;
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
    nlohmann::json leds() const;
    nlohmann::json keys() const;

   private:
    // The outside world on the bus.
    class PortNode final : public common::CanNode {
       public:
        KeypadServed* owner = nullptr;
        std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink;
        bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t now) override;
    };
    struct Logged {
        uint64_t t;
        common::CanFrame frame;
        bool from_keypad;
    };
    static constexpr size_t kLogLimit = 200'000;

    // A key let go of by itself: key.press.
    class Release final : public common::Timed {
       public:
        explicit Release(Panel& panel) : Timed("board.finger", common::Timing::Input), panel_(panel) {
        }
        void at(size_t key, uint64_t tick) {
            due_.at(key) = tick;
        }
        uint64_t next_event() const override;
        void sync(uint64_t now) override;
        void save(std::vector<uint8_t>& out) const override;
        void load(const uint8_t*& in) override;

       private:
        static constexpr std::array<uint64_t, kMaxKeys> kNothing = [] {
            std::array<uint64_t, kMaxKeys> out{};
            out.fill(kNever);
            return out;
        }();
        Panel& panel_;
        std::array<uint64_t, kMaxKeys> due_ = kNothing;
    };

    void log(const common::CanFrame& frame, uint64_t now, bool from_keypad);
    size_t key_param(const nlohmann::json& params) const;

    KeypadOptions options_;
    std::unique_ptr<Keypad> keypad_;
    std::shared_ptr<Release> release_;
    std::unique_ptr<KeypadTarget> target_;
    std::unique_ptr<common::DebugSession> session_;
    PortNode port_;
    std::deque<Logged> log_;
    uint64_t logged_total_ = 0;
};

}  // namespace sim::grayhill3k
