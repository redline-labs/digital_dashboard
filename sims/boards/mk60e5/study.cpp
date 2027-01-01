// sim study mk60e5: working out the firmware.
#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "mcore/language.h"
#include "mcore/program.h"
#include "mcore/target.h"
#include "mk60e5/board/flash_file.h"
#include "mk60e5/verbs.h"
#include "sc560002/register_names.h"
#include "study/run.h"

namespace sim::mk60e5::cli {

namespace {

namespace map = sc560002::map;

constexpr const char* kApp = "mk60e5_study";

// The peripherals, and the core's own space; the data flash between them is memory.
constexpr std::array<decompile::Range, 3> kRegisterAreas{
    {{map::kErrorFlagsD5, map::kDataFlash - 1}, {map::kErrorInjection, 0x00FF'FFFF}, {mcore::Mpu::kBase, 0xFFFF'FFFF}}};
static_assert(std::ranges::all_of(sc560002::kRegisterNames, [](const sc560002::NamedRegister& r) {
    return std::ranges::any_of(kRegisterAreas, [&r](const decompile::Range& area) {
        return r.address >= area.first && r.address <= area.last;
    });
}));
constexpr auto kNamed = [] {
    std::array<decompile::ChipRegister, sc560002::kRegisterNames.size()> out{};
    std::ranges::transform(sc560002::kRegisterNames, out.begin(), [](const sc560002::NamedRegister& r) {
        return decompile::ChipRegister{r.name(), r.address, r.bytes};
    });
    return out;
}();
// From the end of the first vector table, for a smaller constant is more likely a number, to the end of the RAM.
constexpr decompile::Range kTables{0x200, map::kRam + map::kRamSize - 1};
constexpr decompile::Language kLanguage =
    mcore::abi_language("SC560002, M-CORE ABI", {kRegisterAreas, kNamed, kTables});

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("image", std::string(kOptions[0].help), cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const std::string path = context.stringOr("image", "");
    if (path.empty()) {
        SPDLOG_ERROR("no image: --image");
        return ::cli::kFailure;
    }
    std::unique_ptr<Unit> unit;
    try {
        unit = make_unit({.values = {{"image", path}, {"engine", "interpreter"}}});
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    mcore::Machine& machine = unit->ecu.machine();
    mcore::Program program(kLanguage, map::kFlash, machine.code());
    std::vector<uint32_t> roots = mcore::exception_handlers(program, Ecu::kApplication);
    if (has_boot_loader({.flash = machine.code()})) {
        for (const uint32_t handler : mcore::exception_handlers(program, map::kFlash)) {
            if (std::ranges::find(roots, handler) == roots.end()) {
                roots.push_back(handler);
            }
        }
    }
    return study::run(context, {.app = kApp,
                                .firmware = {std::string(kSpec.name), mcore::firmware_hash(machine)},
                                .program = program,
                                .entries = {.roots = std::move(roots)}});
}

}  // namespace sim::mk60e5::cli
