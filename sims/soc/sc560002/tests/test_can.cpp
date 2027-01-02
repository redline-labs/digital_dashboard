// The two CAN modules on a machine: what the chip adds to the FlexCAN of peripherals/flexcan, which has its own tests.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/can_bus.h"
#include "common/faults.h"
#include "mcore/assembler.h"
#include "mcore/machine.h"
#include "mctest/test.h"
#include "sc560002/can.h"

using namespace sim;
using namespace sim::mcore::encode;
using common::BusFault;
using mcore::BadAccessKind;
using mcore::Engine;
using sc560002::CanInterruptSources;
using sc560002::CanModule;
using sc560002::FlexCan;
using sc560002::kCanModules;

namespace {

constexpr std::array kEngines = {Engine::Interpreter, Engine::Block, Engine::Jit};
constexpr uint32_t kCode = 0x1000;
constexpr uint32_t kHandler = 0x2000;         // every vector's: it spins
constexpr uint32_t kControl = 0x091B2006;  // CR: 500 kbit/s from the system clock
constexpr uint32_t kRun = 0x0001;
constexpr uint32_t kFreeze = 0x5001;

enum Register : uint32_t {
    kMcr = 0x00,
    kMaxmb = 0x02,
    kCr = 0x04,
    kTimer = 0x08,
    kEsr = 0x20,
    kImrl = 0x28,
    kIfrl = 0x30,
    kBuffer = 0x80,
    kMasks = 0x880
};

struct Lines final : common::IrqSink {
    std::array<bool, 64> level{};
    void set_line(int source, bool on) override {
        level.at(size_t(source)) = on;
    }
    std::vector<int> raised() const {
        std::vector<int> sources;
        for (size_t i = 0; i < level.size(); i++) {
            if (level[i]) {
                sources.push_back(int(i));
            }
        }
        return sources;
    }
};

struct Other final : common::CanNode {
    size_t heard = 0;
    bool receive(const common::CanFrame&, const CanNode&, uint64_t) override {
        heard++;
        return true;
    }
};

struct Bench {
    explicit Bench(const CanModule& module, Engine engine = Engine::Block, std::vector<uint16_t> program = {br(0, 0)})
        : base(module.base),
          buffers(module.variant.buffers),
          machine({.code_size = 0x1'0000, .engine = engine}),
          can(std::make_shared<FlexCan>("can", module, machine.cfg.tick_hz)) {
        std::vector<uint8_t> rom(0x1'0000);
        for (uint32_t vector = 0; vector < 64; vector++) {
            mcore::store_be32(&rom[4 * vector], kHandler);
        }
        mcore::store_be16(&rom[kHandler], br(0, 0));
        for (size_t i = 0; i < program.size(); i++) {
            mcore::store_be16(&rom[kCode + 2 * i], program[i]);
        }
        machine.mem.add_rom(0, rom, "flash");
        machine.set_code(rom);
        machine.add(can, FlexCan::placement(module));
        can->connect_irq(lines);
        can->controller().attach(bus);
        bus.attach(other);
        machine.cpu.write_psr(mcore::psr::kS | mcore::psr::kEe);
        machine.set_pc(kCode);
    }

    uint32_t read(uint32_t offset, unsigned size = 4) {
        return machine.mem.read(base + offset, size);
    }
    void write(uint32_t offset, uint32_t value, unsigned size = 4) {
        machine.mem.write(base + offset, size, value);
    }
    void run_to_us(double us) {
        machine.run_until(uint64_t(std::llround(us * double(machine.cfg.tick_hz) / 1e6)));
        can->sync(machine.now());
    }
    void start(uint32_t control = kControl) {
        write(kMcr, kFreeze, 2);
        write(kCr, control);
        write(kMcr, kRun, 2);
        write(kMaxmb, uint32_t(buffers) - 1, 2);
    }
    void send(uint32_t mb, uint32_t id) {
        write(kBuffer + 16 * mb + 4, id << 18);
        write(kBuffer + 16 * mb, 0x0C08, 2);
    }

    uint32_t base;
    size_t buffers;
    mcore::Machine machine;
    std::shared_ptr<FlexCan> can;
    common::CanBus bus;
    Lines lines;
    Other other;
};

using Sources = std::vector<int>;

bool throws(auto action) {
    try {
        action();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

}  // namespace

// ---- registers

TEST(can_out_of_reset) {
    for (const CanModule& module : kCanModules) {
        Bench b(module);
        CHECK_EQ(b.read(kMcr, 2), 0xD890u);
        b.write(kMcr, 0x5000, 2);  // enabled, still frozen
        CHECK_EQ(b.read(kMcr, 2) & 0x0110, 0x0100u);
        b.write(kMcr, 0x70A3, 2);  // bits 0x2022 are not there
        CHECK_EQ(b.read(kMcr, 2) & 0x20A3, 0x0081u);

        b.can->set_enabled_out_of_reset(true);
        CHECK_EQ(b.read(kMcr, 2), 0x5980u);
        b.machine.reset(0);
        CHECK_EQ(b.read(kMcr, 2), 0x5980u);
        b.can->set_enabled_out_of_reset(false);
        b.machine.reset(0);
        CHECK_EQ(b.read(kMcr, 2), 0xD890u);
    }
}

// 64 and 32 buffers, each with its mask. Between and behind them nothing is stored; a window's rest has no registers.
TEST(can_register_files) {
    for (const CanModule& module : kCanModules) {
        Bench b(module);
        b.start();
        b.write(kMcr, kFreeze, 2);
        b.run_to_us(10);
        const uint32_t count = uint32_t(module.variant.buffers);
        CHECK_EQ(count, module.base == 0xDD0000 ? 64u : 32u);
        b.write(kBuffer + 16 * (count - 1) + 8, 0x1234'5678);
        b.write(kMasks + 4 * (count - 1), 0x1FFC'0000);
        CHECK_EQ(b.read(kBuffer + 16 * (count - 1) + 8), 0x1234'5678u);
        CHECK_EQ(b.read(kMasks + 4 * (count - 1)), 0x1FFC'0000u);
        b.write(kBuffer + 16 * count + 8, 0x1234'5678);
        CHECK_EQ(b.read(kBuffer + 16 * count + 8), 0u);

        CHECK_EQ(b.machine.mem.bad_accesses.count(), 0u);
        CHECK_EQ(b.read(0x980), 0u);
        b.write(0xFFFC, 1);
        CHECK_EQ(b.machine.mem.bad_accesses.count(BadAccessKind::BeyondRegisters), 2u);
        CHECK_EQ(b.can->peek(0x980, 4), 0u);
        CHECK_EQ(b.machine.mem.bad_accesses.count(), 2u);

        uint32_t ends = 0;
        for (const mcore::DeviceRegister& r : b.can->registers()) {
            const uint32_t end = r.offset + uint32_t(r.count - 1) * r.stride + r.width;
            ends = std::max(ends, end);
        }
        CHECK_EQ(ends, kMasks + 4 * count);
    }
}

// Measured: MCR is for supervisors only, and with its SUPV set so is every other register.
TEST(can_refuses_a_user) {
    for (const Engine engine : kEngines) {
        for (const CanModule& module : kCanModules) {
            for (const bool supervisor_only : {false, true}) {
                for (const uint32_t offset : {uint32_t(kMcr), uint32_t(kCr), uint32_t(kBuffer)}) {
                    for (const bool store : {false, true}) {
                        const uint16_t access = store ? st(2, 3, 0) : ld(2, 3, 0);
                        Bench b(module, engine, {access, br(2, 2)});
                        b.write(kMcr, supervisor_only ? 0x0081 : 0x0001, 2);
                        b.write(kCr, kControl);
                        b.write(kBuffer, 0x0400'0000);
                        const uint32_t before = b.can->peek(offset, 4);
                        b.machine.cpu.write_psr(mcore::psr::kEe);
                        b.machine.cpu.r[3] = module.base + offset;
                        b.machine.cpu.r[2] = 0x55;
                        b.machine.run_until(10'000);

                        const bool refused = supervisor_only || offset == kMcr;
                        CHECK_EQ(b.machine.cpu.pc, refused ? kHandler : kCode + 2);
                        CHECK_EQ(b.machine.mem.bad_accesses.count(BadAccessKind::UserToSupervisor), refused ? 1u : 0u);
                        CHECK_EQ(b.machine.cpu.r[2], refused || store ? 0x55u : before);
                        if (refused) {
                            CHECK_EQ(b.machine.cpu.cr[mcore::control::kEpc], kCode);
                            CHECK_EQ(b.can->peek(offset, 4), before);
                        }
                    }
                }
            }
        }
    }
}

// ---- interrupts

TEST(can_interrupts_have_their_own_sources) {
    for (const CanModule& module : kCanModules) {
        const CanInterruptSources& s = module.sources;
        Bench b(module);
        b.start();
        b.run_to_us(100);
        b.send(16, 0x760);
        b.run_to_us(500);
        CHECK_EQ(b.read(kIfrl), 1u << 16);
        CHECK(b.lines.raised().empty());  // its bit in IMRL is clear
        b.write(kImrl, 1u << 16);
        CHECK(b.lines.raised() == Sources{s.buffers});
        b.write(kIfrl, 1u << 16);
        CHECK(b.lines.raised().empty());
        b.write(kImrl, 0);

        b.write(kCr, kControl | 0x4000);  // ERRMSK
        b.send(16, 0x760);
        b.run_to_us(1000);
        CHECK(b.lines.raised().empty());  // (a good frame)
        b.bus.set_faults({{.mode = BusFault::Mode::Open, .start_s = 0.0011, .end_s = 0.002}});
        b.run_to_us(1100);
        b.send(16, 0x760);
        b.run_to_us(1500);
        CHECK(b.lines.raised() == Sources{s.error});
        b.write(kEsr, 0x2);
        CHECK(b.lines.raised().empty());

        b.write(kCr, kControl | 0x8000 | 0x40);  // BOFFMSK, and no recovery
        b.can->controller().set_transceiver(false, b.machine.now());
        b.send(16, 0x760);
        b.run_to_us(4000);
        CHECK(b.lines.raised() == Sources{s.bus_off});
        b.write(kEsr, 0x4);
        CHECK(b.lines.raised().empty());
    }
}

TEST(can_wake_up_has_its_own_source) {
    for (const CanModule& module : kCanModules) {
        Bench b(module);
        b.write(kMcr, 0x8000 | 0x0400 | 0x0040, 2);  // disabled, WAKMSK, SLFWAK
        b.run_to_us(100);
        common::CanFrame frame;
        frame.id = 0x0AA;
        b.bus.send(b.other, frame, b.machine.now());
        b.run_to_us(500);
        CHECK_EQ(b.read(kEsr) & 1, 1u);
        CHECK(b.lines.raised().empty());
        b.write(kMcr, 0x0400 | 0x0040, 2);
        CHECK(b.lines.raised() == Sources{module.sources.wake});
    }
}

// ---- time

// Driven by its events under a program that only spins, and again from a snapshot.
TEST(can_sends_while_the_program_runs) {
    for (const Engine engine : kEngines) {
        Bench b(kCanModules[0], engine);
        uint64_t sent_at = 0;
        b.can->controller().on_sent = [&](const auto& sent) { sent_at = sent.time; };
        b.start();
        b.run_to_us(100);
        b.send(3, 0x123);
        const auto before = b.machine.snapshot();
        b.machine.run_until(120 * 240);
        CHECK_EQ(b.other.heard, 0u);
        b.machine.run_until(500 * 240);
        CHECK_EQ(b.other.heard, 1u);
        CHECK_EQ(b.read(kIfrl), 1u << 3);
        const uint64_t first = std::exchange(sent_at, 0);
        CHECK(first > 300 * 240 && first < 380 * 240);

        b.machine.restore(before);
        CHECK_EQ(b.read(kIfrl), 0u);
        b.machine.run_until(500 * 240);
        CHECK_EQ(sent_at, first);
    }
}

// The bit clock is the system clock's, or the 8 MHz oscillator's whatever the system clock is.
TEST(can_follows_the_system_clock) {
    Bench b(kCanModules[1]);
    b.start();
    CHECK_EQ(b.can->controller().bit_rate(), 500'000u);
    b.machine.set_core_clock(40'000'000);
    CHECK_EQ(b.can->controller().bit_rate(), 250'000u);

    Bench oscillator(kCanModules[1]);
    oscillator.start(0x001B0006);
    CHECK_EQ(oscillator.can->controller().bit_rate(), 500'000u);
    oscillator.machine.set_core_clock(40'000'000);
    CHECK_EQ(oscillator.can->controller().bit_rate(), 500'000u);

    Bench slow(kCanModules[1]);
    slow.machine.set_core_clock(40'000'000);  // before CR is taken
    slow.start();
    CHECK_EQ(slow.can->controller().bit_rate(), 250'000u);
}

TEST(can_refuses_another_machines_tick) {
    mcore::Machine machine({.code_size = 0x1000});
    const auto can = std::make_shared<FlexCan>("can", kCanModules[0], machine.cfg.tick_hz / 2);
    CHECK(throws([&] {
        machine.add(can, FlexCan::placement(kCanModules[0]));
        machine.set_core_clock(40'000'000);
    }));
}

// Measured, with the code cache off: 6 cycles for a load from a message buffer, 5 from a register below them, 5 for
// any store.
TEST(can_buffer_reads_take_a_cycle_more) {
    constexpr size_t kAccesses = 8;
    const auto cycles = [](const CanModule& module, Engine engine, uint32_t offset, bool store) {
        std::vector<uint16_t> program(kAccesses, store ? st(2, 3, 0) : ld(2, 3, 0));
        program.push_back(br(2 * kAccesses, 2 * kAccesses));
        Bench b(module, engine, program);
        b.start();
        b.machine.cpu.r[3] = module.base + offset;
        b.machine.cpu.r[2] = 0x0400'0000;
        b.machine.run_until(100'000);
        CHECK(b.machine.spinning());
        return b.machine.first_spin().at / b.machine.ticks_per_core_cycle();
    };
    for (const Engine engine : kEngines) {
        for (const CanModule& module : kCanModules) {
            const uint64_t register_load = cycles(module, engine, kTimer, false);
            CHECK_EQ(cycles(module, engine, kBuffer, false), register_load + kAccesses);
            const uint32_t last = kBuffer + 16 * uint32_t(module.variant.buffers) - 4;
            CHECK_EQ(cycles(module, engine, last, false), register_load + kAccesses);
            CHECK_EQ(cycles(module, engine, kBuffer, true), cycles(module, engine, kImrl, true));
        }
    }
}

// ---- fault points

namespace {

common::FaultRecord fault(const char* path, const char* effect, double from, double until) {
    common::FaultRecord record;
    record.path = path;
    record.effect.name = effect;
    record.activation.from = from;
    record.activation.until = until;
    return record;
}

struct Faulted : Bench {
    Faulted() : Bench(kCanModules[0]), points({.list = &list, .prefix = "soc.can[0]"}, 0, *can, bus) {
    }
    void inject(common::FaultRecord record) {
        list.attach(std::move(record));
        list.commit();
    }

    common::FaultList list;
    sc560002::CanFaultPoints points;
};

}  // namespace

TEST(can_wire_faults) {
    for (const char* cut : {"noack", "recessive"}) {
        Faulted b;
        b.inject(fault("soc.can[0].wire", cut, 0, 0.001));
        b.start();
        b.run_to_us(100);
        b.send(1, 0x123);
        b.run_to_us(1000);
        CHECK_EQ(b.other.heard, 0u);
        b.run_to_us(10'000);  // (stuck recessive it went bus off, and has to recover)
        CHECK_EQ(b.other.heard, 1u);
    }

    Faulted flags;
    common::FaultRecord errors = fault("soc.can[0].wire", "errors", 0, 1);
    CHECK(throws([&] { flags.inject(errors); }));  // (no rate)
    errors.effect.value = 1000;
    errors.effect.detail = "stuff";
    flags.inject(errors);
    flags.start();
    flags.run_to_us(50'000);
    CHECK(flags.can->controller().rec() > 20);

    // what a receiver of the frame sees: in place of a bit error its sender's error flag
    constexpr std::array<std::pair<const char*, uint32_t>, 4> kKinds{
        {{"bit", 0x0400}, {"stuff", 0x0400}, {"form", 0x0800}, {"crc", 0x1000}}};
    common::CanFrame peer;
    peer.id = 0x123;
    peer.len = 8;
    for (const auto& [kind, bits] : kKinds) {
        Faulted disturbed;
        common::FaultRecord record = fault("soc.can[0].wire", "disturb", 0.0002, 0.0004);
        record.effect.detail = kind;
        disturbed.inject(record);
        disturbed.start();
        disturbed.run_to_us(100);
        disturbed.bus.send(disturbed.other, peer, disturbed.machine.now());
        disturbed.run_to_us(300);
        CHECK_EQ(disturbed.read(kEsr) & 0xFC00, bits);
    }
    CHECK(throws([] { Faulted().inject(fault("soc.can[0].wire", "no such thing", 0, 1)); }));
}

TEST(can_controller_faults) {
    Faulted hung;
    hung.inject(fault("soc.can[0].controller", "softrst_stuck", 0, 1));
    hung.write(kMcr, 0x0201, 2);
    hung.run_to_us(1000);
    CHECK_EQ(hung.read(kMcr, 2) & 0x0200, 0x0200u);

    Faulted stuck;
    common::FaultRecord cell = fault("soc.can[0].controller", "mbram", 0, 1);
    cell.effect.mask = 0x0000'00F0;
    cell.effect.bits = 0x0000'0050;
    cell.effect.args["addr"] = 0x88;
    stuck.inject(cell);
    stuck.write(0x88, 0xFFFF'FFFF);
    CHECK_EQ(stuck.read(0x88), 0xFFFF'FF5Fu);
    CHECK_EQ(stuck.read(0x8C), 0u);
    cell.effect.args["addr"] = 0;  // a register: refused when it is attached, before any commit
    CHECK(throws([&] { stuck.list.attach(cell); }));

    struct Late {
        const char* effect;
        uint32_t before;
        uint32_t request;
        uint32_t shows;
        uint32_t done;
    };
    for (const Late& late :
         {Late{"lpmack", kRun, 0x8001, 0x0010, 0x0010}, Late{"frzack", kRun, kFreeze, 0x0100, 0x0100},
          Late{"softrst_late", kRun, 0x0201, 0x0200, 0}}) {
        for (const bool by_polls : {false, true}) {
            Faulted b;
            common::FaultRecord record = fault("soc.can[0].controller", late.effect, 0, 1);
            record.effect.value = 50;
            if (by_polls) {
                record.effect.args["polls"] = 3;
            }
            b.inject(record);
            b.start();
            b.run_to_us(200);
            b.write(kMcr, late.before, 2);
            b.run_to_us(300);
            b.write(kMcr, late.request, 2);
            const auto done = [&] { return (b.read(kMcr, 2) & late.shows) == late.done; };
            CHECK(!done());
            b.run_to_us(340);
            CHECK(!done());
            if (by_polls) {
                CHECK(!done());
                CHECK(done());
            } else {
                b.run_to_us(360);
                CHECK(done());
            }
        }
    }
}
