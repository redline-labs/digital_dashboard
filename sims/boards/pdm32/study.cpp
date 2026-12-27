// sim study pdm32: working out the firmware.
#include <algorithm>
#include <array>
#include <string>

#include <spdlog/spdlog.h>

#include "gz60/map.h"
#include "gz60/registers.h"
#include "hc08/image.h"
#include "hc08/language.h"
#include "hc08/program.h"
#include "pdm32/board/boot_hle.h"
#include "pdm32/verbs.h"
#include "study/run.h"

namespace sim::pdm32::cli {

namespace {

constexpr const char* kApp = "pdm32_study";

constexpr auto kRegisterAreas = [] {
    std::array<decompile::Range, gz60::kWindows.size() + gz60::kWindowsInFlash.size()> out{};
    const auto range = [](const auto& w) { return decompile::Range{w.base, w.base + w.size - 1}; };
    std::ranges::transform(gz60::kWindowsInFlash, std::ranges::transform(gz60::kWindows, out.begin(), range).out, range);
    return out;
}();
constexpr auto kNamed = [] {
    std::array<decompile::ChipRegister, gz60::kRegisterNames.size()> out{};
    std::ranges::transform(gz60::kRegisterNames, out.begin(), [](const gz60::NamedRegister& r) {
        return decompile::ChipRegister{r.name, r.address, r.bytes};
    });
    return out;
}();
// All but page zero, where a small constant is more likely a number
constexpr decompile::Range kTables{0x0100, 0xFFFF};
constexpr decompile::Language kLanguage = hc08::cosmic_language("MC68HC908GZ60, Cosmic", {kRegisterAreas, kNamed, kTables});

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("firmware", "The PDM application image (S-records), PDM Manager's pdm.hex",
                          cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const std::string path = context.stringOr("firmware", "");
    if (path.empty()) {
        SPDLOG_ERROR("no firmware image: --firmware");
        return ::cli::kFailure;
    }
    hc08::Image image;
    try {
        image = hc08::load_srec_file(path);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    hc08::Program program(kLanguage, image);
    std::vector<uint32_t> roots = hc08::jump_targets(program, boot::kRedirectTable, boot::kRedirectedVectors);
    roots.push_back(boot::kAppEntry);
    return study::run(context, {.app = kApp,
                                .firmware = {std::string(kSpec.name), hc08::firmware_hash(image)},
                                .program = program,
                                .entries = {.roots = std::move(roots)}});
}

}  // namespace sim::pdm32::cli
