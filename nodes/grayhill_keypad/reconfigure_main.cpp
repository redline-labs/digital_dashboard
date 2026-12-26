// SPDX-License-Identifier: GPL-3.0-or-later
//
// grayhill_keypad_reconfigure -- change what a Grayhill 3K keypad is, once, and
// then exit.
//
// Deliberately not the runtime node. That one runs forever, speaks PDO only,
// and never touches the object dictionary; this one runs once, speaks SDO, LSS
// and NMT only, and writing non-volatile memory is its entire job. Neither has
// to reason about the other's state because neither does the other's work.
//
// --dry-run is the default and --apply is required to write anything. For a
// tool whose job is mutating non-volatile state on a device that can only be
// recovered by guessing its bit rate, opt-in is the right polarity: the cost of
// an accidental dry run is nothing, and the cost of an accidental apply is a
// bench session with a CAN analyser.

#include "reconfigure_apply.h"
#include "reconfigure_config.h"
#include "reconfigure_plan.h"

#include "canopen/eds_parser.h"
#include "canopen/lss.h"
#include "canopen/stub_device.h"
#include "canopen/virtual_bus.h"
#include "canopen/zenoh_bus.h"
#include "grayhill_eds.h"

#include <cxxopts.hpp>
#include "core/core.h"
#include <spdlog/spdlog.h>

#include <fstream>
#include <memory>
#include <sstream>

