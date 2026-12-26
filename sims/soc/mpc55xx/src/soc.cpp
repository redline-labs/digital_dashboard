#include "mpc55xx/soc.h"

#include <algorithm>
#include <stdexcept>

#include <spdlog/spdlog.h>

namespace sim::mpc55xx {

namespace {

using common::IrqLine;

template <size_t Can, const FlexCanSources& Sources>
constexpr std::array<common::IrqRoute<Mpc5554>, 5> flexcan() {
    return {{{Sources.bus_off, 1, [](Mpc5554& s, size_t) -> IrqLine& { return s.can[Can]->bus_off_irq; }},
             {Sources.error, 1, [](Mpc5554& s, size_t) -> IrqLine& { return s.can[Can]->error_irq; }},
             {Sources.buffer0, 16, [](Mpc5554& s, size_t k) -> IrqLine& { return s.can[Can]->buffer_irq[k]; }},
             {Sources.buffers_16_31, 1, [](Mpc5554& s, size_t) -> IrqLine& { return s.can[Can]->buffer_irq[16]; }},
             {Sources.buffers_32_63, 1, [](Mpc5554& s, size_t) -> IrqLine& { return s.can[Can]->buffer_irq[17]; }}}};
}
constexpr auto kInterrupts = [] {
    std::array<common::IrqRoute<Mpc5554>, 15> all{};
    auto at = std::ranges::copy(flexcan<0, kFlexCanASources>(), all.begin()).out;
    at = std::ranges::copy(flexcan<1, kFlexCanBSources>(), at).out;
    std::ranges::copy(flexcan<2, kFlexCanCSources>(), at);
    return all;
}();
// the first eight are the software sources, which no module raises
static_assert(common::sources_are_sound(kInterrupts, 8, Intc::kSources), "an interrupt source is wired twice");

}  // namespace

common::MmioDevice& Mpc5554::device(Module module) const {
    switch (module) {
        case Module::Intc: return *intc;
        case Module::FlexCanA: return *can[0];
        case Module::FlexCanB: return *can[1];
        case Module::FlexCanC: return *can[2];
        case Module::EsciA: return *esci_a;
    }
    throw std::logic_error("mpc5554: no such module");
}

Mpc5554::Mpc5554(e200::Machine& machine, SocConfig config) : m(machine), cfg(config) {
    flash = m.map_rom(map::kFlash, map::kFlashSize);
    sram = m.map_ram(map::kSram, map::kSramSize);

    // modules, in snapshot / event order
    intc = std::make_shared<Intc>();
    intc->connect([core = &m](bool on) { core->set_external_input(on); });
    m.add(intc);
    const char* const names[3] = {"flexcan_a", "flexcan_b", "flexcan_c"};
    for (size_t k = 0; k < 3; ++k) {
        can[k] = std::make_shared<peripherals::FlexCan>(
            names[k], kFlexCan,
            peripherals::flexcan::Clocks{
                .tick_hz = m.hz(), .system_hz = cfg.system_hz, .oscillator_hz = cfg.oscillator_hz});
        m.add(can[k]);
        can[k]->attach(can_bus[k]);
    }
    esci_a = std::make_shared<Esci>("esci_a");
    m.add(esci_a);
    for (const common::Window<Module>& w : kWindows) {
        m.map(w.base, w.size, device(w.module), w.offset);
    }

    for (const common::StubWindow& w : kStubs) {
        auto stub = std::make_shared<StubModule>(w);
        m.add(stub);
        m.map(w.base, w.size, *stub);
        stubs.push_back(std::move(stub));
    }
    common::connect<Mpc5554>(kInterrupts, *this, *intc);
}

bool Mpc5554::load_flash(const std::vector<uint8_t>& image) {
    if (image.size() > map::kFlashSize) {
        return false;
    }
    return m.load_image(map::kFlash, image.data(), image.size());
}

bool Mpc5554::reset() {
    m.reset();
    return bam_boot();
}

bool Mpc5554::bam_boot() {
    e200::CpuState& s = m.state;
    // the BAM's TLB entries: every access, the peripheral bridges cache-inhibited and guarded
    s.tlb1[0] = e200::TlbEntry{0xC0000500, map::kBridgeB | 0x0A, map::kBridgeB | 0x3F};  // 1 MB
    s.tlb1[1] = e200::TlbEntry{0xC0000700, map::kFlash, map::kFlash | 0x3F};               // 16 MB
    s.tlb1[2] = e200::TlbEntry{0xC0000700, map::kExternal, map::kExternal | 0x3F};         // 16 MB
    s.tlb1[3] = e200::TlbEntry{0xC0000400, map::kSram | 0x08, map::kSram | 0x3F};          // 256 KB
    s.tlb1[4] = e200::TlbEntry{0xC0000500, map::kBridgeA | 0x0A, map::kBridgeA | 0x3F};  // 1 MB
    m.translation_changed();

    // the reset configuration half word: boot identifier 0x5A in its low byte, then the reset vector
    const uint32_t rchw = (uint32_t(flash[0]) << 24) | (uint32_t(flash[1]) << 16) | (uint32_t(flash[2]) << 8) | flash[3];
    if (((rchw >> 16) & 0xFF) != 0x5A) {
        spdlog::warn("mpc5554: no valid reset configuration in flash (0x{:08x}); the core stays at the reset vector",
                     rchw);
        return false;
    }
    s.pc = (uint32_t(flash[4]) << 24) | (uint32_t(flash[5]) << 16) | (uint32_t(flash[6]) << 8) | flash[7];
    return true;
}

}  // namespace sim::mpc55xx
