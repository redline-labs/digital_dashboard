#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "can_backends/registry.h"
#include "cli/output.h"
#include "core/core.h"
#include "pdm_config/image.h"
#include "pdm_protocol/read_session.h"
#include "pdmtool/dump.h"
#include "pdmtool/files.h"
#include "pdmtool/flash.h"
#include "pdmtool/program.h"
#include "verb_helpers.h"

namespace pdmtool {

namespace {

using namespace std::chrono_literals;
using namespace pdm_protocol;

void channel_options(cxxopts::Options& options) {
    options.add_options()("channel", "CAN channel: pcan:0, socketcan:can0, motec:..., zenoh:vehicle/can0",
                          cxxopts::value<std::string>())(
        "bitrate", "The bus's bit rate (bit/s)", cxxopts::value<uint64_t>()->default_value("1000000"));
}

void unit_options(cxxopts::Options& options) {
    channel_options(options);
    options.add_options()("serial", "The PDM's serial number, if there are several", cxxopts::value<uint64_t>());
}

// Options shared by everything that talks to a unit, or nothing having said what is wrong with them.
struct Target {
    std::string channel;
    std::optional<uint16_t> serial;
};
std::optional<Target> target_of(::cli::Context& context, bool takes_serial = true) {
    const auto channel = context.requireString("channel");
    if (!channel) {
        return std::nullopt;
    }
    Target target{.channel = *channel, .serial = std::nullopt};
    if (takes_serial && context.has("serial")) {
        const uint64_t value = context.uintOr("serial", 0);
        if (value > 0xFFFF) {
            SPDLOG_ERROR("--serial: a serial number is at most 65535");
            return std::nullopt;
        }
        target.serial = static_cast<uint16_t>(value);
    }
    return target;
}

ChannelLink open(const ::cli::Context& context, const std::string& channel_id, bool with_zenoh = true) {
    can::DefaultRegistryOptions options;
    options.includeZenoh = with_zenoh;
    can::OpenOptions how;
    // Always said: what the backends take for granted is 500 kbit/s, and that disturbs a PDM's bus.
    how.bitrate.nominalBps = static_cast<uint32_t>(context.uintOr("bitrate", 1'000'000));
    auto channel = can::make_default_registry(options).open(channel_id, how);
    if (!channel) {
        throw std::runtime_error("cannot open " + channel_id + ": " + channel.error().message);
    }
    return ChannelLink(*channel);
}

std::string type_name(const UnitInfo& unit) {
    return std::string(unit.type ? pdm_config::to_string(*unit.type) : "unknown");
}

// --- scan, status ----------------------------------------------------------------------------------------------------

int scan(::cli::Context& context) {
    const auto target = target_of(context, false);
    if (!target) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        ChannelLink link = open(context, target->channel);
        const auto found = discover(link, 2500ms);
        nlohmann::json list = nlohmann::json::array();
        for (const wire::Beacon& beacon : found) {
            list.push_back({{"serial", beacon.serial}, {"in_session", beacon.nodes != wire::kIdleNodes}});
            if (!context.json()) {
                ::cli::out("PDM with serial number {}{}", beacon.serial,
                           beacon.nodes == wire::kIdleNodes ? "" : ", connected to something");
            }
        }
        if (context.json()) {
            ::cli::out("{}", list.dump(2));
        } else if (found.empty()) {
            SPDLOG_ERROR("no PDM found: check its power, the wiring and the bit rate");
        }
        return found.empty() ? ::cli::kFailure : ::cli::kOk;
    });
}

int status(::cli::Context& context) {
    const auto target = target_of(context);
    if (!target) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        ChannelLink link = open(context, target->channel);
        ReadSession session(link);
        connect_to(link, session, target->serial);
        const UnitInfo unit = session.info();
        const std::string halted = session.halt_reason();
        const bool locked = session.is_locked();
        session.disconnect();
        if (context.json()) {
            ::cli::out("{}", nlohmann::json{{"serial", unit.serial},
                                            {"model", type_name(unit)},
                                            {"hardware_revision", unit.revision},
                                            {"firmware", unit.firmware},
                                            {"running", halted.empty()},
                                            {"halt_reason", halted},
                                            {"locked", locked}}
                                 .dump(2));
        } else {
            ::cli::out("serial number: {}", unit.serial);
            ::cli::out("model:         {}, hardware revision code {}", type_name(unit), unit.revision);
            ::cli::out("firmware:      {}", unit.firmware);
            ::cli::out("state:         {}", halted.empty() ? "running" : halted);
            ::cli::out("password:      {}", locked ? "locked" : "none, or unlocked");
        }
        return ::cli::kOk;
    });
}

