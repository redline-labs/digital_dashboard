// sim study blackbox: working out the firmware.
#include <cstdlib>
#include <string>

#include <spdlog/spdlog.h>

#include "blackbox/board/blackbox.h"
#include "blackbox/verbs.h"
#include "c166/language.h"
#include "c166/program.h"
#include "study/run.h"

namespace blackbox::cli {

namespace {

using namespace ::sim;

constexpr const char* kApp = "blackbox_study";

// The register areas of segment 0 (the CPU's own low ones are registers to the decompiler), and segment 20h.
constexpr std::array<decompile::Range, 3> kRegisterAreas{{{0xE000, 0xF5FF}, {0xFE14, 0xFFFF}, {0x20'0000, 0x20'FFFF}}};
// The page pointers, as this firmware's start-up sets them
constexpr c166::LiftContext kPages{.dpp = {0, 0x304, 3, 3}, .near_page = 3, .ext_value = std::nullopt};
constexpr auto kPagePointers = c166::page_pointers(kPages);
constexpr decompile::Language kLanguage = c166::keil_language("XC2331D, Keil C166", kRegisterAreas, kPagePointers);

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("dump", "The directory of a unit's flash dump (flash_C00000.bin and the others); default $BLACKBOX_DUMP",
                          cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const char* const env = std::getenv("BLACKBOX_DUMP");
    const std::string dump = context.stringOr("dump", env != nullptr ? env : "");
    if (dump.empty()) {
        SPDLOG_ERROR("no flash dump: --dump or $BLACKBOX_DUMP");
        return ::cli::kFailure;
    }
    ::sim::blackbox::Blackbox box;
    try {
        ::sim::blackbox::load_dump(box, dump);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    const c166::Core& core = box.m().core();
    c166::Program program(kLanguage, kPages, [&core](uint32_t address, uint8_t& value) {
        if (!c166::in_flash(address)) {
            return false;
        }
        value = core.flash[address - c166::kFlashBase];
        return true;
    });
    return study::run(context, {.app = kApp,
                                .firmware = {::sim::blackbox::kBoard, ::sim::blackbox::firmware_hash(core)},
                                .program = program,
                                .roots = c166::vector_targets(program, c166::kFlashBase)});
}

}  // namespace blackbox::cli
