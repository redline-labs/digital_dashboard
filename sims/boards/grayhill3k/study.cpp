// sim study grayhill3k: working out the firmware.
#include <algorithm>
#include <array>
#include <string>

#include <spdlog/spdlog.h>

#include "atmega32c1/registers.h"
#include "atmega32c1/soc.h"
#include "avr/language.h"
#include "avr/program.h"
#include "avr/target.h"
#include "grayhill3k/verbs.h"
#include "study/run.h"

namespace sim::grayhill3k::cli {

namespace {

constexpr const char* kApp = "grayhill3k_study";

// The I/O registers, but for the CPU's own at the end of the lower ones
constexpr std::array<decompile::Range, 2> kRegisterAreas{{{avr::kDataBase + 0x20, avr::kDataBase + avr::kSpl - 1},
                                                          {avr::kDataBase + avr::kSreg + 1, avr::kDataBase + avr::kSramBase - 1}}};
constexpr auto kNamed = [] {
    std::array<decompile::ChipRegister, std::size(atmega32c1::kRegisterNames)> out{};
    std::ranges::transform(atmega32c1::kRegisterNames, out.begin(), [](const atmega32c1::NamedRegister& r) {
        return decompile::ChipRegister{r.name, avr::kDataBase + r.address, r.bytes};
    });
    return out;
}();
constexpr decompile::Range kRam{avr::kDataBase + avr::kSramBase, avr::kDataBase + avr::kSramBase + atmega32c1::kSramSize - 1};
constexpr decompile::Language kLanguage = avr::gcc_language("ATmega32C1, avr-gcc", {kRegisterAreas, kNamed, kRam});

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("flash", "A raw image of the keypad's flash", cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const std::string flash = context.stringOr("flash", "");
    if (flash.empty()) {
        SPDLOG_ERROR("no flash image: --flash");
        return ::cli::kFailure;
    }
    std::unique_ptr<Keypad> keypad;
    try {
        keypad = make_keypad({.flash = flash});
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    const avr::Core& core = keypad->m().core();
    avr::Program program(kLanguage, core.flash);
    return study::run(context, {.app = kApp,
                                .firmware = {std::string(kSpec.name), avr::firmware_hash(core)},
                                .program = program,
                                .entries = {.roots = avr::vector_targets(core.flash, atmega32c1::vector::kCount)}});
}

}  // namespace sim::grayhill3k::cli
