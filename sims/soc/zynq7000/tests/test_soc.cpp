// The Zynq-7010 from bare images booted through the BootROM model: the GIC taking the private and global timers'
// interrupts, UART0 echoing by interrupt, CPU 1 released through the ROM's mailbox and woken by an SGI, the OCM
// remap, and the ROM's lockdown. Each program runs on both engines.
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "mctest/test.h"
#include "soc_programs.h"
#include "zynq7000/soc.h"

using namespace sim::zynq7000;
namespace programs = sim::zynq7000::programs;
using sim::armv7::Engine;

namespace {

constexpr Engine kEngines[] = {Engine::Interpreter, Engine::Block, Engine::Jit};
constexpr uint32_t kData = 0x20000;

void put(std::vector<uint8_t>& f, size_t at, uint32_t v) {
    if (f.size() < at + 4) f.resize(at + 4, 0xFF);
    for (size_t i = 0; i < 4; ++i) f[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// A Quad-SPI image: a boot header at `at` with `writes` as its register initialization, and `image` after it.
std::vector<uint8_t> flash_image(const uint32_t* image, size_t words, uint32_t start = 0, size_t at = 0,
                                 std::vector<boot::RegisterWrite> writes = {}) {
    std::vector<uint8_t> f(at + boot::kHeaderSize, 0xFF);
    put(f, 0x20, boot::kWidthDetection);  // always at the start of flash
    put(f, at + 0x20, boot::kWidthDetection);
    put(f, at + 0x24, boot::kImageIdentification);
    put(f, at + 0x28, 0);
    put(f, at + 0x2C, 0);
    put(f, at + 0x30, boot::kHeaderSize);
    put(f, at + 0x34, static_cast<uint32_t>(words * 4));
    put(f, at + 0x38, 0);
    put(f, at + 0x3C, start);
    put(f, at + 0x40, static_cast<uint32_t>(words * 4));
    put(f, at + 0x44, 0);
    put(f, at + 0x48, boot::checksum(f, at));
    for (size_t k = 0; k < 256; ++k) {
        put(f, at + 0xA0 + 8 * k, k < writes.size() ? writes[k].address : 0xFFFFFFFF);
        put(f, at + 0xA4 + 8 * k, k < writes.size() ? writes[k].value : 0);
    }
    for (size_t i = 0; i < words; ++i) put(f, at + boot::kHeaderSize + 4 * i, image[i]);
    return f;
}

template <size_t N>
std::unique_ptr<Zynq7010> booted(Engine engine, const uint32_t (&image)[N], uint32_t ddr = 0x01000000) {
    SocConfig cfg;
    cfg.engine = engine;
    cfg.ddr_bytes = ddr;
    auto soc = std::make_unique<Zynq7010>(cfg);
    CHECK(soc->load_flash(flash_image(image, N)));
    const boot::Plan plan = soc->reset();
    CHECK(plan.error == boot::Error::None);
    return soc;
}

uint32_t word(Zynq7010& soc, uint32_t pa) {
    const uint8_t* h = soc.machine.host(pa);
    CHECK(h != nullptr);
    uint32_t v = 0;
    if (h) std::memcpy(&v, h, 4);
    return v;
}

const char* name(Engine e) {
    switch (e) {
        case Engine::Interpreter: return "interpreter";
        case Engine::Block: return "block";
        case Engine::Jit: return "jit";
    }
    return "?";
}

}  // namespace

TEST(zynq7000_private_timer_interrupts_at_its_period) {
    for (Engine e : kEngines) {
        auto soc = booted(e, programs::timer_irq);
        soc->machine.run_until(20'000'000);
        // a period of (999 + 1) PERIPHCLK ticks = 2000 core cycles, the first after the set-up's few dozen: long
        // enough that a period one tick short (1998 cycles) shows as ten more
        const uint32_t n = word(*soc, kData);
        if (n < 9995 || n > 10000) std::fprintf(stderr, "%s: %u interrupts\n", name(e), n);
        CHECK(n >= 9995 && n <= 10000);
    }
}

TEST(zynq7000_global_timer_comparator_auto_increments) {
    for (Engine e : kEngines) {
        auto soc = booted(e, programs::global_timer_irq);
        soc->machine.run_until(1'000'000);
        const uint32_t n = word(*soc, kData);  // every 5000 counts = 10000 cycles
        if (n < 98 || n > 100) std::fprintf(stderr, "%s: %u interrupts\n", name(e), n);
        CHECK(n >= 98 && n <= 100);
    }
}

TEST(zynq7000_uart_echoes_by_interrupt) {
    for (Engine e : kEngines) {
        auto soc = booted(e, programs::uart_echo);
        std::string out;
        soc->uart[0]->on_transmit = [&](uint8_t b) { out.push_back(static_cast<char>(b)); };
        soc->machine.run_until(100'000);
        const std::string line = "hello, zynq\r\n";
        soc->uart[0]->receive(std::vector<uint8_t>(line.begin(), line.end()));
        // 9600 baud at the reset divisors: about 0.7 M cycles a character
        soc->machine.run_until(100'000 + 14 * 700'000);
        if (out != line) std::fprintf(stderr, "%s: echoed \"%s\"\n", name(e), out.c_str());
        CHECK(out == line);
    }
}

TEST(zynq7000_uart_rx_paced_and_overflows_without_reads) {
    // with no program reading it, 70 bytes fill the 64-byte FIFO and the rest are lost, setting ROVR
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.machine.reset();
    soc.machine.bus_write(map::kUart0, 4, 0x14);         // RX and TX enable
    soc.machine.bus_write(map::kUart0 + 0x20, 4, 4);     // RX trigger at 4 bytes
    soc.uart[0]->receive(std::vector<uint8_t>(70, 'x'));
    const uint64_t char_ticks = 10 * soc.uart[0]->bit_ticks();
    CHECK(char_ticks > 0);
    uint32_t sr = 0;
    soc.machine.run_until(char_ticks * 3 + char_ticks / 2);  // three characters in: below the trigger
    soc.machine.bus_read(map::kUart0 + 0x2C, 4, &sr);
    CHECK((sr & 2) == 0 && (sr & 1) == 0);
    soc.machine.run_until(char_ticks * 4 + char_ticks / 2);  // the fourth
    soc.machine.bus_read(map::kUart0 + 0x2C, 4, &sr);
    CHECK((sr & 1) != 0);
    soc.machine.run_until(char_ticks * 71);
    uint32_t isr = 0;
    soc.machine.bus_read(map::kUart0 + 0x14, 4, &isr);
    soc.machine.bus_read(map::kUart0 + 0x2C, 4, &sr);
    CHECK((sr & 4) != 0);     // RX full
    CHECK((isr & 0x20) != 0);  // ROVR
}

TEST(zynq7000_cpu1_released_through_the_mailbox_and_woken_by_sgi) {
    for (Engine e : kEngines) {
        auto soc = booted(e, programs::release_and_sgi);
        soc->machine.run_until(200'000);
        CHECK_EQ(word(*soc, kData), 0x11111111u);
        CHECK_EQ(word(*soc, kData + 4), 0x80000001u);  // CPU 1's MPIDR
        CHECK_EQ(word(*soc, kData + 8), 3u);           // SGI 3, from CPU 0
    }
}

TEST(zynq7000_bootrom_leaves_the_documented_state) {
    auto soc = booted(Engine::Interpreter, programs::write_magic);
    CHECK_EQ(soc->machine.core(0).state.pc, 0u);
    CHECK_EQ(soc->machine.core(1).state.pc, kCpu1Loop);
    CHECK_EQ(soc->machine.core(0).state.cpsr & 0x1F, 0x13u);  // Supervisor
    CHECK(soc->slcr->locked());
    CHECK_EQ(soc->slcr->get(slcr::kRebootStatus), 1u << 22);  // POR, no error
    // 192 KB of OCM low, the top 64 KB high; DDR where OCM is not
    CHECK(soc->machine.host(0x2FFFC) == soc->ocm + 0x2FFFC);
    CHECK(soc->machine.host(0xFFFF0000) == soc->ocm + 0x30000);
    CHECK(soc->machine.host(0xFFFC0000) == nullptr);
    CHECK(soc->machine.host(0x30000) == soc->ddr + 0x30000);
    soc->machine.run_until(10'000);
    CHECK_EQ(word(*soc, kData), 0x600D600Du);
    // CPU 1 is still in the ROM's loop, asleep
    CHECK(soc->machine.core(1).state.pc >= kCpu1Loop && soc->machine.core(1).state.pc < kCpu1Loop + 16);
}

TEST(zynq7000_ocm_cfg_moves_ocm) {
    auto soc = booted(Engine::Interpreter, programs::write_magic);
    soc->machine.run_until(10'000);
    // the image's magic is in block 2; move every block high, as a monitor that wants DDR at 0 does
    soc->machine.bus_write(map::kSlcr + slcr::kUnlock, 4, slcr::kUnlockKey);
    soc->machine.bus_write(map::kSlcr + slcr::kOcmConfig, 4, 0x1F);
    CHECK(soc->machine.host(kData) == soc->ddr + kData);
    CHECK_EQ(word(*soc, 0xFFFC0000 + kData), 0x600D600Du);
    // locked again, a write is dropped
    soc->machine.bus_write(map::kSlcr + slcr::kLock, 4, slcr::kLockKey);
    soc->machine.bus_write(map::kSlcr + slcr::kOcmConfig, 4, 0x10);
    CHECK(soc->machine.host(kData) == soc->ddr + kData);
}

TEST(zynq7000_bootrom_register_writes_reach_the_devices) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    const auto f = flash_image(programs::write_magic, std::size(programs::write_magic), 0, 0,
                               {{map::kUart1 + 0x18, 0x3E}, {map::kSlcr + 0x154, 0x00001402}});
    CHECK(soc.load_flash(f));
    CHECK(soc.reset().error == boot::Error::None);
    uint32_t v = 0;
    soc.machine.bus_read(map::kUart1 + 0x18, 4, &v);
    CHECK_EQ(v, 0x3Eu);
    CHECK_EQ(soc.slcr->get(0x154), 0x00001402u);  // written though the SLCR is locked again after
    CHECK(soc.slcr->locked());
}

TEST(zynq7000_bootrom_searches_past_a_bad_header) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    auto f = flash_image(programs::write_magic, std::size(programs::write_magic), 0, 0x8000);
    put(f, 0x24, 0);  // no identification at 0: the ROM goes on to 32 KB
    CHECK(soc.load_flash(f));
    const boot::Plan plan = soc.reset();
    CHECK(plan.error == boot::Error::None && plan.header == 0x8000);
    soc.machine.run_until(10'000);
    CHECK_EQ(word(soc, kData), 0x600D600Du);
}

TEST(zynq7000_bootrom_locks_down_on_a_bad_image) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    auto f = flash_image(programs::write_magic, std::size(programs::write_magic), 0x30000);  // start past 192 KB
    CHECK(soc.load_flash(f));
    const boot::Plan plan = soc.reset();
    CHECK(plan.error == boot::Error::StartOutsideOcm);
    CHECK_EQ(soc.slcr->get(slcr::kRebootStatus), 1u << 22 | 0x2108u);
    CHECK_EQ(soc.machine.core(0).state.pc, kLockdownLoop);
    soc.machine.run_until(10'000);
    CHECK_EQ(word(soc, kData), 0u);
    CHECK(soc.machine.core(0).state.pc >= kLockdownLoop && soc.machine.core(0).state.pc < kLockdownLoop + 8);
}

TEST(zynq7000_snapshot_restores_timers_and_gic) {
    // run, snapshot, run on; restore and run on again: the same interrupt count
    auto soc = booted(Engine::Block, programs::timer_irq);
    soc->machine.run_until(300'000);
    const auto snap = soc->machine.snapshot();
    soc->machine.run_until(700'000);
    const uint32_t first = word(*soc, kData);
    soc->machine.restore(snap);
    soc->machine.run_until(700'000);
    CHECK_EQ(word(*soc, kData), first);
}