// --- pull, verify ----------------------------------------------------------------------------------------------------

void pull_options(cxxopts::Options& options) {
    unit_options(options);
    options.add_options()("out", "The .pdm file to write", cxxopts::value<std::string>())(
        "raw", "The flash image to write", cxxopts::value<std::string>());
}

int pull(::cli::Context& context) {
    const auto target = target_of(context);
    if (!target) {
        return ::cli::kUsage;
    }
    if (!context.has("out") && !context.has("raw")) {
        SPDLOG_ERROR("pull needs --out or --raw");
        context.printUsage();
        return ::cli::kUsage;
    }
    return guarded([&] {
        ChannelLink link = open(context, target->channel);
        ReadSession session(link);
        connect_to(link, session, target->serial);
        const std::vector<uint8_t> data = session.read_config();
        session.disconnect();
        if (context.has("raw")) {
            write_bytes(context.stringOr("raw", ""), data);
            ::cli::out("wrote {}", context.stringOr("raw", ""));
        }
        if (context.has("out")) {
            write_text(context.stringOr("out", ""), stored_file(data));
            ::cli::out("wrote {}", context.stringOr("out", ""));
        }
        return ::cli::kOk;
    });
}

void verify_options(cxxopts::Options& options) {
    unit_options(options);
    options.add_options()("file", "A .pdm file, or an image", cxxopts::value<std::string>());
    options.parse_positional({"file"});
    options.positional_help("FILE");
}

int verify(::cli::Context& context) {
    const auto file = context.requireString("file");
    const auto target = file ? target_of(context) : std::nullopt;
    if (!target) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        const Loaded loaded = load_configuration(*file);
        ChannelLink link = open(context, target->channel);
        ReadSession session(link);
        connect_to(link, session, target->serial);
        const std::vector<uint8_t> data = session.read_config();
        session.disconnect();
        // The image is what runs. The copy behind it may have been compressed by another program.
        const bool same = std::ranges::equal(pdm_config::split_image(data).image,
                                             std::span(loaded.data).first(loaded.image_bytes));
        ::cli::out("PDM {} runs {}", session.serial(), same ? "this configuration" : "a different configuration");
        return same ? ::cli::kOk : ::cli::kFailure;
    });
}

// --- dump ------------------------------------------------------------------------------------------------------------

void dump_options(cxxopts::Options& options) {
    unit_options(options);
    options.add_options()("out", "The directory to write", cxxopts::value<std::string>())(
        "timeout-ms", "How long to wait for a reply", cxxopts::value<uint64_t>()->default_value("1000"))(
        "with-rom", "Also read the monitor ROM ($FE20-$FF7F)")(
        "range", "Only these ranges, hex, inclusive (1E20-22FF); repeatable",
        cxxopts::value<std::vector<std::string>>());
}

std::optional<std::vector<Range>> ranges_of(const ::cli::Context& context) {
    if (!context.has("range")) {
        const auto all = safe_ranges();
        return context.flag("with-rom") ? std::vector<Range>(all.begin(), all.end()) : default_ranges();
    }
    std::vector<Range> ranges;
    for (const std::string& text : context.args()["range"].as<std::vector<std::string>>()) {
        const auto dash = text.find('-');
        try {
            if (dash == std::string::npos) {
                throw std::invalid_argument("no '-'");
            }
            const unsigned long from = std::stoul(text.substr(0, dash), nullptr, 16);
            const unsigned long to = std::stoul(text.substr(dash + 1), nullptr, 16);
            if (from > 0xFFFF || to > 0xFFFF || to < from ||
                !is_safe(static_cast<uint32_t>(from), static_cast<uint32_t>(to - from + 1))) {
                throw std::invalid_argument("outside RAM, flash and ROM");
            }
            ranges.push_back({static_cast<uint16_t>(from), static_cast<uint32_t>(to + 1), "requested"});
        } catch (const std::exception& e) {
            SPDLOG_ERROR("--range {}: {}", text, e.what());
            return std::nullopt;
        }
    }
    return ranges;
}

