// sim study m150: working out the firmware.
#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

#include "e200/language.h"
#include "e200/program.h"
#include "m150/board/m150.h"
#include "m150/verbs.h"
#include "mpc55xx/map.h"
#include "mpc55xx/register_names.h"
#include "study/run.h"

namespace sim::m150::cli {

namespace {

namespace map = mpc55xx::map;

constexpr const char* kApp = "m150_study";

// Both peripheral bridges, with what is not modelled of them, and the FPGA.
constexpr std::array<decompile::Range, 3> kRegisterAreas{{{map::kBridgeA, 0xC3FFFFFF},
                                                          {map::kBridgeB, 0xFFFFFFFF},
                                                          {kFpga.base, kFpga.base + kFpga.size - 1}}};
static_assert(std::ranges::all_of(mpc55xx::kOnChip, [](const common::AddressRange& r) {
    const auto holds = [&r](const decompile::Range& area) {
        return r.base >= area.first && r.base + (r.size - 1) <= area.last;
    };
    return r.base == map::kFlash || r.base == map::kSram || std::ranges::any_of(kRegisterAreas, holds);
}), "a module whose registers would be taken for memory");
constexpr auto kNamed = [] {
    std::array<decompile::ChipRegister, mpc55xx::kRegisterNames.size()> out{};
    std::ranges::transform(mpc55xx::kRegisterNames, out.begin(), [](const mpc55xx::NamedRegister& r) {
        return decompile::ChipRegister{r.name, r.address, r.bytes};
    });
    return out;
}();
// From the flash's second page, for a smaller constant is more likely a number, to the end of the SRAM
constexpr decompile::Range kTables{0x1000, map::kSram + map::kSramSize - 1};
constexpr decompile::Language kLanguage =
    e200::eabi_language("MPC5554, PowerPC EABI", {kRegisterAreas, kNamed, kTables, {}});

// Where the kernel of the images we have looks for an application: "M1AP", and where it starts.
constexpr uint32_t kApplication = 0xF0000;
constexpr std::array<uint8_t, 4> kMagic{'M', '1', 'A', 'P'};

uint32_t word(std::span<const uint8_t> flash, uint32_t at) {
    const std::span<const uint8_t> b = flash.subspan(at, 4);
    return (uint32_t{b[0]} << 24) | (uint32_t{b[1]} << 16) | (uint32_t{b[2]} << 8) | b[3];
}

}  // namespace

void addStudyOptions(cxxopts::Options& options) {
    options.add_options()("image", "A raw image of the internal flash (a kernel and an M1 application)",
                          cxxopts::value<std::string>());
    study::add_options(options, kApp);
}

int runStudy(::cli::Context& context) {
    const std::string path = context.stringOr("image", "");
    if (path.empty()) {
        SPDLOG_ERROR("no image: --image");
        return ::cli::kFailure;
    }
    Board board({.engine = common::Engine::Interpreter});
    try {
        board.load_flash_file(path);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    const std::span<const uint8_t> flash(board.soc.flash, map::kFlashSize);
    e200::Program program(kLanguage, map::kFlash, {flash.begin(), flash.end()});
    std::vector<uint32_t> roots = e200::interrupt_handlers(program, {map::kFlash, map::kFlashSize - 1});
    const auto add = [&](uint32_t entry) {
        if (program.instruction(entry).length != 0 && std::ranges::find(roots, entry) == roots.end()) {
            roots.push_back(entry);
        }
    };
    add(word(flash, 4));  // the reset vector
    if (std::ranges::equal(flash.subspan(kApplication, kMagic.size()), kMagic)) {
        add(word(flash, kApplication + 4));
    }
    return study::run(context, {.app = kApp,
                                .firmware = {std::string(kSpec.name), board.firmware_hash()},
                                .program = program,
                                .entries = {.roots = std::move(roots)}});
}

}  // namespace sim::m150::cli
