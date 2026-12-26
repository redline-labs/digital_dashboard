#include "pdm32/top/target.h"

#include <algorithm>
#include <array>
#include <map>
#include <stdexcept>

#include "common/debug/number.h"
#include "common/time.h"
#include "dbc_parser/decode.h"
#include "pdm32/top/signals.h"

namespace sim::pdm32 {

namespace {

// Which of a row's names `name` is.
template <size_t N>
std::optional<size_t> index_in(const std::array<common::IndexedName, N>& names, const std::string& name) {
    const auto it = std::ranges::find(names, name, &common::IndexedName::view);
    return it == names.end() ? std::nullopt : std::optional(size_t(it - names.begin()));
}

// Everything a snapshot holds: the machine and the world around it.
struct Saved {
    std::any machine;
    Stimulus::State stimulus;
    plant::Harness harness;
    std::map<std::string, ExternalCanNode::Value> signals;
};

}  // namespace

// The firmware's stack begins at $0934; its code is from $1E20.
Pdm32Target::Pdm32Target(Instance& instance)
    : Target(instance.m(), {}, {.stack_top = 0x0934, .code_start = 0x1E20}), in_(instance) {
    set_signals(common::Signals(in_, kSignals));
}

void Pdm32Target::reset() {
    in_.power_on();
}

std::any Pdm32Target::snapshot() {
    return Saved{Target::snapshot(), in_.stimulus->state(), in_.harness, in_.can_node.signals};
}

void Pdm32Target::restore(const std::any& snapshot) {
    const auto& saved = std::any_cast<const Saved&>(snapshot);
    Target::restore(saved.machine);
    in_.stimulus->restore(saved.stimulus);
    in_.harness = saved.harness;
    in_.can_node.signals = saved.signals;
}

std::optional<double> Pdm32Target::read_device_name(const std::string& name, std::string& error) {
    const bool age = name.starts_with("can_age:");
    if (!age && !name.starts_with("can:")) {
        return Target::read_device_name(name, error);
    }
    const std::string signal = name.substr(name.find(':') + 1);
    const auto it = in_.can_node.signals.find(signal);
    if (it == in_.can_node.signals.end()) {
        error = name + ": not received yet" +
                (dbc_parser::findMessageWithSignal(in_.dbc, signal) ? "" : " (and not in the DBC)");
        return std::nullopt;
    }
    return age ? common::to_seconds(m_.now() - it->second.t, m_.hz()) : it->second.value;
}

std::optional<std::string> Pdm32Target::write_device_name(const std::string& name, const nlohmann::json& value) {
    if (value.is_string()) {
        if (const auto output = index_in(kLoadNames, name)) {
            try {
                in_.harness.loads[*output] = plant::parse_load(value.get<std::string>());
            } catch (const std::runtime_error& e) {
                return std::string(e.what());
            }
            in_.stimulus->apply();
            return "";
        }
        if (const auto input = index_in(kInputNames, name)) {
            if (value == "open") {
                in_.harness.inputs[*input].open = true;
                in_.stimulus->apply();
                return "";
            }
            if (!common::parse_number(value)) {
                return name + ": volts, or \"open\"";
            }
        }
    }
    return Target::write_device_name(name, value);
}

}  // namespace sim::pdm32
