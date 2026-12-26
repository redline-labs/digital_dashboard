#include "pdm32/top/methods.h"

#include <cmath>
#include <cstdio>
#include <sstream>

#include "helpers/hex.h"
#include "host/debug/methods.h"
#include "pdm32/top/probe.h"

namespace sim::pdm32 {

namespace {

std::string hex_bytes(const uint8_t* data, size_t n) {
    return helpers::toHex(std::span<const uint8_t>(data, n), {}, helpers::HexCase::kUpper);
}

}  // namespace

void register_methods(agent_control::Dispatcher& dispatcher, SimSession& s, common::ServerHooks hooks) {
    common::ControlMethods d(dispatcher);
    Instance& in = s.instance();

    // ------------------------------------------------------------------ the shared debugger (host/debug/methods.h)
    common::DebugMethodsOptions options;
    options.app = "pdm32_sim";
    options.info = [&in] {
        return common::json{{"firmware", in.cfg.firmware_path}, {"engine", hc08::engine_name(in.m().cfg.engine)}};
    };
    options.status = [&s] { return s.status(); };
    options.reset = [&s] { s.reset(); };
    options.allow_write = s.allow_write();
    common::register_debug_methods(dispatcher, s.debug(), hooks, std::move(options));
    d.add("status", "time, pc, CPU and firmware mode, resets, CAN counters", [&s](const common::json&) { return s.status(); });

    // ------------------------------------------------------------------ the connector
    d.add("outputs", "every output: pin, volts, amps, junction temp, load, firmware status",
          [&s](const common::json&) { return s.outputs(); });
    d.add("inputs", "every input: connector volts, open, the firmware's raw reading",
          [&s](const common::json&) { return s.inputs(); });
    d.add("pins", "the connector: battery, inputs and outputs", [&s, &in](const common::json&) {
        return common::json{{"battery_v", in.board.battery()}, {"inputs", s.inputs()}, {"outputs", s.outputs()}};
    });
    const auto setter = [&in, &s](const std::string& name, const common::json& value) {
        const std::string error = set_name(in, name, value, s.allow_write());
        if (!error.empty()) {
            throw common::ControlError(common::ControlErrorReason::BadParams, error);
        }
        return common::json{{"ok", true}, {"name", name}};
    };
    d.add("input.set", "{input: 1-23, volts: number | \"open\"}", [setter](const common::json& p) {
        return setter("in[" + std::to_string(common::param_unsigned(p, "input")) + "].v", p.at("volts"));
    });
    d.add("load.set", "{output: 1-32, load: \"open\" | \"short\" | \"lamp:<hot ohms>\" | ohms}",
          [setter](const common::json& p) {
              if (!p.contains("load")) {
                  throw common::ControlError(common::ControlErrorReason::BadParams, "missing parameter 'load'");
              }
              return setter("out[" + std::to_string(common::param_unsigned(p, "output")) + "].load", p.at("load"));
          });
    d.add("battery.set", "{volts}",
          [setter](const common::json& p) { return setter("battery", common::json(common::param_real(p, "volts"))); });

    // ------------------------------------------------------------------ CAN
    d.add("can.send", "{id, data: hex string, extended?}: a frame to the PDM", [&s](const common::json& p) {
        common::CanFrame f;
        f.id = uint32_t(common::param_unsigned(p, "id"));
        f.isExtended = p.value("extended", f.id > 0x7FF);
        if (f.id > (f.isExtended ? 0x1FFFFFFFu : 0x7FFu)) {
            throw common::ControlError(common::ControlErrorReason::BadParams, "id: does not fit the identifier");
        }
        const auto data = helpers::fromHex(common::optional_string(p, "data").value_or(""));
        if (!data || data->size() > 8) {
            throw common::ControlError(common::ControlErrorReason::BadParams, "data: up to 8 bytes as hex");
        }
        f.len = uint8_t(data->size());
        std::copy(data->begin(), data->end(), f.data.begin());
        s.can_send(f);
        return common::json{{"ok", true}};
    });
    d.add("can.recv", "{since=0, limit=100, id?}: logged frames (from_pdm, t, id, data) with their index",
          [&in](const common::json& p) {
              const uint64_t since = common::optional_unsigned(p, "since").value_or(0);
              const uint64_t limit = common::optional_unsigned(p, "limit").value_or(100);
              const auto id = common::optional_unsigned(p, "id");
              const uint64_t first = in.can_node.logged_total - in.can_node.log.size();
              common::json frames = common::json::array();
              uint64_t index = first;
              for (const auto& l : in.can_node.log) {
                  if (index++ < since) {
                      continue;
                  }
                  if (id && l.frame.id != *id) {
                      continue;
                  }
                  if (frames.size() >= limit) {
                      break;
                  }
                  frames.push_back(common::json{{"index", index - 1},
                                        {"t", double(l.t) / double(in.m().cfg.tick_hz)},
                                        {"from_pdm", l.from_pdm},
                                        {"id", l.frame.id},
                                        {"extended", l.frame.isExtended},
                                        {"data", hex_bytes(l.frame.data.data(), common::classic_payload_bytes(l.frame))}});
              }
              return common::json{{"next", in.can_node.logged_total}, {"frames", frames}};
          });
    d.add("signals", "{filter?}: the latest decoded DBC signals from the PDM's stream, with their age",
          [&in](const common::json& p) {
              const std::string filter = p.value("filter", "");
              common::json out = common::json::object();
              for (const auto& [name, v] : in.can_node.signals) {
                  if (filter.empty() || name.find(filter) != std::string::npos) {
                      out[name] =
                          common::json{{"value", v.value}, {"age_s", double(in.m().now() - v.t) / double(in.m().cfg.tick_hz)}};
                  }
              }
              return out;
          });
}

}  // namespace sim::pdm32
