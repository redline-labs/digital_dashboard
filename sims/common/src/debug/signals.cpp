#include "common/debug/signals.h"

#include <algorithm>

#include <spdlog/fmt/fmt.h>

#include "common/debug/number.h"

namespace sim::common {

const Signals::Entry* Signals::find(std::string_view name) const {
    const auto it = std::ranges::find_if(entries_, [&](const Entry& e) { return e.info.name == name; });
    return it == entries_.end() ? nullptr : &*it;
}

std::optional<double> Signals::read(std::string_view name) const {
    const Entry* const entry = find(name);
    return entry != nullptr ? std::optional(entry->read()) : std::nullopt;
}

std::optional<std::string> Signals::write(std::string_view name, const nlohmann::json& value) const {
    const Entry* const entry = find(name);
    if (entry == nullptr) {
        return std::nullopt;
    }
    if (!entry->write) {
        return fmt::format("{}: can only be read", name);
    }
    const auto number = parse_number(value);
    if (!number) {
        return fmt::format("{}: a number", name);
    }
    const double v = *number;
    if (!(v >= entry->info.low && v <= entry->info.high)) {
        return fmt::format("{}: {} to {}{}{}", name, entry->info.low, entry->info.high,
                           entry->info.unit.empty() ? "" : " ", entry->info.unit);
    }
    const std::string error = entry->write(v);
    return error.empty() ? error : fmt::format("{}: {}", name, error);
}

nlohmann::json Signals::inputs() const {
    nlohmann::json out = nlohmann::json::object();
    for (const Entry& e : entries_) {
        if (e.info.settable) {
            out[std::string(e.info.name)] = e.read();
        }
    }
    return out;
}

nlohmann::json Signals::list() const {
    nlohmann::json out = nlohmann::json::array();
    for (const Entry& e : entries_) {
        nlohmann::json signal = to_json(e.info);
        signal["value"] = e.read();
        out.push_back(std::move(signal));
    }
    return out;
}

nlohmann::json to_json(const SignalInfo& info) {
    nlohmann::json out{{"name", info.name}, {"unit", info.unit}, {"settable", info.settable}};
    if (info.settable) {
        out["low"] = info.low;
        out["high"] = info.high;
    }
    return out;
}

}  // namespace sim::common