namespace
{

using namespace grayhill::exit_code;

std::optional<canopen::ObjectDictionary> load_eds(const std::string& path)
{
    std::ifstream in(path);
    if (!in)
    {
        SPDLOG_ERROR("cannot read the EDS at {}", path);
        return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();

    auto result = canopen::parse_eds(buffer.str());
    for (const auto& diagnostic : result.diagnostics)
    {
        if (diagnostic.severity == canopen::Severity::Error)
        {
            SPDLOG_ERROR("{}: {}", path, canopen::to_string(diagnostic));
        }
        else
        {
            SPDLOG_WARN("{}: {}", path, canopen::to_string(diagnostic));
        }
    }
    if (!result.ok())
    {
        return std::nullopt;
    }

    for (const auto& problem : canopen::validate(result.od))
    {
        SPDLOG_WARN("{}: {}", path, canopen::to_string(problem));
    }

    return std::move(result.od);
}

// What the tool talks over. The stub is the default because it cannot write to
// anything: reaching a keypad has to be asked for.
struct Transport
{
    std::unique_ptr<canopen::Bus> bus;
    // Only set for the stub, and only so the summary can say what the
    // simulated device ended up as.
    std::unique_ptr<canopen::StubDevice> keypad;
    canopen::VirtualBus* virtualBus { nullptr };
};

// The simulated keypad sits where it is told to sit, NOT where the config
// claims the keypad is. Building it at the config's address would make
// `current` unfalsifiable -- the tool could never fail to find it, and the most
// common real failure by a wide margin is a `current` that is wrong.
Transport make_stub_transport(const canopen::ObjectDictionary& od,
                              const grayhill::ReconfigConfig& config, uint8_t stubNodeId,
                              uint32_t stubBitrateKbps)
{
    // The bus runs at the rate the *tool* believes it does. A keypad somewhere
    // else simply does not answer, which is what happens on a real bus.
    auto bus = std::make_unique<canopen::VirtualBus>(config.current.bitrateKbps);
    canopen::VirtualBus* raw = bus.get();

    const auto rate = canopen::lss_bitrate_from_kbps(stubBitrateKbps)
                          .value_or(canopen::LssBitrate::Rate250k);

    Transport transport;
    transport.keypad = std::make_unique<canopen::StubDevice>(*raw, od, stubNodeId, rate);
    transport.virtualBus = raw;
    transport.bus = std::move(bus);
    return transport;
}

} // namespace

int main(int argc, char** argv)
{
    core::setupLogging({.program = "grayhill_keypad_reconfigure"});

    cxxopts::Options options("grayhill_keypad_reconfigure",
                             "Change a Grayhill 3K keypad's configuration, once");
    options.add_options()
        ("config", "Desired-state YAML", cxxopts::value<std::string>())
        ("eds", "Read the device's EDS from a file instead of using the one built in",
         cxxopts::value<std::string>())
        ("transport", "stub or zenoh", cxxopts::value<std::string>()->default_value("stub"))
        ("apply", "Actually write. Without this the tool prints the plan and exits",
         cxxopts::value<bool>()->default_value("false")->implicit_value("true"))
        ("dry-run", "Print the plan and exit. The default",
         cxxopts::value<bool>()->default_value("true")->implicit_value("true"))
        ("single-node-bus",
         "Assert that the keypad is the only CANopen device on the bus. Required for LSS",
         cxxopts::value<bool>()->default_value("false")->implicit_value("true"))
        // Where the simulated keypad is. The defaults are Grayhill's factory
        // settings from the manual's Table 1, so `--transport stub` models a
        // keypad straight out of the box -- including being unreachable if
        // `current` in the config says something else.
        ("stub-node-id", "Node ID of the simulated keypad",
         cxxopts::value<int>()->default_value("10"))
        ("stub-bitrate", "Bit rate of the simulated keypad, in bit/s",
         cxxopts::value<int>()->default_value("250000"))
        ("tx-key", "Zenoh key for frames out",
         cxxopts::value<std::string>()->default_value("vehicle/can0/tx"))
        ("rx-key", "Zenoh key for frames in",
         cxxopts::value<std::string>()->default_value("vehicle/can0/rx"))
        ("h,help", "Print usage");

    cxxopts::ParseResult args;
    try
    {
        args = options.parse(argc, argv);
    }
    catch (const std::exception& error)
    {
        SPDLOG_ERROR("{}", error.what());
        return kUsageError;
    }

    if (args.count("help") != 0)
    {
        SPDLOG_INFO("{}", options.help());
        return kOk;
    }

    if (args.count("config") == 0)
    {
        SPDLOG_ERROR("--config is required");
        SPDLOG_INFO("{}", options.help());
        return kUsageError;
    }

    // --- what to do ---------------------------------------------------------
    std::vector<std::string> errors;
    auto config = grayhill::load_reconfig_config(args["config"].as<std::string>(), errors);
    if (!config.has_value())
    {
        for (const auto& message : errors)
        {
            SPDLOG_ERROR("{}: {}", args["config"].as<std::string>(), message);
        }
        return kUsageError;
    }

    std::optional<canopen::ObjectDictionary> od = args.count("eds") != 0
        ? load_eds(args["eds"].as<std::string>())
        : grayhill_eds::dictionary();
    if (!od.has_value())
    {
        return kUsageError;
    }

    auto plan = grayhill::build_plan(*config, *od, errors);
    if (!plan.has_value())
    {
        for (const auto& message : errors)
        {
            SPDLOG_ERROR("{}", message);
        }
        return kUsageError;
    }

    // --- show it ------------------------------------------------------------
    for (const auto& line : grayhill::describe_plan(*plan))
    {
        SPDLOG_INFO("{}", line);
    }

    // `--dry-run` wins over `--apply` when both are given. The two contradict
    // each other, and for a tool that writes non-volatile memory the safe
    // reading of a contradictory command line is the one that does nothing.
    const bool explicitDryRun = args.count("dry-run") != 0;
    const bool apply = args["apply"].as<bool>() && !explicitDryRun;
    if (args["apply"].as<bool>() && explicitDryRun)
    {
        SPDLOG_WARN("--dry-run and --apply contradict each other; doing the dry run");
    }

    if (!apply)
    {
        SPDLOG_INFO("");
        SPDLOG_INFO("dry run: nothing was sent. Pass --apply to write this to the keypad.");
        return kOk;
    }

    const bool singleNodeBus = args["single-node-bus"].as<bool>();
    if (plan->touchesLss && !singleNodeBus)
    {
        SPDLOG_ERROR("this plan uses LSS, which broadcasts to every CANopen device on the bus.");
        SPDLOG_ERROR("Disconnect everything but the keypad and the gateway, then pass "
                     "--single-node-bus.");
        return kUsageError;
    }

    // --- do it --------------------------------------------------------------
    const std::string transportName = args["transport"].as<std::string>();
    Transport transport;

    if (transportName == "stub")
    {
        const uint8_t stubNodeId = static_cast<uint8_t>(args["stub-node-id"].as<int>());
        const uint32_t stubBitrate = static_cast<uint32_t>(args["stub-bitrate"].as<int>()) / 1000;

        SPDLOG_INFO("");
        SPDLOG_INFO("applying against a simulated keypad at node {} on a {} kbit/s bus "
                    "(--transport stub); no CAN traffic leaves this process",
                    stubNodeId, stubBitrate);
        transport = make_stub_transport(*od, *config, stubNodeId, stubBitrate);
    }
    else if (transportName == "zenoh")
    {
        SPDLOG_INFO("");
        SPDLOG_INFO("applying over zenoh: frames out on '{}', frames in on '{}'",
                    args["tx-key"].as<std::string>(), args["rx-key"].as<std::string>());
        SPDLOG_INFO("can_bridge (or a simulator) has to be running for this to reach a keypad");

        auto bus = std::make_unique<canopen::ZenohBus>(args["tx-key"].as<std::string>(),
                                                       args["rx-key"].as<std::string>());
        if (!bus->is_valid())
        {
            SPDLOG_ERROR("could not open a zenoh session; nothing would be sent");
            return kUsageError;
        }
        transport.bus = std::move(bus);
    }
    else
    {
        SPDLOG_ERROR("unknown transport '{}'; expected 'stub' or 'zenoh'", transportName);
        return kUsageError;
    }

    grayhill::ApplyOptions apply_options;
    apply_options.singleNodeBus = singleNodeBus;
    if (transport.virtualBus != nullptr)
    {
        apply_options.setBitrateKbps
            = [bus = transport.virtualBus](uint32_t kbps) { bus->set_bitrate_kbps(kbps); };
    }
    else
    {
        // Peers find each other in the background and nothing sent before then
        // is delivered or kept.
        apply_options.findAttempts = 5;
    }
    const int result = grayhill::apply_plan(*plan, *transport.bus, apply_options);

    if (result == kOk)
    {
        SPDLOG_INFO("");
        SPDLOG_INFO("done: the keypad is node {} at {} kbit/s",
                    plan->endNodeId, plan->endBitrateKbps);
        if (transport.keypad != nullptr)
        {
            SPDLOG_INFO("(this was the simulated keypad; nothing on a real bus was touched)");
        }
    }

    return result;
}
