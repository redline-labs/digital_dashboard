// sim study bd992: working out the application, as the boot monitor inflates it into DDR.
#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "armv7/language.h"
#include "armv7/program.h"
#include "bd992/board/bd992.h"
#include "bd992/verbs.h"
#include "common/files.h"
#include "study/run.h"
#include "timg/timg.h"
#include "zynq7000/map.h"

namespace sim::bd992::cli {

namespace {

namespace map = zynq7000::map;

constexpr const char* kApp = "bd992_study";

// The programmable logic, and all of the processing system's registers.
constexpr std::array<decompile::Range, 2> kRegisterAreas{{{kGp0, kGp1 + (kGpSize - 1)},
                                                            {map::kUart0, map::kOcmHigh - 1}}};
static_assert(std::ranges::all_of(zynq7000::kWindows, [](const auto& w) {
    return w.base >= kRegisterAreas[1].first && w.base + (w.size - 1) <= kRegisterAreas[1].last;
}), "a module whose registers would be taken for memory");
// From where the application starts, for a smaller constant is more likely a number, to the end of the DDR
constexpr decompile::Range kTables{kAppBase, kDdrBytes - 1};
constexpr decompile::Language kLanguage = armv7::aapcs_language("Cortex-A9, AAPCS", {kRegisterAreas, {}, kTables});

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("timg", "The firmware (.timg)", cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const std::string path = context.stringOr("timg", "");
    if (path.empty()) {
        SPDLOG_ERROR("no firmware: --timg");
        return ::cli::kFailure;
    }
    firmware::timg::Image image;
    std::vector<uint8_t> application;
    std::string hash;
    try {
        Board board({});
        board.install_file(path);  // which checks it
        hash = board.application_hash();
        const std::vector<uint8_t> file = common::read_file(path);
        auto error = firmware::timg::parse(file, &image);
        if (error == firmware::timg::Error::None) {
            error = firmware::timg::inflate_app(image, file, &application);
        }
        if (error != firmware::timg::Error::None) {
            throw std::runtime_error(path + ": " + std::string(firmware::timg::describe(error)));
        }
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    const decompile::Range all{kAppBase, kAppBase + uint32_t(application.size()) - 1};
    armv7::Program program(kLanguage, kAppBase, std::move(application));
    return study::run(context, {.app = kApp,
                                .firmware = {std::string(kSpec.name), hash},
                                .program = program,
                                .entries = {.roots = {image.sub.entry},
                                            .pointed_to = armv7::function_pointers(program, all)}});
}

}  // namespace sim::bd992::cli
