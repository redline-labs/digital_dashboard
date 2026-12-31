// The machine: device timing and interrupts, WAI, resets, cut runs equal uncut ones, snapshots, watches, and flash that is
// replaced under the engines.
#include <array>
#include <memory>
#include <utility>
#include <vector>

#include "common/snapshot_io.h"
#include "hcs12/machine.h"
#include "mctest/test.h"

using namespace sim::hcs12;
using sim::common::IrqLine;

namespace {

constexpr CpuEngine kEngines[] = {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit};
constexpr int kSource = 6;  // vector $F2

// An interrupt every `period` ticks; reading register 0 gives the count and acknowledges.
class Ticker final : public Periph {
   public:
    explicit Ticker(uint64_t period) : Periph("ticker", sim::common::Timing::Timed), period_(period), next_(period) {
    }

    IrqLine line;
    uint8_t count = 0;

    uint64_t next_event() const override {
        return next_;
    }
    void sync(uint64_t now) override {
        while (now >= next_) {
            next_ += period_;
            count++;
            line.set(true, now);
        }
    }
    void save(std::vector<uint8_t>& out) const override {
        sim::common::put_value(out, count);
        sim::common::put_value(out, next_);
    }
    void load(const uint8_t*& in) override {
        sim::common::get_value(in, count);
        sim::common::get_value(in, next_);
    }
    uint8_t read(uint16_t) override {
        line.set(false, 0);
        return count;
    }
    void write(uint16_t, uint8_t) override {
    }

   private:
    uint64_t period_;
    uint64_t next_;
};

struct Bench {
    Machine m;

    explicit Bench(CpuEngine engine) : m(MachineConfig{.engine = engine}) {
        m.mem.add_ram(0x3800, 0x800);
        m.mem.add_flash(0x8000, 0x8000);
        m.set_ticks_per_cycle(2);
    }
    void put(uint16_t at, std::vector<uint8_t> bytes) {
        m.set_flash(at, bytes);
    }
};

// CLI; WAI; BRA -3. The handler counts in $3850 and acknowledges.
std::unique_ptr<Bench> ticking(CpuEngine engine, uint64_t period) {
    auto b = std::make_unique<Bench>(engine);
    auto ticker = std::make_shared<Ticker>(period);
    ticker->line = IrqLine(&b->m, kSource);
    b->m.add(ticker);
    b->m.mem.add_device(0x0010, 1, *ticker);
    b->put(0x8000, {0xCF, 0x3F, 0x00, 0x10, 0xEF, 0x3E, 0x20, 0xFD});  // lds #$3F00; cli; wai; bra
    b->put(0x9000, {0x72, 0x38, 0x50, 0x96, 0x10, 0x0B});              // inc $3850; ldaa $10; rti
    b->put(0xFFF2, {0x90, 0x00});
    b->put(0xFFFE, {0x80, 0x00});
    b->m.reset(ResetCause::PowerOn);
    return b;
}

}  // namespace

