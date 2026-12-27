#include "pdm32/board/boot_hle.h"

#include <spdlog/spdlog.h>

namespace sim::pdm32 {

namespace {
constexpr uint16_t kHardwareRevision = 0xFD80;
}  // namespace

using namespace boot;

void install_boot_stand_in(Pdm32Board& board) {
    hc08::Machine& m = board.soc.m;
    auto& bytes = m.mem.bytes;

    for (size_t k = 0; k < kRedirectedVectors; k++) {
        const size_t v = kFirstRedirectedVector + 2 * k;
        const auto target = uint16_t(kRedirectTable + 3 * k);
        bytes[v] = uint8_t(target >> 8);
        bytes[v + 1] = uint8_t(target);
    }
    bytes[0xFFFE] = uint8_t(kAppEntry >> 8);
    bytes[0xFFFF] = uint8_t(kAppEntry);
    bytes[kHardwareRevision] = 0;
    bytes[0xFF80] = 0xFF;
    bytes[0xFF81] = 0xFF;

    if (bytes[kRedirectTable] != 0xCC) {
        SPDLOG_WARN("boot: no JMP at the vector redirect table ${:04x}: not the v1.91U image?", kRedirectTable);
    }

    m.on_reset = [&board](hc08::Machine& machine, hc08::ResetCause cause) {
        board.soc.cgm->set_bootloader_state();
        board.soc.sim->set_reset_cause(uint8_t(cause));
        machine.cpu.sp = 0x00FF;
        SPDLOG_INFO("boot: reset ({}) -> ${:04x}",
                    cause == hc08::ResetCause::PowerOn ? "power-on"
                    : cause == hc08::ResetCause::Cop   ? "COP"
                                                 : "other",
                    machine.cpu.pc);
    };
}

}  // namespace sim::pdm32
