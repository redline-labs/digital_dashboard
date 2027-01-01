// Monitor mode from the host's end of the wire: how it is entered, what the security hides, every command, and the
// model against a part's own ROM.
//
// What the host puts on PTA0 is a list of times and levels (Script), and the chip sees the level of the very cycle in
// which it looks. So the same script can be played to the model and to the ROM, and every edge they answer with has to
// come in the same cycle.
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "gz60/clocks.h"
#include "gz60/soc.h"
#include "hc08/image.h"
#include "mctest/options.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::gz60;
using hc08::CpuEngine;
using hc08::ResetCause;

namespace {

const mctest::Option kMonitorRom{"monitor-rom", "S-records of an MC68HC908GZ60 that include its monitor ROM"};

constexpr uint32_t kBit = Monitor::kCyclesPerBit;
constexpr int kBreak = -2;
constexpr int kNothing = -1;
using Code = std::array<uint8_t, 8>;
constexpr Code kTheCode{1, 2, 3, 4, 5, 6, 0x90, 0x00};
constexpr uint16_t kProgram = 0x9000;
constexpr uint16_t kBlank = 0xFFFF;
constexpr Code kErased{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct Change {
    uint64_t tick;
    bool high;
    friend bool operator==(const Change&, const Change&) = default;
};
using Script = std::vector<Change>;

// Port A, with PTA0 at the host's level at the moment of the access.
class HostWire final : public hc08::Periph {
   public:
    explicit HostWire(Ports& ports) : hc08::Periph("host"), ports_(ports) {
    }
    Script script;
    bool high_at(uint64_t tick) const {
        const auto next = std::ranges::upper_bound(script, tick, {}, &Change::tick);
        return next == script.begin() || std::prev(next)->high;
    }

   protected:
    uint8_t rd(uint16_t) override {
        ports_.set_input(Port::A, uint8_t((ports_.input(Port::A) & ~1) | (high_at(m->now()) ? 1 : 0)));
        return ports_.read(0);
    }
    void wr(uint16_t, uint8_t value) override {
        ports_.write(0, value);
    }

   private:
    Ports& ports_;
};

struct Setup {
    Code code = kTheCode;
    uint16_t reset_vector = kProgram;
    bool test_voltage = true;
    uint8_t port_a = 0x01;
    uint8_t port_b = 0x11;
    CpuEngine engine = hc08::kDefaultCpuEngine;
    const std::vector<uint8_t>* rom = nullptr;
    bool never_hide_flash = false;  // as it is with a ROM
};

struct Chip {
    Gz60 soc;
    hc08::Machine& m = soc.m;
    std::shared_ptr<HostWire> wire = std::make_shared<HostWire>(*soc.ports);
    std::vector<Change> edges;  // what the chip did to the line
    size_t seen = 0;

    explicit Chip(const Setup& setup = {}) : soc({.engine = setup.engine}) {
        m.add(wire);
        m.map(0x0000, 1, *wire);
        if (setup.rom != nullptr) {
            soc.monitor->run_rom(*setup.rom);
        }
        if (setup.never_hide_flash) {
            soc.monitor->never_hide_flash();
        }
        std::ranges::copy(setup.code, m.mem.bytes.begin() + Monitor::kCode);
        m.mem.bytes[0xFFFE] = uint8_t(setup.reset_vector >> 8);
        m.mem.bytes[0xFFFF] = uint8_t(setup.reset_vector & 0xFF);
        m.mem.bytes[0x9000] = 0x20;  // BRA *
        m.mem.bytes[0x9001] = 0xFE;
        m.mem.bytes[0x8000] = 0x5A;
        for (size_t a = 0x50; a < 0x90; a++) {
            m.mem.bytes[a] = uint8_t(a * 3);
        }
        soc.ports->set_input(Port::A, setup.port_a);
        soc.ports->set_input(Port::B, setup.port_b);
        soc.ports->set_input(Port::C, 0x80);  // the ROM looks at PTC7 for the slow way in, which there is not
        soc.ports->on_drive = [this](Port port, uint8_t level, uint8_t ddr, uint64_t now) {
            const bool high = (ddr & 1) == 0 || (level & 1) != 0;
            if (port == Port::A && high != (edges.empty() || edges.back().high)) {
                edges.push_back({now, high});
            }
        };
        soc.monitor->set_test_voltage(setup.test_voltage);
        m.reset(ResetCause::PowerOn);
    }

    void run(uint64_t cycles) {
        m.run_until(m.now() + cycles * m.ticks_per_cycle());
    }

    // ------------------------------------------------------------ the host
    void line(bool high, uint64_t cycles) {
        // a tick on: what the chip did in this one it has done already, and a replay has to see the same
        wire->script.push_back({m.now() + 1, high});
        run(cycles);
    }
    void put(unsigned byte, uint32_t bit = kBit, bool stop = true) {
        line(false, bit);
        for (unsigned k = 0; k < 8; k++) {
            line(((byte >> k) & 1) != 0, bit);
        }
        line(stop, bit);
        if (!stop) {
            line(true, bit);
        }
    }
    bool chip_high_at(uint64_t tick) const {
        const auto next = std::ranges::upper_bound(edges, tick, {}, &Change::tick);
        return next == edges.begin() || std::prev(next)->high;
    }
    // the next byte from the chip, or kBreak, or kNothing for a while
    int get() {
        for (int k = 0; k < 40 && seen >= edges.size(); k++) {
            run(kBit);
        }
        if (seen >= edges.size()) {
            return kNothing;
        }
        const uint64_t start = edges[seen].tick;
        const uint64_t bit = uint64_t{kBit} * m.ticks_per_cycle();
        m.run_until(start + bit * 21 / 2);
        int value = 0;
        for (unsigned k = 0; k < 8; k++) {
            value |= chip_high_at(start + bit * (3 + 2 * k) / 2) ? 1 << k : 0;
        }
        const bool stop = chip_high_at(start + bit * 19 / 2);
        if (!stop) {
            run(kBit);
        }
        while (seen < edges.size() && edges[seen].tick < start + bit * 21 / 2) {
            seen++;
        }
        return stop ? value : kBreak;
    }
    bool echo(unsigned byte) {
        put(byte);
        return get() == int(byte);
    }
    bool echo(std::initializer_list<unsigned> bytes) {
        return std::ranges::all_of(bytes, [this](unsigned byte) { return echo(byte); });
    }
    // true if the chip took all eight and answered with its break
    bool send_code(const Code& code) {
        return std::ranges::all_of(code, [this](uint8_t byte) { return echo(byte); }) && get() == kBreak;
    }
    int read(uint16_t at) {
        return echo({0x4Au, unsigned{at} >> 8, at & 0xFFu}) ? get() : kNothing;
    }
    bool write(uint16_t at, uint8_t value) {
        const bool ok = echo({0x49u, unsigned{at} >> 8, at & 0xFFu, value});
        run(13 * kBit);
        return ok;
    }
    int read_sp() {
        if (!echo(0x0C)) {
            return kNothing;
        }
        const int high = get();
        return (high << 8) | get();
    }
    // Puts a program in RAM at $0050 and RUNs it, by way of the PC on the stack.
    bool start(std::initializer_list<uint8_t> program) {
        uint16_t at = 0x0050;
        for (const uint8_t byte : program) {
            if (!write(at++, byte)) {
                return false;
            }
        }
        const int sp = read_sp();
        return sp > 0 && write(uint16_t(sp + 4), 0x00) && write(uint16_t(sp + 5), 0x50) && echo(0x28);
    }
    uint8_t ram(uint16_t at) {
        return m.peek(at);
    }
};

// What a RAM program does: erases FLASH-1, which needs no reading of it.
constexpr std::initializer_list<uint8_t> kMassErase{
    0xA6, 0x06, 0xC7, 0xFF, 0x88,  // LDA #ERASE|MASS, STA FL1CR
    0xC7, 0x80, 0x00,              // STA $8000
    0xA6, 0x0E, 0xC7, 0xFF, 0x88,  // LDA #..|HVEN, STA FL1CR
    0x4F, 0xC7, 0xFF, 0x88,        // CLRA, STA FL1CR
    0x20, 0xFE,                    // BRA *
};

std::vector<uint8_t> the_rom() {
    std::vector<uint8_t> rom;
    if (kMonitorRom.value().empty()) {
        return rom;
    }
    rom.assign(Monitor::kRomEnd - Monitor::kRom, 0);
    size_t found = 0;
    for (const hc08::ImageSegment& s : hc08::load_srec_file(kMonitorRom.value()).segments) {
        for (size_t k = 0; k < s.bytes.size(); k++) {
            const size_t at = s.address + k;
            if (at >= Monitor::kRom && at < Monitor::kRomEnd) {
                rom[at - Monitor::kRom] = s.bytes[k];
                found++;
            }
        }
    }
    mctest::check(found == rom.size(), "the image has all of the monitor ROM");
    return rom;
}

}  // namespace

// ------------------------------------------------------------------------------------------------- getting in

TEST(monitor_is_entered_by_the_pins_and_a_blank_vector_or_the_test_voltage) {
    struct Case {
        Setup setup;
        bool in;
    };
    const Case cases[] = {
        {{.reset_vector = kBlank, .test_voltage = false}, true},
        {{.reset_vector = kBlank, .test_voltage = false, .port_b = 0x00}, true},  // port B does not matter then
        {{.reset_vector = kBlank, .test_voltage = false, .port_a = 0x00}, false},
        {{.reset_vector = kBlank, .test_voltage = false, .port_a = 0x03}, false},
        {{.test_voltage = false}, false},
        {{.reset_vector = 0x90FF, .test_voltage = false}, false},
        {{.reset_vector = 0xFF90, .test_voltage = false}, false},
        {{}, true},
        {{.port_b = 0x01}, true},
        {{.port_b = 0x10}, false},
        {{.port_b = 0x13}, false},
        {{.port_a = 0x00}, false},
        {{.port_a = 0x03}, false},
    };
    for (const Case& c : cases) {
        CHECK_EQ(Chip(c.setup).soc.monitor->active(), c.in);
    }
}

TEST(monitor_pick_of_the_clock) {
    CHECK_EQ(Chip({.port_b = 0x11}).m.bus_hz(), kCrystalHz / 4);
    CHECK_EQ(Chip({.port_b = 0x01}).m.bus_hz(), kCrystalHz / 2);
    CHECK_EQ(Chip({.reset_vector = kBlank, .test_voltage = false, .port_b = 0x01}).m.bus_hz(), kCrystalHz / 4);
    Chip fast({.port_b = 0x01});
    CHECK(fast.send_code(kTheCode));
    fast.soc.ports->set_input(Port::A, 0);
    fast.m.reset(ResetCause::Pin);  // and it goes with the mode
    CHECK_EQ(fast.m.bus_hz(), kCrystalHz / 4);
}

TEST(monitor_keeps_the_cop_off) {
    Chip chip;
    chip.soc.cop->set_enabled(true);
    chip.run(600'000);
    CHECK_EQ(chip.m.reset_count(), 1);
    chip.soc.monitor->set_test_voltage(false);  // only the voltage does, with this way in
    chip.run(600'000);
    CHECK(chip.m.reset_count() > 1);

    Chip blank({.reset_vector = kBlank, .test_voltage = false});
    blank.soc.cop->set_enabled(true);
    blank.run(600'000);
    CHECK_EQ(blank.m.reset_count(), 1);
}

TEST(monitor_is_not_overwritten_by_a_dump_with_the_rom) {
    Chip chip;
    hc08::Image image;
    image.segments.push_back({.address = 0xFE20, .bytes = std::vector<uint8_t>(0x0168, 0x9D)});
    hc08::load_image(chip.m.mem, image);
    CHECK_EQ(chip.m.mem.bytes[0xFF80], 0x9D);  // the flash behind it, as ever
    chip.m.reset(ResetCause::PowerOn);
    CHECK(chip.send_code(kTheCode));
}

TEST(monitor_rom_entered_outside_monitor_mode_resets) {
    Chip chip({.test_voltage = false});
    chip.m.mem.bytes[0x0050] = 0xCC;  // JMP $FF00
    chip.m.mem.bytes[0x0051] = 0xFF;
    chip.m.mem.bytes[0x0052] = 0x00;
    chip.m.cpu.pc = 0x0050;
    chip.run(100);
    CHECK_EQ(chip.m.reset_count(), 2);
    CHECK(chip.m.reset_cause() == ResetCause::IllegalOpcode);
    CHECK_EQ(chip.m.cpu.pc, 0x9000);
}

// ------------------------------------------------------------------------------------------------- security

TEST(monitor_code_opens_the_flash_until_power_off) {
    for (const CpuEngine engine : {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit}) {
        Chip chip({.engine = engine});
        CHECK(!chip.soc.monitor->unlocked());
        CHECK(chip.send_code(kTheCode));
        CHECK(chip.soc.monitor->unlocked());
        CHECK_EQ(chip.ram(0x40), 0x7F);
        CHECK_EQ(chip.read(0x8000), 0x5A);

        chip.m.reset(ResetCause::Pin);
        chip.seen = chip.edges.size();
        CHECK(chip.send_code(kErased));
        CHECK_EQ(chip.ram(0x40), 0x3F);
        CHECK_EQ(chip.read(0x8000), 0x5A);

        chip.m.reset(ResetCause::PowerOn);
        chip.seen = chip.edges.size();
        CHECK(chip.send_code(kErased));
        CHECK_EQ(chip.read(0x8000), Monitor::kHidden);
    }
}

TEST(monitor_wrong_code_hides_the_flash_but_not_ram) {
    for (size_t wrong = 0; wrong < 8; wrong++) {
        Code code = kTheCode;
        code[wrong] ^= 0x10;
        Chip chip;
        CHECK(chip.send_code(code));
        CHECK(!chip.soc.monitor->unlocked());
        CHECK_EQ(chip.read(0x8000), Monitor::kHidden);
        CHECK_EQ(chip.read(0x1E20), Monitor::kHidden);
        CHECK_EQ(chip.read(0x0060), 0x20);
        CHECK_EQ(chip.m.peek(0x8000), 0x5A);  // a debugger sees it
    }
}

TEST(monitor_code_with_five_zeros_never_matches) {
    Chip four({.code = {0, 0, 0, 0, 5, 6, 0x90, 0x01}});
    CHECK(four.send_code({0, 0, 0, 0, 5, 6, 0x90, 0x01}));
    CHECK(four.soc.monitor->unlocked());
    Chip five({.code = {0, 0, 0, 0, 0, 6, 0x90, 0x01}});
    CHECK(five.send_code({0, 0, 0, 0, 0, 6, 0x90, 0x01}));
    CHECK(!five.soc.monitor->unlocked());
}

TEST(monitor_hidden_flash_does_not_run_or_read_from_a_program) {
    for (const CpuEngine engine : {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit}) {
        Chip reads({.engine = engine});
        CHECK(reads.send_code(kErased));
        // LDA $8000, STA $80, INC $81, BRA back
        CHECK(reads.start({0xC6, 0x80, 0x00, 0xB7, 0x80, 0x3C, 0x81, 0x20, 0xF7}));
        reads.run(50'000);
        CHECK_EQ(reads.ram(0x80), Monitor::kHidden);
        CHECK_EQ(reads.m.reset_count(), 1);

        Chip jumps({.engine = engine});
        CHECK(jumps.send_code(kErased));
        CHECK(jumps.start({0xCC, 0x90, 0x00}));
        jumps.run(20 * kBit);
        CHECK_EQ(jumps.m.reset_count(), 2);
        CHECK(jumps.m.reset_cause() == ResetCause::IllegalAddress);
        CHECK(jumps.soc.monitor->active());

        Chip open({.engine = engine});
        CHECK(open.send_code(kTheCode));
        CHECK(open.start({0xCC, 0x90, 0x00}));
        open.run(20 * kBit);
        CHECK_EQ(open.m.reset_count(), 1);
        CHECK_EQ(open.m.cpu.pc, 0x9000);
    }
}

TEST(monitor_hides_code_that_has_run_before) {
    for (const CpuEngine engine : {CpuEngine::Block, CpuEngine::Jit}) {
        Chip chip({.engine = engine});
        CHECK(chip.send_code(kTheCode));
        CHECK(chip.start({0xCC, 0x90, 0x00}));
        chip.run(20 * kBit);
        CHECK_EQ(chip.m.cpu.pc, 0x9000);
        chip.m.reset(ResetCause::PowerOn);
        chip.seen = chip.edges.size();
        CHECK(chip.send_code(kErased));
        CHECK(chip.start({0xCC, 0x90, 0x00}));
        chip.run(20 * kBit);
        CHECK(chip.m.reset_cause() == ResetCause::IllegalAddress);
    }
}

TEST(monitor_mass_erase_is_the_way_back_in) {
    Chip chip;
    CHECK(chip.send_code(kErased));
    CHECK(chip.start(kMassErase));
    chip.run(20 * kBit);
    CHECK_EQ(chip.m.peek(0x8000), 0xFF);
    chip.soc.monitor->set_test_voltage(false);  // now blank
    chip.m.reset(ResetCause::PowerOn);
    chip.seen = chip.edges.size();
    CHECK(chip.soc.monitor->active());
    CHECK(chip.send_code(kErased));
    CHECK(chip.soc.monitor->unlocked());
    CHECK_EQ(chip.read(0x8000), 0xFF);
}

// ------------------------------------------------------------------------------------------------- the commands

TEST(monitor_commands) {
    Chip chip;
    CHECK(chip.send_code(kTheCode));
    CHECK(chip.write(0x0070, 0xA5));
    CHECK_EQ(chip.read(0x0070), 0xA5);
    // IWRITE: the next address; IREAD: the next two
    CHECK(chip.echo({0x19, 0x11}));
    chip.run(13 * kBit);
    CHECK_EQ(chip.ram(0x71), 0x11);
    CHECK(chip.echo(0x1A));
    CHECK_EQ(chip.get(), 0x72 * 3 & 0xFF);
    CHECK_EQ(chip.get(), 0x73 * 3 & 0xFF);
    CHECK_EQ(chip.read_sp(), 0x00FA);
    // one it does not know: a break, and it goes on
    CHECK(chip.echo(0x08));
    CHECK_EQ(chip.get(), kBreak);
    CHECK_EQ(chip.read(0x0070), 0xA5);
}

TEST(monitor_break_calls_a_command_off) {
    Chip chip;
    CHECK(chip.send_code(kTheCode));
    CHECK(chip.echo({0x49, 0x00, 0x70, 0x77}));
    chip.line(false, 3 * kBit);
    chip.line(true, kBit);
    CHECK_EQ(chip.get(), kBreak);
    CHECK_EQ(chip.ram(0x70), 0x70 * 3 & 0xFF);

    // for eleven bits from the end of the echo, and no longer
    for (const uint32_t bits : {10u, 11u}) {
        Chip late;
        CHECK(late.send_code(kTheCode));
        CHECK(late.echo({0x49, 0x00, 0x70, 0x77}));
        late.m.run_until(late.edges.back().tick + uint64_t{(bits + 1) * kBit} * late.m.ticks_per_cycle());
        late.line(false, kBit);
        late.line(true, 0);
        CHECK_EQ(late.get(), bits == 10 ? kBreak : 0xFF);  // (then it is the start of a byte)
        CHECK_EQ(late.ram(0x70), bits == 10 ? 0x70 * 3 & 0xFF : 0x77);
    }
}

// What was measured on a part's ROM, for where there is none to compare with.
TEST(monitor_timing_and_leavings_of_the_rom) {
    Chip chip;
    CHECK(chip.send_code(kTheCode));
    const auto cycles = [&chip](uint64_t ticks) { return ticks / chip.m.ticks_per_cycle(); };
    const size_t n = chip.edges.size();
    CHECK_EQ(cycles(chip.edges[n - 2].tick - chip.edges[n - 3].tick), 913);  // the last echo's stop bit to the break
    CHECK_EQ(cycles(chip.edges[n - 1].tick - chip.edges[n - 2].tick), 2783);
    CHECK_EQ(cycles(chip.edges[1].tick - chip.edges[0].tick), 278);

    // a bit is one with 18 of its 24 samples, which are 10 cycles apart
    for (const uint32_t low : {60u, 70u}) {
        Chip other;
        CHECK(other.send_code(kTheCode));
        other.line(false, kBit);
        other.line(true, 100);
        other.line(false, low);
        other.line(true, 9 * kBit - 100 - low);
        CHECK_EQ(other.get(), low == 60 ? 0xFF : 0xFE);
    }

    // an address broken off: SP is two too high afterwards, and X is gone
    CHECK_EQ(chip.read(0x0070), 0x70 * 3 & 0xFF);
    CHECK(chip.echo({0x4A, 0x01}));
    chip.put(0x33, kBit, false);
    CHECK_EQ(chip.get(), kBreak);
    CHECK_EQ(chip.m.cpu.hx, 0x0100);
    CHECK_EQ(chip.read_sp(), 0x00FC);
}

TEST(monitor_run_takes_its_time) {
    Chip chip;
    CHECK(chip.send_code(kTheCode));
    CHECK(chip.write(0x00FA, 0x12));  // H, for the program
    CHECK(chip.write(0x00FE, 0x00));
    CHECK(chip.write(0x00FF, 0x50));
    chip.m.watch_pc(0x0050, true);
    chip.put(0x28);
    chip.run(40 * kBit);
    CHECK_EQ(chip.m.cpu.pc, 0x0050);
    CHECK_EQ(chip.m.cpu.h(), 0x12);
    CHECK_EQ((chip.m.now() - chip.edges.back().tick) / chip.m.ticks_per_cycle(), 3401);
}

TEST(monitor_run_and_swi_hand_the_chip_over_and_back) {
    for (const CpuEngine engine : {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit}) {
        Chip chip({.engine = engine});
        CHECK(chip.send_code(kTheCode));
        CHECK(chip.start({0xA6, 0x42, 0xB7, 0x80, 0x45, 0x12, 0x34, 0x83}));  // LDA #$42, STA $80, LDHX #$1234, SWI
        CHECK_EQ(chip.get(), kBreak);
        CHECK_EQ(chip.ram(0x80), 0x42);
        const int sp = chip.read_sp();
        CHECK_EQ(sp, 0x00FA);
        CHECK_EQ(chip.read(uint16_t(sp)), 0x12);  // H
        CHECK_EQ(chip.read(uint16_t(sp + 2)), 0x42);  // A
        CHECK_EQ(chip.read(uint16_t(sp + 3)), 0x34);  // X
        CHECK_EQ(chip.read(uint16_t(sp + 5)), 0x58);  // the PC, past the SWI
    }
}

TEST(monitor_pin_low_after_the_code_runs_ram) {
    Chip chip;
    chip.m.mem.bytes[0x41] = 0x20;  // BRA *
    chip.m.mem.bytes[0x42] = 0xFE;
    for (size_t k = 0; k < 7; k++) {
        CHECK(chip.echo(kTheCode[k]));
    }
    chip.put(kTheCode[7]);
    chip.wire->script.push_back({chip.m.now() + uint64_t{11 * kBit} * chip.m.ticks_per_cycle(), false});
    chip.run(20 * kBit);
    CHECK(chip.m.mode() == hc08::CpuMode::Run);
    CHECK_EQ(chip.m.cpu.pc, 0x0041);
    CHECK_EQ(chip.m.cpu.hx, 0xFFFE);
}

TEST(monitor_snapshot_in_the_middle_of_a_byte) {
    Chip chip;
    CHECK(chip.send_code(kErased));
    CHECK(chip.echo({0x4A, 0x80}));
    chip.put(0x00);
    chip.run(5 * kBit);  // it is echoing
    const hc08::Machine::Snapshot middle = chip.m.snapshot();
    const auto before = chip.edges;
    chip.run(60 * kBit);
    const auto after = chip.edges;
    CHECK(after.size() > before.size());

    chip.m.reset(ResetCause::PowerOn);
    chip.seen = chip.edges.size();
    CHECK(chip.send_code(kTheCode));  // another state altogether: the flash is open
    chip.edges = before;
    chip.m.restore(middle);
    CHECK_EQ(chip.m.read(0x8000), Monitor::kHidden);
    chip.run(60 * kBit);
    CHECK(chip.edges == after);
}

// ------------------------------------------------------------------------------------------------- against the ROM

namespace {

struct Play {
    Setup setup;
    Script script;
    uint64_t until = 0;
    std::vector<Change> edges;
    hc08::CpuState cpu;
    std::vector<uint8_t> ram;
};

// RAM but for what is at the stack pointer and below, where the ROM leaves return addresses.
std::vector<uint8_t> ram_of(const Chip& chip, uint16_t sp) {
    std::vector<uint8_t> ram(chip.m.mem.bytes.begin() + 0x40, chip.m.mem.bytes.begin() + 0x440);
    std::fill(ram.begin() + (0xD0 - 0x40), ram.begin() + (sp + 1 - 0x40), uint8_t{0});
    return ram;
}

Play result(const Setup& setup, const Chip& chip) {
    return {setup, chip.wire->script, chip.m.now(), chip.edges, chip.m.cpu, ram_of(chip, chip.m.cpu.sp)};
}

// Plays the script to the ROM. `program`: where a program was started that it ends with, whose registers count too.
void same_from_the_rom(const Play& model, const std::vector<uint8_t>& rom, std::optional<uint16_t> program = {}) {
    Setup setup = model.setup;
    setup.rom = &rom;
    Chip chip(setup);
    chip.wire->script = model.script;
    if (program) {
        chip.m.watch_pc(*program, true);
        chip.m.run_until(model.until + 1000);
    } else {
        chip.m.run_until(model.until);
    }
    const size_t common = std::min(chip.edges.size(), model.edges.size());
    for (size_t k = 0; k < common; k++) {
        if (!(chip.edges[k] == model.edges[k])) {
            mctest::check(false, "edge " + std::to_string(k) + ": model at " + std::to_string(model.edges[k].tick) + ", ROM at " +
                                     std::to_string(chip.edges[k].tick) + " ticks, previous " +
                                     std::to_string(k > 0 ? model.edges[k - 1].tick : 0));
            return;
        }
    }
    CHECK_EQ(model.edges.size(), chip.edges.size());
    const std::vector<uint8_t> ram = ram_of(chip, model.cpu.sp);
    for (size_t k = 0; k < ram.size(); k++) {
        if (ram[k] != model.ram[k]) {
            mctest::check(false, "RAM at " + std::to_string(0x40 + k) + ": model " + std::to_string(model.ram[k]) + ", ROM " +
                                     std::to_string(ram[k]) + ", SP " + std::to_string(model.cpu.sp));
        }
    }
    if (program) {
        CHECK_EQ(model.until, chip.m.now());
        CHECK_EQ(model.cpu.pc, chip.m.cpu.pc);
        CHECK_EQ(model.cpu.a, chip.m.cpu.a);
        CHECK_EQ(model.cpu.hx, chip.m.cpu.hx);
        CHECK_EQ(model.cpu.sp, chip.m.cpu.sp);
        CHECK_EQ(model.cpu.ccr, chip.m.cpu.ccr);
    }
}

// A host that mostly does as it should, and now and then sends a bad code, clocks a bit wrong, breaks in, glitches the
// line, or sends an opcode that is not in the data sheet.
struct Session {
    std::mt19937 random;
    Chip chip;
    std::array<unsigned, 8> done{};  // by kind of action

    Session(unsigned seed, const Setup& setup) : random(seed), chip(setup) {
    }

    unsigned below(unsigned n) {
        return std::uniform_int_distribution<unsigned>(0, n - 1)(random);
    }
    // false: the chip answered with something else, and is at its next command
    bool byte(unsigned value, bool address = false) {
        chip.run(below(700));
        unsigned how = below(40);
        if (next_is_the_roms() || (address && how >= 2)) {
            how = 40;  // taken for an IREAD, or for another address, it could lead to what only the ROM has
        }
        switch (how) {
            case 0:
                chip.put(value, kBit, false);  // no stop bit
                break;
            case 1:
                chip.line(false, 10 * kBit + below(3000));
                chip.line(true, kBit);
                break;
            case 2:
                chip.line(false, 1 + below(200));  // shorter than half a bit, or about that
                chip.line(true, kBit * 3);
                chip.put(value, kBit);
                break;
            case 3: chip.put(value, 250 + below(60)); break;
            default: chip.put(value, 272 + below(13)); break;
        }
        return chip.get() == int(value);
    }
    void rest() {
        if (below(6) == 0) {
            chip.run(below(12 * kBit));
            chip.line(false, 1 + below(600));
            chip.line(true, kBit);
        }
        while (chip.get() != kNothing) {
        }
    }
    void address(unsigned opcode) {
        const unsigned at = 0x0050 + below(0x70);
        if (byte(opcode) && byte(at >> 8, true) && byte(at & 0xFF, true) && (opcode & 1) != 0) {
            byte(below(256));
        }
    }
    // The next IREAD would return what the model does not have: the ROM, or the ROM's leavings below SP.
    bool next_is_the_roms() const {
        const uint16_t hx = chip.m.cpu.hx;
        return (hx >= Monitor::kRom - 2 && hx < Monitor::kRomEnd) || (hx >= 0xD0 - 2 && hx < chip.m.cpu.sp);
    }
    void command() {
        const unsigned kind = below(8);
        if (next_is_the_roms() && (kind == 2 || kind == 5)) {
            return;
        }
        done[kind]++;
        switch (kind) {
            case 0: address(0x4A); break;
            case 1: address(0x49); break;
            case 2: byte(0x1A); break;
            case 3:
                // (after a write or read, so that it is at a place the script may write)
                address(0x49);
                rest();
                if (chip.m.cpu.hx >= 0x50 && chip.m.cpu.hx < 0xC0 && byte(0x19)) {
                    byte(below(256));
                }
                break;
            case 4: byte(0x0C); break;
            case 5: {
                // any opcode that neither writes nor is RUN
                const unsigned opcode = below(256) & ~1u;
                if ((opcode | 0x08) != 0x28 && (opcode & 0x40) == 0) {
                    byte(opcode);
                } else if ((opcode & 0x40) != 0) {
                    address(opcode);
                }
                break;
            }
            case 6: address(0x42); break;
            case 7: address(0x41); break;
        }
        rest();
    }
};

}  // namespace

TEST(monitor_answers_as_the_rom_does) {
    const std::vector<uint8_t> rom = the_rom();
    if (rom.empty()) {
        mctest::skip("no --monitor-rom");
        return;
    }
    std::array<unsigned, 8> done{};
    const int failures_before = mctest::failures();
    for (unsigned seed = 0; seed < 400; seed++) {
        Setup setup;
        setup.never_hide_flash = true;
        setup.port_b = (seed & 1) != 0 ? 0x01 : 0x11;
        std::mt19937 random(seed);
        for (uint8_t& b : setup.code) {
            b = uint8_t(random() % 3 == 0 ? 0 : random());
        }
        if (seed % 5 == 0) {
            setup.reset_vector = kBlank;
            setup.test_voltage = false;
        }
        Session s(seed, setup);
        Code code = setup.code;
        if (seed % 3 == 0) {
            code[random() % 8] ^= uint8_t(1u << (random() % 8));
        }
        for (const uint8_t b : code) {
            if (!s.byte(b)) {
                break;
            }
        }
        s.rest();
        for (int k = 0; k < 12; k++) {
            s.command();
        }
        for (size_t k = 0; k < done.size(); k++) {
            done[k] += s.done[k];
        }
        same_from_the_rom(result(setup, s.chip), rom);
        if (mctest::failures() > failures_before) {
            mctest::check(false, "seed " + std::to_string(seed) + ", HX " + std::to_string(s.chip.m.cpu.hx) + ", SP " + std::to_string(s.chip.m.cpu.sp));
            return;
        }
    }
    for (const unsigned n : done) {
        CHECK(n > 100);
    }
}

TEST(monitor_runs_a_program_as_the_rom_does) {
    const std::vector<uint8_t> rom = the_rom();
    if (rom.empty()) {
        mctest::skip("no --monitor-rom");
        return;
    }
    const Setup setup;
    Chip chip(setup);
    CHECK(chip.send_code(kTheCode));
    const int sp = chip.read_sp();
    CHECK(chip.write(uint16_t(sp + 0), 0x12));  // H, CCR, A, X
    CHECK(chip.write(uint16_t(sp + 1), 0x6A));
    CHECK(chip.write(uint16_t(sp + 2), 0x34));
    CHECK(chip.write(uint16_t(sp + 3), 0x56));
    CHECK(chip.write(uint16_t(sp + 4), 0x00));
    CHECK(chip.write(uint16_t(sp + 5), 0x50));
    chip.m.watch_pc(0x0050, true);
    CHECK(chip.echo(0x28));
    chip.run(20 * kBit);
    CHECK_EQ(chip.m.cpu.pc, 0x0050);
    CHECK_EQ(chip.m.cpu.hx, 0x1256);
    same_from_the_rom(result(setup, chip), rom, 0x0050);
}

TEST(monitor_goes_to_ram_as_the_rom_does) {
    const std::vector<uint8_t> rom = the_rom();
    if (rom.empty()) {
        mctest::skip("no --monitor-rom");
        return;
    }
    for (const Code& sent : {kTheCode, kErased}) {
        const Setup setup;
        Chip chip(setup);
        for (size_t k = 0; k < 7; k++) {
            CHECK(chip.echo(sent[k]));
        }
        chip.put(sent[7]);
        chip.wire->script.push_back({chip.m.now() + uint64_t{12 * kBit} * chip.m.ticks_per_cycle(), false});
        chip.m.watch_pc(0x0041, true);
        chip.run(20 * kBit);
        CHECK_EQ(chip.m.cpu.pc, 0x0041);
        same_from_the_rom(result(setup, chip), rom, 0x0041);
    }
}

TEST(monitor_takes_an_swi_as_the_rom_does) {
    const std::vector<uint8_t> rom = the_rom();
    if (rom.empty()) {
        mctest::skip("no --monitor-rom");
        return;
    }
    const Setup setup;
    Chip chip(setup);
    CHECK(chip.send_code(kTheCode));
    CHECK(chip.start({0xA6, 0x42, 0x45, 0x12, 0x34, 0x83}));  // LDA #$42, LDHX #$1234, SWI
    CHECK_EQ(chip.get(), kBreak);
    const int sp = chip.read_sp();
    for (int k = 0; k < 6; k++) {
        CHECK(chip.read(uint16_t(sp + k)) >= 0);
    }
    same_from_the_rom(result(setup, chip), rom);
}
