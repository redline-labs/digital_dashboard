// sim study racegrade_tc8: working out the firmware.
#include <algorithm>
#include <array>
#include <memory>
#include <string>

#include <spdlog/spdlog.h>

#include "hcs12/language.h"
#include "hcs12/program.h"
#include "hcs12/target.h"
#include "mc9s12p/registers.h"
#include "mc9s12p/soc.h"
#include "racegrade_tc8/verbs.h"
#include "study/run.h"

namespace sim::racegrade_tc8::cli {

namespace {

constexpr const char* kApp = "racegrade_tc8_study";

constexpr std::array<decompile::Range, 1> kRegisterArea{{{0x0000, 0x03FF}}};
constexpr auto kNamed = [] {
    std::array<decompile::ChipRegister, std::size(mc9s12p::kRegisterNames)> out{};
    std::ranges::transform(mc9s12p::kRegisterNames, out.begin(),
                           [](const mc9s12p::NamedRegister& r) { return decompile::ChipRegister{r.name, r.address, r.bytes}; });
    return out;
}();
constexpr decompile::Range kRamToFlash{0x3800, 0xFFFF};
constexpr decompile::Language kLanguage =
    hcs12::codewarrior_language("MC9S12P32, CodeWarrior", {kRegisterArea, kNamed, kRamToFlash});
// $8000-$FFFF is pages $E and $F.
constexpr hcs12::PageWindow kWindow{mc9s12p::kPageWindow, uint16_t(mc9s12p::kPageWindow + mc9s12p::kPageSize - 1), 0x0E};
constexpr uint16_t kFirstVector = 0xFF80;

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("flash", "A raw image of the TC8's flash, 32768 bytes from $8000", cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const std::string flash = context.stringOr("flash", "");
    if (flash.empty()) {
        SPDLOG_ERROR("no flash image: --flash");
        return ::cli::kFailure;
    }
    std::unique_ptr<Tc8> tc8;
    try {
        tc8 = make_tc8({.flash = flash});
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    hcs12::Program program(kLanguage, mc9s12p::kPageWindow, tc8->flash(), kWindow);
    return study::run(context, {.app = kApp,
                                .firmware = {std::string(kSpec.name), hcs12::firmware_hash(code_of(*tc8))},
                                .program = program,
                                .entries = {.roots = hcs12::vector_targets(program, kFirstVector)}});
}

}  // namespace sim::racegrade_tc8::cli
