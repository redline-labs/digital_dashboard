#include "pdm32/top/spec.h"

#include <cmath>
#include <string>

#include "common/time.h"
#include "pdm32/top/scenario.h"

namespace sim::pdm32 {

namespace {

using json = nlohmann::json;
using common::ControlError;
using common::ControlErrorReason;

// The low bits of an output's status byte in words.
std::string describe_output_status(uint8_t status) {
    constexpr std::array<const char*, 4> kWords{"on", "fault", "overcurrent", "retries done"};
    std::string out;
    for (size_t bit = 0; bit < kWords.size(); bit++) {
        if (((status >> bit) & 1) != 0) {
            out += (out.empty() ? "" : ", ") + std::string(kWords[bit]);
        }
    }
    return out.empty() ? "off" : out;
}

const char* cpu_mode(hc08::CpuMode mode) {
    switch (mode) {
        case hc08::CpuMode::Run: return "run";
        case hc08::CpuMode::Wait: return "wait";
        case hc08::CpuMode::Stop: return "stop";
        case hc08::CpuMode::Held: return "monitor";
    }
    return "?";
}

std::unique_ptr<Instance> make_instance(const common::BoardSettings& settings) {
    Scenario scenario;
    scenario.path = "<none>";
    const std::string path = settings.value("scenario");
    if (!path.empty()) {
        scenario = load_scenario(path);
    }
    InstanceConfig config = instance_config_for(scenario, settings.value("firmware"));
    config.engine = settings.engine().value_or(config.engine);
    auto instance = std::make_unique<Instance>(std::move(config));
    instance->symbols.merge(common::load_symbols(settings.symbol_files()));
    if (!path.empty()) {
        prepare_scenario(*instance, scenario);
    }
    return instance;
}

}  // namespace

Pdm32Simulated::Pdm32Simulated(const common::BoardSettings& settings) : instance_(make_instance(settings)) {
}

common::Engine Pdm32Simulated::engine() const {
    return instance_->m().cfg.engine;
}

void Pdm32Simulated::add_timed(std::shared_ptr<common::Timed> device) {
    instance_->m().add(std::move(device));
}

common::CanBus& Pdm32Simulated::can_bus(size_t) {
    return instance_->board.can;
}

common::CanStatus Pdm32Simulated::can_status(size_t) const {
    const auto& can = *instance_->board.soc.mscan;
    return {can.bit_rate(), can.frames_sent(), can.frames_received()};
}

json Pdm32Simulated::status() const {
    hc08::Machine& m = instance_->m();
    const auto& soc = instance_->board.soc;
    const uint8_t run_mode = m.mem.bytes[0x02FA];
    constexpr std::array<const char*, 4> kRunModes{"normal", "error (no valid config/cal)", "factory test", "sleep"};
    return json{{"cpu_mode", cpu_mode(m.mode())},
                {"firmware_run_mode", run_mode},
                {"firmware_run_mode_name", run_mode < kRunModes.size() ? kRunModes[run_mode] : "?"},
                {"cycles", m.cpu.cycles},
                {"bus_hz", m.bus_hz()},
                {"resets", m.reset_count()},
                {"can_frames_sent", soc.mscan->frames_sent()},
                {"can_frames_received", soc.mscan->frames_received()},
                {"battery_v", instance_->board.battery()},
                {"flash_bytes_programmed", soc.flash->bytes_programmed()},
                {"flash_erases", soc.flash->erases()}};
}

json Pdm32Simulated::outputs() const {
    json out = json::array();
    const Pdm32Board& board = instance_->board;
    for (size_t k = 0; k < Pdm32Board::kOutputs; k++) {
        const HiSideSwitch& sw = board.output(k);
        const uint8_t status = instance_->m().mem.bytes[kOutputStatusBytes + k];
        const double load = board.load(k);
        out.push_back({{"output", k + 1},
                       {"pin", board.gate(k) ? 1 : 0},
                       {"v", sw.output_voltage()},
                       {"i", sw.current()},
                       {"tj", sw.junction_temperature()},
                       {"thermal_shutdown", sw.thermal_shutdown()},
                       {"load", std::isinf(load) ? json("open") : json(load)},
                       {"load_model", instance_->harness.loads[k].describe()},
                       {"status", status},
                       {"status_text", describe_output_status(status)}});
    }
    return out;
}

json Pdm32Simulated::inputs() const {
    json out = json::array();
    for (size_t k = 0; k < Pdm32Board::kInputs; k++) {
        out.push_back({{"input", k + 1},
                       {"v", instance_->board.input_voltage(k)},
                       {"open", instance_->board.input_open(k)},
                       {"raw", instance_->m().mem.bytes[kInputRawBytes + k]}});
    }
    return out;
}

namespace {
const json& required(const json& params, const std::string& name) {
    if (!params.contains(name)) {
        throw ControlError(ControlErrorReason::BadParams, "missing parameter '" + name + "'");
    }
    return params.at(name);
}
}  // namespace

json Pdm32Simulated::set(const std::string& name, const json& value) {
    const std::string error = target().write_device_name(name, value).value_or(name + ": there is none");
    if (!error.empty()) {
        throw ControlError(ControlErrorReason::BadParams, error);
    }
    return json{{"ok", true}, {"name", name}};
}

void Pdm32Simulated::add_methods(common::ControlMethods& methods) {
    using agent_control::MethodKind;
    methods.add("outputs", "every output: pin, volts, amps, junction temp, load, firmware status",
                [this](const json&) { return outputs(); }, MethodKind::kReadOnly);
    methods.add("inputs", "every input: connector volts, open, the firmware's raw reading",
                [this](const json&) { return inputs(); }, MethodKind::kReadOnly);
    methods.add("pins", "the connector: battery, inputs and outputs",
                [this](const json&) {
                    return json{{"battery_v", instance_->board.battery()}, {"inputs", inputs()}, {"outputs", outputs()}};
                },
                MethodKind::kReadOnly);
    methods.add("input.set", "{input: 1-23, volts: number | \"open\"}", [this](const json& p) {
        return set("in[" + std::to_string(common::param_unsigned(p, "input")) + "].v", required(p, "volts"));
    });
    methods.add("load.set", "{output: 1-32, load: \"open\" | \"short\" | \"lamp:<hot ohms>\" | ohms}",
                [this](const json& p) {
                    return set("out[" + std::to_string(common::param_unsigned(p, "output")) + "].load",
                               required(p, "load"));
                });
    methods.add("battery.set", "{volts}",
                [this](const json& p) { return set("battery", json(common::param_real(p, "volts"))); });
    methods.add("signals", "{filter?}: the latest decoded DBC signals from the PDM's stream, with their age",
                [this](const json& p) {
                    const std::string filter = common::optional_string(p, "filter").value_or("");
                    const hc08::Machine& m = instance_->m();
                    json out = json::object();
                    for (const auto& [name, v] : instance_->can_node.signals) {
                        if (name.find(filter) != std::string::npos) {
                            out[name] = {{"value", v.value},
                                         {"age_s", common::to_seconds(m.now() - v.t, m.cfg.tick_hz)}};
                        }
                    }
                    return out;
                },
                MethodKind::kReadOnly);
}

}  // namespace sim::pdm32