TEST(a_periodic_interrupt_ends_wai) {
    for (const CpuEngine e : kEngines) {
        const auto b = ticking(e, 64'000);
        b->m.run_until(64'000 * 10 + 1000);
        CHECK_EQ(int(b->m.peek(0x3850)), 10);
        CHECK(b->m.sleeping());
    }
}

TEST(cut_runs_equal_one_run_on_every_engine) {
    const auto whole = ticking(CpuEngine::Interpreter, 3'333);
    whole->m.run_until(1'000'000);
    for (const CpuEngine e : kEngines) {
        const auto cut = ticking(e, 3'333);
        for (uint64_t t = 7'777; t < 1'000'000; t += 7'777) {
            cut->m.run_until(t);
        }
        cut->m.run_until(1'000'000);
        CHECK(cut->m.cpu == whole->m.cpu);
        CHECK_EQ(cut->m.now(), whole->m.now());
        CHECK_EQ(int(cut->m.peek(0x3850)), int(whole->m.peek(0x3850)));
    }
}

TEST(a_snapshot_replays) {
    for (const CpuEngine e : kEngines) {
        const auto b = ticking(e, 4'000);
        b->m.run_until(100'000);
        const Machine::Snapshot snap = b->m.snapshot();
        b->m.run_until(500'000);
        const CpuState then = b->m.cpu;
        const uint8_t count = b->m.peek(0x3850);
        b->m.restore(snap);
        b->m.run_until(500'000);
        CHECK(b->m.cpu == then && b->m.peek(0x3850) == count);
    }
}

TEST(watches_stop_where_they_should) {
    for (const CpuEngine e : kEngines) {
        const auto b = ticking(e, 64'000);
        b->m.watch_pc(0x9000, true);
        const Stop stop = b->m.run_until(64'000 * 5);
        CHECK(stop.kind == StopKind::Watch && stop.pc == 0x9000 && b->m.peek(0x3850) == 0);
        b->m.watch_pc(0x9000, false);

        int hits = 0;
        const int id = b->m.add_data_watch({0x3850, 0x3851, false, true, [&hits](uint64_t, uint8_t value, bool) {
                                                hits++;
                                                return value == 3;
                                            }});
        CHECK(b->m.run_until(64'000 * 10).kind == StopKind::Break);
        CHECK(hits == 3 && b->m.peek(0x3850) == 3);
        b->m.remove_data_watch(id);
        b->m.run_until(64'000 * 10 + 1000);
        CHECK_EQ(int(b->m.peek(0x3850)), 10);
    }
}

TEST(an_access_where_nothing_is_resets) {
    for (const CpuEngine e : kEngines) {
        for (const uint8_t opcode : {uint8_t{0xB6}, uint8_t{0x7A}}) {  // ldaa, staa
            Bench b(e);
            b.put(0x8000, {opcode, 0x20, 0x00, 0x72, 0x38, 0x00, 0x20, 0xFE});
            b.put(0xFFFE, {0x80, 0x00});
            b.m.reset(ResetCause::PowerOn);
            b.m.run_until(4);
            CHECK(b.m.reset_count() == 2 && b.m.last_reset() == ResetCause::IllegalAddress);
            CHECK(b.m.cpu.pc == 0x8000 && b.m.peek(0x3800) == 0);
        }
    }
}

TEST(flash_does_not_take_a_write) {
    for (const CpuEngine e : kEngines) {
        Bench b(e);
        b.put(0x8000, {0x79, 0x80, 0x00, 0x20, 0xFE});  // clr $8000
        b.m.cpu.pc = 0x8000;
        b.m.run_until(100);
        CHECK(b.m.peek(0x8000) == 0x79 && b.m.reset_count() == 0);
    }
}

// Code that ran, from a page that another takes the place of.
TEST(flash_that_changes_runs_as_it_is_now) {
    for (const CpuEngine e : kEngines) {
        Bench b(e);
        b.put(0x8000, {0x86, 0x11, 0x20, 0xFC});
        b.m.cpu.pc = 0x8000;
        b.m.run_until(1000);
        CHECK_EQ(int(b.m.cpu.a()), 0x11);
        b.put(0x8001, {0x22});
        b.m.run_until(2000);
        CHECK_EQ(int(b.m.cpu.a()), 0x22);
        const uint64_t clears = b.m.decode_cache().clears();
        b.put(0xF000, {0x01});  // nothing ran there
        b.put(0x8001, {0x22});  // nothing changed
        CHECK_EQ(b.m.decode_cache().clears(), clears);
    }
}

// A page turned by a store in the middle of a block, under the very code that turns it.
TEST(a_page_turned_by_the_code_in_it) {
    class Pager final : public Periph {
       public:
        Pager() : Periph("pager") {
        }
        uint8_t read(uint16_t) override {
            return 0;
        }
        void write(uint16_t, uint8_t v) override {
            const std::array<uint8_t, 2> code{0x86, v};
            m->set_flash(0x8005, code);
        }
    };
    for (const CpuEngine e : kEngines) {
        Bench b(e);
        auto pager = std::make_shared<Pager>();
        b.m.add(pager);
        b.m.mem.add_device(0x0015, 1, *pager);
        b.put(0x8000, {0xC6, 0x77, 0x5B, 0x15, 0xA7, 0x86, 0x11, 0x97, 0x20, 0xFE});  // ldab #$77; stab $15; nop; ldaa #$11
        b.m.cpu.pc = 0x8000;
        b.m.run_until(200);
        CHECK_EQ(int(b.m.cpu.a()), 0x77);
    }
}
