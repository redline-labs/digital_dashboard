// A board's signal table (common/signal.h) bound to the board: read and set by name, with the range checked here.
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "common/signal.h"

namespace sim::common {

class Signals {
   public:
    Signals() = default;
    // `device` must outlive this.
    template <class Device, size_t N>
    Signals(Device& device, const std::array<Signal<Device>, N>& table) {
        for (const Signal<Device>& s : table) {
            if (s.present != nullptr && !s.present(device, s.which)) {
                continue;
            }
            Entry entry{s.info(), [&device, s] { return s.read(device, s.which); }, {}};
            if (s.write != nullptr) {
                entry.write = [&device, s](double value) { return s.write(device, s.which, value); };
            }
            entries_.push_back(std::move(entry));
        }
    }

    // Nothing if there is no such signal.
    std::optional<double> read(std::string_view name) const;
    // The value as any number is given (host/control.h parse_number). "" when done, else what is
    // wrong; nothing if there is no such signal.
    std::optional<std::string> write(std::string_view name, const nlohmann::json& value) const;

    // {name: value} of those that can be set
    nlohmann::json inputs() const;
    // [{name, unit, value, settable, low, high}]
    nlohmann::json list() const;

   private:
    struct Entry {
        SignalInfo info;
        std::function<double()> read;
        std::function<std::string(double)> write;
    };
    const Entry* find(std::string_view name) const;

    std::vector<Entry> entries_;
};

// {name, unit, settable, low, high}, the last two of a settable one
nlohmann::json to_json(const SignalInfo& info);

}  // namespace sim::common
