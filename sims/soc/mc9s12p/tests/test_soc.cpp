// The part as a whole: programs over the interrupts, the page window and the flash, on every engine; the ports; every
// register touched; snapshots.
#include <algorithm>
#include <random>
#include <string>

#include "bench.h"
#include "mc9s12p/registers.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::mc9s12p;
using hcs12::CpuEngine;

namespace {
constexpr CpuEngine kEngines[] = {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit};
}

TEST(a_timer_interrupt_through_the_vector_table) {
    for (const CpuEngine engine : kEngines) {
        Bench b(engine);
        b.at(0xC000, {0xCF, 0x40, 0x00,              // LDS #$4000
                      0x18, 0x03, 0x03, 0xE7, 0x00, 0x50,  // MOVW #999,TC0
                      0x18, 0x03, 0x03, 0xE7, 0x00, 0x5E,  // MOVW #999,TC7
                      0x4C, 0x40, 0x81,              // BSET TIOS,#$81
                      0x4C, 0x4C, 0x01,              // BSET TIE,#1
                      0x86, 0x08, 0x5A, 0x4D,        // LDAA #8; STAA TSCR2
                      0x86, 0x80, 0x5A, 0x46,        // LDAA #$80; STAA TSCR1
                      0x10, 0xEF,                    // CLI
                      0x3E, 0x20, 0xFD});            // WAI; BRA the WAI
        b.at(0xC100, {0x86, 0x01, 0x5A, 0x4E,        // LDAA #1; STAA TFLG1
                      0x72, 0x38, 0x00, 0x0B});      // INC $3800; RTI
        b.at(0xFFEE, {0xC1, 0x00});
        b.start();
        b.run_us(12'600);  // an 8 MHz bus: a match every 125 us
        CHECK_EQ(int(b.r(0x3800)), 100);
    }
}

TEST(the_page_window) {
    for (const CpuEngine engine : kEngines) {
        Bench b(engine);
        b.at(0x8000, {0x86, 0x0E, 0x0A});              // page $E: LDAA #$0E; RTC
        b.at(0xE000, {0x86, 0x0F, 0x0A});              // page $F at $A000: LDAA #$0F; RTC
        b.at(0xC000, {0xCF, 0x40, 0x00,                // LDS #$4000
                      0x4A, 0x80, 0x00, 0x0E,          // CALL $8000,$0E
                      0x7A, 0x38, 0x00,                // STAA $3800
                      0x4A, 0xA0, 0x00, 0x0F,          // CALL $A000,$0F
                      0x7A, 0x38, 0x01,                // STAA $3801
                      0x20, 0xFE});
        b.start();
        b.run_us(50);
        CHECK_EQ(int(b.r(0x3800)), 0x0E);
        CHECK_EQ(int(b.r(0x3801)), 0x0F);
        CHECK_EQ(int(b.r(0x0015)), 0x0E);
    }
}

TEST(a_page_the_part_does_not_have) {
    Bench b;
    b.w(0x0015, 0x04);
    b.r(0x8000);
    b.run_us(5);
    CHECK(b.soc.m.last_reset() == hcs12::ResetCause::IllegalAddress);
    CHECK_EQ(int(b.r(0x0015)), 0x0E);  // and the window is back
    b.r(0x8000);
    b.run_us(5);
    CHECK_EQ(b.soc.m.reset_count(), 2u);
}

TEST(moved_vectors) {
    Bench b;
    b.at(0xC000, {0xCF, 0x40, 0x00, 0x86, 0xC2, 0x7A, 0x01, 0x20, 0x3F, 0x20, 0xFE});  // IVBR = $C2; SWI
    b.at(0xC2F6, {0xC1, 0x00});
    b.at(0xC100, {0x72, 0x38, 0x00, 0x0B});
    b.start();
    b.run_us(50);
    CHECK_EQ(int(b.r(0x3800)), 1);
}

TEST(identification) {
    Bench b;
    CHECK_EQ(int(b.r16(0x001A)), 0x3980);
    CHECK_EQ(int(b.r(0x000B)), 0x80);
}

TEST(port_pins) {
    Bench b;
    CHECK_EQ(int(b.r(0x0240)), 0);
    b.w(0x0244, 0x03);  // pull-ups
    CHECK_EQ(int(b.r(0x0241)), 0x03);
    b.soc.ports->drive(Port::T, 0, false);
    CHECK_EQ(int(b.r(0x0240)), 0x02);
    b.w(0x0242, 0x80);
    b.w(0x0240, 0x81);
    CHECK_EQ(int(b.r(0x0240)), 0x82);  // the latch of the output, the pins of the inputs
    CHECK_EQ(int(b.soc.ports->pins(Port::T)), 0x82);
    b.soc.ports->release(Port::T, 0);
    CHECK_EQ(int(b.r(0x0241)), 0x83);
}

TEST(key_wake_up) {
    Bench b;
    b.soc.ports->drive(Port::J, 6, false);
    b.w(0x026F, 0xFF);
    b.w(0x026E, 0x40);
    CHECK_EQ(int(b.r(0x026F)), 0);
    b.soc.ports->drive(Port::J, 6, true);
    CHECK_EQ(int(b.r(0x026F)), 0);  // falling edges only
    b.soc.ports->drive(Port::J, 6, false);
    CHECK_EQ(int(b.r(0x026F)), 0x40);
    CHECK(b.soc.m.irq_lines() == uint64_t{1} << source_at(0xCE));
}

// Whatever is written anywhere in the register block, time goes on and nothing outside its rules happens.
TEST(random_register_accesses) {
    std::mt19937 random(1);
    const auto below = [&random](uint32_t n) { return uint32_t(random() % n); };
    Bench b;
    common::CanBus bus;
    b.soc.can->attach(bus);
    for (int k = 0; k < 200'000; k++) {
        const uint16_t address = uint16_t(below(0x400));
        if (below(3) == 0) {
            b.r(address);
        } else {
            b.w(address, uint8_t(random() & 0xFF));
        }
        if (below(8) == 0) {
            b.run_us(double(below(50)));
        }
    }
    CHECK(b.soc.m.now() > 0);
}

TEST(a_snapshot_goes_on_as_the_original_did) {
    Bench b;
    b.fast();
    b.w(0x0040, 0x81);
    b.w16(0x0050, 999);
    b.w(0x0046, 0x80);
    b.w(0x003B, 0x80);
    b.w(0x0075, 0x20);
    b.w(0x0015, 0x0F);
    b.run_us(777);
    const auto at = b.soc.m.snapshot();
    b.run_us(5000);
    const auto first = b.soc.m.snapshot();
    b.w(0x0015, 0x02);
    b.soc.m.restore(at);
    b.run_us(5000);
    const auto second = b.soc.m.snapshot();
    CHECK(first.devices == second.devices);
    CHECK(first.memory == second.memory);
    CHECK_EQ(first.cpu.cycles, second.cpu.cycles);
}

// The names the decompiler shows, against those the debugger reads the modules' registers by, which are without the module's.
TEST(a_register_has_one_address) {
    constexpr std::array<std::pair<Module, std::string_view>, 7> kDevices{{{Module::Ports, "ports"}, {Module::Mmc, "mmc"},
        {Module::Cpmu, "cpmu"}, {Module::Tim, "tim"}, {Module::Atd, "atd"}, {Module::Flash, "flash"}, {Module::Can, "can"}}};
    Bench b;
    size_t compared = 0;
    for (const auto& [module, name] : kDevices) {
        const auto* const device = dynamic_cast<hcs12::Periph*>(b.soc.m.find(name));
        CHECK(device != nullptr);
        if (device == nullptr) {
            continue;
        }
        for (const hcs12::DeviceRegister& r : device->registers()) {
            const auto window = std::ranges::find_if(kWindows, [&](const auto& w) {
                return w.module == module && r.offset >= w.offset && r.offset < w.offset + w.size;
            });
            CHECK(window != kWindows.end());
            const uint32_t address = window->base + r.offset - window->offset;
            const auto named = std::ranges::find(kRegisterNames, address, &NamedRegister::address);
            const bool same = named != kRegisterNames.end() && named->name.ends_with(r.name) && named->bytes == r.bytes;
            mctest::check(same, std::string(name) + "." + std::string(r.name) + " at " + std::to_string(address) + " is " +
                                    (named != kRegisterNames.end() ? std::string(named->name) : "nothing"));
            compared++;
        }
    }
    CHECK(compared > 70);
}
