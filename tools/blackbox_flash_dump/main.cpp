// blackbox_flash_dump: read a Turbosmart Black Box's flash over its USB connector, through the ROM bootloader of the
// XC2331D in it (loader.h). It has no command that erases or programs flash.
//
//   blackbox_flash_dump ping --port /dev/ttyUSB0                          is it there, and what runs on it
//   blackbox_flash_dump dump --port /dev/ttyUSB0 --out dumps/blackbox/    all 160 KB, twice, compared
//   blackbox_flash_dump peek --port /dev/ttyUSB0 BF0000 256               any other memory
//
// What a dump reads from a unit stays out of the tree (dumps/ is ignored).
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "blackbox_flash_dump/dump.h"
#include "blackbox_flash_dump/firmware.h"
#include "blackbox_flash_dump/loader.h"
#include "byte_stream/serial_stream.h"
#include "cli/output.h"
#include "cli/program.h"

namespace {

using namespace blackbox_flash_dump;
using byte_stream::SerialStream;

// The firmware resets half a second after it acknowledged, and then the ROM starts.
constexpr std::chrono::milliseconds kRestartTime{1500};

std::unique_ptr<SerialStream> openPort(const std::string& path, unsigned baud) {
    auto port = SerialStream::open(path, {.baud = baud, .openTimeoutMs = 2000});
    if (!port) {
        throw DumpError(port.error().message + (port.error().code != 0 ? ": " + std::string(std::strerror(port.error().code)) : ""));
    }
    return std::move(*port);
}

void addPortOption(cxxopts::Options& options) {
    options.add_options()("port", "The box's serial port: /dev/ttyUSB0, /dev/cu.usbserial-XXXX",
                          cxxopts::value<std::string>());
}

void addLoaderOptions(cxxopts::Options& options) {
    addPortOption(options);
    options.add_options()("enter",
                          "Have the firmware restart into the bootloader, instead of the TRST resistor. ENGINE OFF: "
                          "nothing controls the valves from then until the next power cycle")(
        "baud", "The bootloader's rate: 2400, 4800, 9600 or 19200",
        cxxopts::value<uint64_t>()->default_value(std::to_string(kDefaultBaud)));
}

void addDumpOptions(cxxopts::Options& options) {
    addLoaderOptions(options);
    options.add_options()("out", "Output directory", cxxopts::value<std::string>());
}

void addPeekOptions(cxxopts::Options& options) {
    addLoaderOptions(options);
    options.add_options()("out", "Write the bytes to this file, not a hex dump to the terminal",
                          cxxopts::value<std::string>())(
        "address", "Where to start, in hex: BF0000", cxxopts::value<std::string>())(
        "length", "How many bytes: 256, 0x10000", cxxopts::value<uint64_t>());
    options.parse_positional({"address", "length"});
    options.positional_help("ADDRESS LENGTH");
}

// Gets the chip into its bootloader, checks that it is there, and hands `body` a loader for it.
int withLoader(::cli::Context& context, const std::function<int(Loader&)>& body) {
    const auto path = context.requireString("port");
    if (!path) {
        return ::cli::kUsage;
    }
    const uint64_t rate = context.uintOr("baud", kDefaultBaud);
    if (rate < kMinBaud || rate > kMaxBaud || !byte_stream::is_supported_baud(static_cast<unsigned>(rate))) {
        SPDLOG_ERROR("--baud: the bootloader takes 2400, 4800, 9600 or 19200");
        return ::cli::kUsage;
    }
    const auto baud = static_cast<unsigned>(rate);

    bool touched = false;
    try {
        std::unique_ptr<SerialStream> port;
        if (context.flag("enter")) {
            port = openPort(*path, kFirmwareBaud);
            const std::string stayed = restart_into_bootloader(*port);
            touched = true;
            if (!stayed.empty()) {
                SPDLOG_WARN("the application was not running: {}", stayed);
            }
            SPDLOG_WARN("the firmware is restarting into the bootloader: nothing controls the valves until the next "
                        "power cycle");
            std::this_thread::sleep_for(kRestartTime);
            // Not closed and opened again: that moves DTR and RTS, and where the board takes those is not known.
            if (const auto changed = port->setBaud(baud); !changed) {
                throw DumpError(changed.error().message);
            }
        } else {
            port = openPort(*path, baud);
            fmt::print(stderr, "Reset or power-cycle the unit with TRST held high, then press Enter... ");
            std::string line;
            if (!std::getline(std::cin, line)) {
                SPDLOG_ERROR("nobody there to press Enter; --enter needs no reset by hand");
                return ::cli::kFailure;
            }
        }
        touched = true;
        Loader loader(*port, baud);
        loader.probe();
        SPDLOG_INFO("the bootloader answered; echo {}", loader.echo() ? "on" : "off");
        return body(loader);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        if (touched) {
            SPDLOG_ERROR("power-cycle the unit before trying again");
        }
        return ::cli::kFailure;
    }
}

void report(const Identity& id) {
    ::cli::out("IDMANUF   {:04X}\nIDCHIP    {:04X}\nIDMEM     {:04X}\nIDPROG    {:04X}", id.manufacturer, id.chip, id.memory,
               id.programming);
    ::cli::out("IMBCTRH   {:04X}\nFSR_PROT  {:04X}", id.flash_control, id.flash_status);
    ::cli::out("flash read protection: {}", id.read_protected() ? "ACTIVE" : "off");
    if (!id.is_xc2331d()) {
        SPDLOG_WARN("these are not the IDs of an XC2331D-20F (1820 2801 3028 1313)");
    }
}

int runPing(::cli::Context& context) {
    const auto path = context.requireString("port");
    if (!path) {
        return ::cli::kUsage;
    }
    try {
        const auto port = openPort(*path, kFirmwareBaud);
        const PingReply reply = ping(*port);
        ::cli::out("firmware version {}", reply.firmware);
        if (reply.hardware && reply.serial) {
            ::cli::out("hardware version {}\nserial number {}", *reply.hardware, *reply.serial);
        }
        if (!reply.stayed.empty()) {
            ::cli::out("the application is NOT running: {}. --enter still works", reply.stayed);
        }
        return ::cli::kOk;
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

int runProbe(::cli::Context& context) {
    return withLoader(context, [](Loader&) {
        ::cli::out("the chip is in its bootloader");
        return ::cli::kOk;
    });
}

int runInfo(::cli::Context& context) {
    return withLoader(context, [](Loader& loader) {
        loader.start();
        report(loader.identify());
        return ::cli::kOk;
    });
}

int runDump(::cli::Context& context) {
    const auto out = context.requireString("out");
    if (!out) {
        return ::cli::kUsage;
    }
    const std::filesystem::path dir(*out);
    try {
        prepare_directory(dir);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }

    return withLoader(context, [&](Loader& loader) {
        loader.start();
        const Identity id = loader.identify();
        report(id);
        if (id.read_protected()) {
            throw DumpError("the flash is read-protected and would read as filler: nothing dumped");
        }

        const auto started = std::chrono::steady_clock::now();
        const auto pass = [&](int number) {
            return read_flash(loader, [&](const Region& r) {
                SPDLOG_INFO("  pass {}: {:06X}-{:06X}", number, r.base, r.base + r.size - 1);
            });
        };
        const FlashImage first = pass(1);
        const FlashImage second = pass(2);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

        if (first != second) {
            write_mismatch(dir, first, second);
            throw DumpError("the two passes differ; both are in " + dir.string() + " as MISMATCH_*");
        }
        const uint16_t errors = loader.read_word(0xFF'FF0A) & kFlashErrors;
        if (errors != 0) {
            SPDLOG_WARN("the chip flagged errors reading its flash: {:04X} (0800: double-bit ECC, 0010: protection)", errors);
        }
        write_flash(dir, first);

        size_t bytes = 0;
        for (const auto& region : first) {
            bytes += region.size();
        }
        const nlohmann::json manifest{
            {"port", context.stringOr("port", "")},
            {"id_manufacturer", id.manufacturer},
            {"id_chip", id.chip},
            {"id_memory", id.memory},
            {"id_programming", id.programming},
            {"imbctrh", id.flash_control},
            {"fsr_prot", id.flash_status},
            {"flash_read_errors", errors},
            {"flash_bytes", bytes},
            {"entered_by_command", context.flag("enter")},
            {"reads_retried", loader.retried()},
            {"seconds", seconds},
        };
        const std::string text = manifest.dump(2) + '\n';
        write_file(dir / "manifest.json", std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));

        ::cli::out("{} bytes, read twice and the same, in {:.0f} s ({} reads retried): {}", bytes, seconds, loader.retried(),
                   dir.string());
        return ::cli::kOk;
    });
}

std::optional<uint32_t> parseAddress(std::string text) {
    std::erase(text, '\'');
    const size_t skip = text.starts_with("0x") || text.starts_with("0X") ? 2 : 0;
    uint32_t value = 0;
    const char* const end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data() + skip, end, value, 16);
    return error == std::errc{} && stop == end ? std::optional(value) : std::nullopt;
}

int runPeek(::cli::Context& context) {
    const auto text = context.requireString("address");
    if (!text) {
        return ::cli::kUsage;
    }
    const auto address = parseAddress(*text);
    const uint64_t length = context.uintOr("length", 0);
    if (!address || *address % 2 != 0 || length == 0 || length % 2 != 0 || *address > 0xFF'FFFF ||
        length > 0x100'0000 - *address) {
        SPDLOG_ERROR("peek takes an even hex address and an even length, within 000000 to FFFFFF");
        return ::cli::kUsage;
    }
    const std::string out = context.stringOr("out", "");
    if (!out.empty() && std::filesystem::exists(out)) {
        SPDLOG_ERROR("{} already exists", out);
        return ::cli::kFailure;
    }

    return withLoader(context, [&](Loader& loader) {
        loader.start();
        std::vector<uint8_t> data;
        std::string stopped;
        try {
            loader.read_range(*address, static_cast<uint32_t>(length), data);
        } catch (const DumpError& e) {
            stopped = e.what();
        }
        // What came before a failure is kept: it may be all there is.
        if (!out.empty() && !data.empty()) {
            write_file(out, data);
            ::cli::out("{} bytes: {}", data.size(), out);
        } else {
            for (const std::string& line : hex_dump(*address, data)) {
                ::cli::out("{}", line);
            }
        }
        if (const auto word = filler(data)) {
            SPDLOG_WARN("nothing but {:04X} over and over: probably filler, not contents", *word);
        }
        if (!stopped.empty()) {
            throw DumpError(fmt::format("stopped after {} of {} bytes: {}. If flash reads work and this address never does, "
                                        "the chip may not allow it",
                                        data.size(), length, stopped));
        }
        return ::cli::kOk;
    });
}

constexpr std::array<::cli::Verb, 5> kVerbs{{
    {"ping", "Ask the running firmware for its version and serial number", addPortOption, runPing},
    {"probe", "See whether the chip is in its bootloader", addLoaderOptions, runProbe},
    {"info", "Read the chip's IDs and whether its flash is read-protected", addLoaderOptions, runInfo},
    {"dump", "Read all of the flash, twice, and compare", addDumpOptions, runDump},
    {"peek", "Read any range of memory", addPeekOptions, runPeek},
}};

}  // namespace

int main(int argc, char** argv) {
    const ::cli::Program program("blackbox_flash_dump", "Read a Turbosmart Black Box's flash over its USB connector", kVerbs);
    return program.run(argc, argv);
}