int dump(::cli::Context& context) {
    const auto out = context.requireString("out");
    const auto target = out ? target_of(context) : std::nullopt;
    const auto ranges = target ? ranges_of(context) : std::nullopt;
    if (!ranges) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        ChannelLink link = open(context, target->channel);
        ReadSession session(link, std::chrono::milliseconds(context.uintOr("timeout-ms", 1000)));
        connect_to(link, session, target->serial);
        const UnitInfo unit = session.info();
        SPDLOG_INFO("{} with serial number {}", type_name(unit), unit.serial);
        const Duration started = link.now();
        const Image image = session.read_ranges(*ranges, [](const Range& range) {
            SPDLOG_INFO("  ${:04X}-${:04X}  {}", range.from, range.to - 1, range.name);
        });
        const double seconds = std::chrono::duration<double>(link.now() - started).count();
        const auto manifest = write_dump(session, unit, image, *ranges, seconds, *out);
        session.disconnect();

        for (const char* name : {"config", "current_cal"}) {
            const auto& check = manifest[name];
            ::cli::out("{}: {}", name,
                       !check.value("header_ok", false) ? std::string("not present or not valid")
                       : check.value("crc_ok", false)
                           ? fmt::format("CRC ok, {} bytes", check["length"].get<uint32_t>())
                           : std::string("CRC BAD"));
        }
        ::cli::out("{} bytes in {:.1f} s ({} reads retried): {}/image.s19", image.size(), seconds, session.retries(),
                   *out);
        return ::cli::kOk;
    });
}

// --- flash -----------------------------------------------------------------------------------------------------------

void flash_options(cxxopts::Options& options) {
    unit_options(options);
    options.add_options()("file", "A .pdm file, or an image from compile, pull or a backup",
                          cxxopts::value<std::string>())(
        "type", "The model an image is for, if it does not say: PDM15, PDM16, PDM30 or PDM32",
        cxxopts::value<std::string>())(
        "backups", "Where to keep what was in the PDM (default: pdm_backups in the data directory)",
        cxxopts::value<std::string>())("yes", "Do not ask before the outputs switch off");
    options.parse_positional({"file"});
    options.positional_help("FILE");
}

int flash_verb(::cli::Context& context) {
    const auto file = context.requireString("file");
    const auto target = file ? target_of(context) : std::nullopt;
    if (!target) {
        return ::cli::kUsage;
    }
    if (!may_flash_over(target->channel)) {
        SPDLOG_ERROR("a PDM is not programmed over zenoh: connect an adapter to its bus");
        return ::cli::kUsage;
    }
    std::optional<pdm_config::PdmType> type;
    if (context.has("type")) {
        type = parse_type(context.stringOr("type", ""));
        if (!type) {
            SPDLOG_ERROR("--type: expected PDM15, PDM16, PDM30 or PDM32");
            return ::cli::kUsage;
        }
    }
    return guarded([&] {
        FlashPlan plan{.configuration = load_configuration(*file),
                       .serial = target->serial,
                       .backups = context.stringOr("backups", core::paths::dataDir() + "/pdm_backups")};
        Loaded& next = plan.configuration;
        if (!acceptable(next, *file)) {
            return ::cli::kFailure;
        }
        if (type && next.type && *type != *next.type) {
            throw std::runtime_error(fmt::format("{} is for a {}", *file, pdm_config::to_string(*next.type)));
        }
        next.type = next.type ? next.type : type;
        SPDLOG_INFO("{}: {}", *file, next.summary);

        ChannelLink link = open(context, target->channel, false);
        const auto backup = flash(
            link, plan,
            [&](const std::string& question) {
                if (context.flag("yes")) {
                    return true;
                }
                ::cli::outPartial("{} [y/N] ", question);
                ::cli::flush();
                std::string answer;
                std::getline(std::cin, answer);
                return answer == "y" || answer == "Y" || answer == "yes";
            },
            [](std::string_view step) { SPDLOG_INFO("{}", step); });
        ::cli::out("{}", backup ? "done: the PDM is running the new configuration" : "nothing was changed");
        return backup ? ::cli::kOk : ::cli::kFailure;
    });
}

constexpr std::array<::cli::Verb, 6> kVerbs{{
    {"scan", "List the PDMs on a bus", channel_options, scan},
    {"status", "Show a PDM's model, firmware and state", unit_options, status},
    {"pull", "Read the configuration out of a PDM", pull_options, pull},
    {"verify", "Check whether a PDM runs a configuration", verify_options, verify},
    {"dump", "Read a PDM's flash and RAM", dump_options, dump},
    {"flash", "Program a configuration into a PDM", flash_options, flash_verb},
}};

}  // namespace

std::span<const ::cli::Verb> unit_verbs() {
    return kVerbs;
}

int run(int argc, char** argv) {
    std::vector<::cli::Verb> verbs(file_verbs().begin(), file_verbs().end());
    verbs.insert(verbs.end(), unit_verbs().begin(), unit_verbs().end());
    return ::cli::Program("pdmtool", "Compile MoTeC PDM configurations and transfer them", verbs).run(argc, argv);
}

}  // namespace pdmtool
