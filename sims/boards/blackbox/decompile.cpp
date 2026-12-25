// sim decompile blackbox: the firmware's functions as C.
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

#include "blackbox/board/blackbox.h"
#include "blackbox/verbs.h"
#include "c166/language.h"
#include "c166/program.h"
#include "cli/output.h"

namespace blackbox::cli {

namespace {

using namespace ::sim;

// The register areas of segment 0 (the CPU's own low ones are registers to the decompiler), and segment 20h.
constexpr std::array<decompile::Range, 3> kRegisterAreas{{{0xE000, 0xF5FF}, {0xFE14, 0xFFFF}, {0x20'0000, 0x20'FFFF}}};
// The page pointers, as this firmware's start-up sets them
constexpr c166::LiftContext kPages{.dpp = {0, 0x304, 3, 3}, .near_page = 3, .ext_value = std::nullopt};

bool parse_address(std::string_view text, uint32_t& out) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out, 16);
    return error == std::errc{} && end == text.data() + text.size();
}

}  // namespace

void addDecompileOptions(cxxopts::Options& options) {
    options.add_options()("dump", "The directory of a unit's flash dump (flash_C00000.bin and the others); default $BLACKBOX_DUMP",
                          cxxopts::value<std::string>())(
        "names", "Function names: a file whose lines start with an address in hex, one other character, and a name",
        cxxopts::value<std::string>())("volatile",
                                       "Words in memory that interrupts change, in hex, comma-separated: without it a loop "
                                       "that waits for one looks endless",
                                       cxxopts::value<std::vector<std::string>>())("functions", "Where the functions start, in hex",
                                       cxxopts::value<std::vector<std::string>>());
    options.parse_positional({"functions"});
    options.positional_help("ADDRESS...");
}

int runDecompile(::cli::Context& context) {
    const char* const env = std::getenv("BLACKBOX_DUMP");
    const std::string dump = context.stringOr("dump", env != nullptr ? env : "");
    if (dump.empty()) {
        SPDLOG_ERROR("no flash dump: --dump or $BLACKBOX_DUMP");
        return ::cli::kFailure;
    }
    std::vector<uint32_t> functions;
    if (context.has("functions")) {
        for (const std::string& text : context.args()["functions"].as<std::vector<std::string>>()) {
            if (!parse_address(text, functions.emplace_back())) {
                SPDLOG_ERROR("{} is not an address in hex", text);
                return ::cli::kUsage;
            }
        }
    }
    if (functions.empty()) {
        SPDLOG_ERROR("no function to decompile: give the address of one");
        return ::cli::kUsage;
    }

    std::vector<decompile::Range> changing(kRegisterAreas.begin(), kRegisterAreas.end());
    if (context.has("volatile")) {
        for (const std::string& text : context.args()["volatile"].as<std::vector<std::string>>()) {
            uint32_t address = 0;
            if (!parse_address(text, address)) {
                SPDLOG_ERROR("{} is not an address in hex", text);
                return ::cli::kUsage;
            }
            changing.push_back({address, address + 1});
        }
    }
    const decompile::Language language = c166::keil_language("XC2331D, Keil C166", changing);

    bool all = true;
    try {
        ::sim::blackbox::Blackbox box;
        ::sim::blackbox::load_dump(box, dump);
        const c166::Core& core = box.m().core();
        c166::Program program(language, kPages, [&core](uint32_t address, uint8_t& value) {
            if (!c166::in_flash(address)) {
                return false;
            }
            value = core.flash[address - c166::kFlashBase];
            return true;
        });
        decompile::Decompiler decompiler(program);
        if (const std::string path = context.stringOr("names", ""); !path.empty()) {
            std::ifstream file(path);
            if (!file) {
                SPDLOG_ERROR("cannot read {}", path);
                return ::cli::kFailure;
            }
            for (std::string line; std::getline(file, line);) {
                uint32_t address = 0;
                const char* const end = line.data() + line.size();
                const auto [stop, error] = std::from_chars(line.data(), end, address, 16);
                if (error != std::errc{} || stop == end) {
                    continue;
                }
                const char* const name = stop + 1;
                const char* const last = std::find_if_not(name, end, [](unsigned char c) { return std::isalnum(c) || c == '_'; });
                if (last != name) {
                    decompiler.name_function(address, std::string(name, last));
                }
            }
        }
        for (const uint32_t address : functions) {
            try {
                ::cli::out("{}", decompiler.decompile(address));
            } catch (const std::runtime_error& e) {
                SPDLOG_ERROR("{:06X}: {}", address, e.what());
                all = false;
            }
        }
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    return all ? ::cli::kOk : ::cli::kFailure;
}

}  // namespace blackbox::cli
