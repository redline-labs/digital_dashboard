// grayhill_flash_dump: read a Grayhill 3K CAN keypad's flash and EEPROM over CAN, through its running application
// (reader.h says what is and is not sent to it).
//
//   grayhill_flash_dump dump --channel pcan:0 --out dumps/keypad/               a keypad on an adapter here
//   grayhill_flash_dump dump --channel zenoh:vehicle/can0 --node 21 --out ...   one on a vehicle's bus
//
// What a dump reads from a unit stays out of the tree (dumps/ is ignored).
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "can_backends/registry.h"
#include "canopen/channel_bus.h"
#include "cli/output.h"
#include "cli/program.h"
#include "grayhill_flash_dump/reader.h"

namespace {

using namespace grayhill_flash_dump;

void addDumpOptions(cxxopts::Options& options) {
    options.add_options()("channel", "CAN channel: pcan:0, socketcan:can0, motec:..., zenoh:vehicle/can0",
                          cxxopts::value<std::string>())(
        "out", "Output directory", cxxopts::value<std::string>())(
        "node", "The keypad's CANopen node ID", cxxopts::value<uint64_t>()->default_value("10"))(
        "timeout-ms", "How long to wait for an SDO reply", cxxopts::value<uint64_t>()->default_value("500"))(
        "bitrate", "Set the adapter to this rate first (bit/s); default: leave it", cxxopts::value<uint64_t>());
}

void writeFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        throw DumpError("cannot write " + path.string());
    }
}

int runDump(::cli::Context& context) {
    const auto channel_id = context.requireString("channel");
    const auto out = context.requireString("out");
    if (!channel_id || !out) {
        return ::cli::kUsage;
    }
    const uint64_t node = context.uintOr("node", 10);
    if (node < 1 || node > 127) {
        SPDLOG_ERROR("--node: a CANopen node ID is 1 to 127");
        return ::cli::kUsage;
    }

    can::DefaultRegistryOptions registry_options;
    registry_options.includeZenoh = true;
    const can::Registry registry = can::make_default_registry(registry_options);
    can::OpenOptions open;
    if (context.has("bitrate")) {
        open.bitrate.nominalBps = static_cast<uint32_t>(context.uintOr("bitrate", 250'000));
    }
    auto channel = registry.open(*channel_id, open);
    if (!channel) {
        SPDLOG_ERROR("cannot open {}: {}", *channel_id, channel.error().message);
        return ::cli::kFailure;
    }

    try {
        canopen::ChannelBus bus(*channel);
        canopen::SdoClient sdo(bus, static_cast<uint8_t>(node),
                               canopen::Duration(context.uintOr("timeout-ms", 500)));
        Reader reader(bus, sdo);

        const Identity id = reader.identify();
        SPDLOG_INFO("node {}: Grayhill keypad, revision {}, serial {}", node, id.revision, id.serial);

        const auto started = std::chrono::steady_clock::now();
        const auto readAll = [&](Memory memory) {
            const uint32_t size = memory_size(memory);
            return reader.read(memory, 0, size, [&](uint32_t done) {
                if (done % 0x1000 == 0 || done == size) {
                    SPDLOG_INFO("  {} {}/{} bytes", memory_name(memory), done, size);
                }
            });
        };
        const std::vector<uint8_t> eeprom = readAll(Memory::Eeprom);
        const std::vector<uint8_t> flash = readAll(Memory::Flash);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

        const std::filesystem::path dir(*out);
        std::filesystem::create_directories(dir);
        writeFile(dir / "flash.bin", flash);
        writeFile(dir / "eeprom.bin", eeprom);

        const bool checksumOk = application_checksum_ok(flash);
        const nlohmann::json manifest{
            {"node", node},
            {"channel", *channel_id},
            {"vendor", id.vendor},
            {"product", id.product},
            {"revision", id.revision},
            {"serial", id.serial},
            {"flash_bytes", flash.size()},
            {"eeprom_bytes", eeprom.size()},
            {"application_checksum_ok", checksumOk},
            {"bootloader_requested", bootloader_requested(eeprom)},
            {"reads_retried", reader.retried()},
            {"seconds", seconds},
        };
        std::ofstream(dir / "manifest.json") << manifest.dump(2) << '\n';

        ::cli::out("application checksum: {}", checksumOk ? "ok" : "BAD");
        ::cli::out("{} + {} bytes in {:.1f} s ({} reads retried): {}", flash.size(), eeprom.size(), seconds,
                   reader.retried(), dir.string());
        return checksumOk ? ::cli::kOk : ::cli::kFailure;
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

constexpr std::array<::cli::Verb, 1> kVerbs{{
    {"dump", "Read a keypad's flash and EEPROM through its application", addDumpOptions, runDump},
}};

}  // namespace

int main(int argc, char** argv) {
    const ::cli::Program program("grayhill_flash_dump", "Read a Grayhill 3K CAN keypad over CAN", kVerbs);
    return program.run(argc, argv);
}
