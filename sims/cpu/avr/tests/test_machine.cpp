// The machine: interrupts and their latency, device events, cut runs, sleep, watches, snapshots.
#include <array>
#include <memory>

#include "avr/assembler.h"
#include "avr/jit.h"
#include "avr/machine.h"
#include "common/snapshot_io.h"
#include "mctest/test.h"

using namespace sim::avr;

namespace {

constexpr std::array kEngines = {Engine::Interpreter, Engine::Block, Engine::Jit};
constexpr uint16_t kCount = 0x46;   // reads the ticks so far
constexpr uint16_t kAck = 0x47;     // a write lowers the line
constexpr uint16_t kAlarm = 0x48;   // a write of n raises the line n cycles later
constexpr unsigned kVector = 3;

constexpr auto kProbeRegisters = std::to_array<RegisterRange>({
    {kCount, kCount, Access::Device, Access::Device},
    {kAck, kAck, Access::Plain, Access::Device},
    {kAlarm, kAlarm, Access::Plain, Access::Device},
});

// A periodic interrupt, and one asked for by a register write.
class Ticker final : public Device {
   public:
    explicit Ticker(uint64_t period) : Device("ticker", sim::common::Timing::Timed), period_(period), next_(period) {
    }
    void attach(Machine& machine) override {
        Device::attach(machine);
        machine.map(0, kProbeRegisters, *this);
        machine.map_vector(kVector, *this);
    }
    uint64_t next_event() const override {
        return std::min(next_, alarm_);
    }
    void sync(uint64_t now) override {
        while (now >= next_) {
            next_ += period_;
            ticks_++;
            m().set_line(kVector, true);
        }
        if (now >= alarm_) {
            alarm_ = sim::kNever;
            m().set_line(kVector, true);
        }
    }
    uint8_t read(uint16_t) override {
        return ticks_;
    }
    void write(uint16_t address, uint8_t value) override {
        reg(address) = value;
        if (address == kAck) {
            m().set_line(kVector, false);
        } else if (address == kAlarm) {
            alarm_ = m().now() + value;
        }
    }
    void acknowledge(unsigned) override {
        m().set_line(kVector, false);
    }
    void save(std::vector<uint8_t>& out) const override {
        sim::common::put_value(out, next_);
        sim::common::put_value(out, alarm_);
        sim::common::put_value(out, ticks_);
    }
    void load(const uint8_t*& in) override {
        sim::common::get_value(in, next_);
        sim::common::get_value(in, alarm_);
        sim::common::get_value(in, ticks_);
    }

   private:
    uint64_t period_;
    uint64_t next_;
    uint64_t alarm_ = sim::kNever;
    uint8_t ticks_ = 0;
};

// A main loop that counts in r24:25 and an ISR that counts in r20 and saves SREG as compiled code does.
std::vector<uint8_t> counting_program() {
    Assembler a;
    const auto start = a.label();
    const auto isr = a.label();
    a.to(Op::Jmp, start);
    a.org(2 * kVector);
    a.to(Op::Jmp, isr);
    a.org(0x40);
    a.bind(start);
    a.sei();
    const auto loop = a.here();
    a.rk(Op::Adiw, 24, 1);
    a.rk(Op::Sts, 24, 0x0200);
    a.rk(Op::Lds, 22, 0x0201);
    a.rr(Op::Cp, 24, 22);
    a.brne(loop);
    a.rr(Op::Eor, 25, 24);
    a.to(Op::Rjmp, loop);
    a.bind(isr);
    a.r(Op::Push, 0);
    a.rk(Op::In, 0, kSreg);
    a.r(Op::Push, 0);
    a.r(Op::Inc, 20);
    a.rk(Op::Sts, 20, 0x0201);
    a.r(Op::Pop, 0);
    a.rk(Op::Out, 0, kSreg);
    a.r(Op::Pop, 0);
    a.op(Op::Reti);
    return a.image();
}

std::unique_ptr<Machine> machine(const std::vector<uint8_t>& image, Engine engine, uint64_t period) {
    auto m = std::make_unique<Machine>(MachineConfig{.engine = engine, .jit_threshold = 1});
    m->add(std::make_shared<Ticker>(period));
    m->load_flash(image);
    m->reset();
    return m;
}

bool same(const Machine& a, const Machine& b) {
    return a.cpu().data == b.cpu().data && a.cpu().cycles == b.cpu().cycles && a.cpu().pc == b.cpu().pc &&
           a.cpu().irq_inhibit == b.cpu().irq_inhibit;
}

}  // namespace

TEST(interrupts_run_and_every_engine_agrees_wherever_the_run_is_cut) {
    const auto image = counting_program();
    const auto whole = machine(image, Engine::Interpreter, 997);
    whole->run_until(300'000);
    CHECK_EQ(whole->cpu().data[20], uint8_t(300'000 / 997));
    for (const Engine engine : kEngines) {
        const auto uncut = machine(image, engine, 997);
        uncut->run_until(300'000);
        CHECK(same(*whole, *uncut));

        const auto cut = machine(image, engine, 997);
        for (uint64_t t = 0; t < 300'000; t += 1 + t % 137) {
            cut->run_until(t);
        }
        cut->run_until(300'000);
        CHECK(same(*whole, *cut));
    }
}

// `rcall .+0` makes two bytes of room on the stack; nothing returns to it. A trace that takes it for a call expects the
// function's own RET there and leaves by a bail every time round: right results, slowly.
TEST(making_stack_room_with_rcall_is_not_a_call) {
    Assembler a;
    const auto start = a.label();
    const auto function = a.here();
    const auto room = a.label();
    a.to(Op::Rcall, room);
    a.bind(room);
    a.r(Op::Inc, 20);
    a.r(Op::Pop, 0);
    a.r(Op::Pop, 0);
    a.op(Op::Ret);
    a.bind(start);
    const auto loop = a.here();
    a.to(Op::Rcall, function);
    a.to(Op::Rjmp, loop);
    const auto image = a.image();

    std::array<std::unique_ptr<Machine>, kEngines.size()> runs;
    for (size_t k = 0; k < kEngines.size(); k++) {
        runs[k] = machine(image, kEngines[k], 1'000'000);
        runs[k]->set_reset_pc(a.address(start));
        runs[k]->reset();
        runs[k]->run_until(200'000);
        CHECK(same(*runs[0], *runs[k]));
    }
    if (kHostHasJit) {
        CHECK(runs[2]->jit()->stats.entries > 0);
        CHECK(runs[2]->jit()->stats.bails < 100);
    }
}

TEST(sei_holds_interrupts_off_for_one_instruction) {
    Assembler a;
    const auto start = a.label();
    a.to(Op::Rjmp, start);
    a.org(2 * kVector);
    a.word(0xFFFF);  // the vector: stop there
    a.org(0x20);
    a.bind(start);
    a.rk(Op::Ldi, 16, 1);
    a.rk(Op::Sts, 16, kAlarm);
    a.op(Op::Nop);
    a.op(Op::Nop);  // the line is up by now
    a.sei();
    a.r(Op::Inc, 17);  // runs
    a.r(Op::Inc, 17);  // does not
    for (const Engine engine : kEngines) {
        const auto m = machine(a.image(), engine, 1'000'000);
        const Stop stop = m->run_until(1000);
        CHECK(stop.kind == StopKind::Illegal);
        CHECK_EQ(stop.pc, 2 * kVector);
        CHECK_EQ(m->cpu().data[17], 1);
        CHECK(!m->cpu().flag(sreg::kI));
        CHECK_EQ(m->cpu().sp(), 0x08FD);
    }
}

TEST(an_event_a_register_write_brings_forward_is_on_time) {
    // the alarm is set 5 cycles ahead inside a quantum that would have run on for thousands
    Assembler a;
    const auto start = a.label();
    a.to(Op::Rjmp, start);
    a.org(2 * kVector);
    a.word(0xFFFF);
    a.org(0x20);
    a.bind(start);
    a.sei();
    a.rk(Op::Ldi, 16, 5);
    a.rk(Op::Sts, 16, kAlarm);
    const auto loop = a.here();
    a.rk(Op::Adiw, 24, 1);
    a.to(Op::Rjmp, loop);
    uint64_t at = 0;
    for (const Engine engine : kEngines) {
        const auto m = machine(a.image(), engine, 1'000'000);
        CHECK(m->run_until(100'000).kind == StopKind::Illegal);
        CHECK(m->now() < 32);
        CHECK(at == 0 || at == m->now());
        at = m->now();
    }
}

TEST(sleep_passes_time_and_an_interrupt_ends_it) {
    Assembler a;
    const auto start = a.label();
    a.to(Op::Rjmp, start);
    a.org(2 * kVector);
    a.op(Op::Reti);
    a.org(0x20);
    a.bind(start);
    a.sei();
    a.op(Op::Sleep);
    a.r(Op::Inc, 17);
    a.word(0xFFFF);
    for (const Engine engine : kEngines) {
        const auto m = machine(a.image(), engine, 5000);
        m->set_sleep_enabled(true);
        CHECK(m->run_until(100'000).kind == StopKind::Illegal);
        CHECK_EQ(m->cpu().data[17], 1);
        CHECK(m->now() > 5000 && m->now() < 5020);
    }
}

TEST(watches_stop_the_run_where_they_should) {
    const auto image = counting_program();
    for (const Engine engine : kEngines) {
        const auto m = machine(image, engine, 997);
        m->watch_pc(0x41, true);
        CHECK(m->run_until(10'000).kind == StopKind::Watch);
        CHECK_EQ(m->cpu().pc, 0x41u);
        CHECK_EQ(m->cpu().word(24), 0);
        m->cpu().skip_watch_pc = 0x41;
        CHECK(m->run_until(10'000).kind == StopKind::Watch);
        CHECK_EQ(m->cpu().word(24), 1);
        m->clear_pc_watches();

        int hits = 0;
        const int id = m->add_data_watch({.begin = 0x201, .end = 0x202, .on_read = false, .on_write = true,
                                          .fn = [&hits](uint16_t, uint8_t, bool) { return ++hits == 2; }});
        CHECK(m->run_until(100'000).kind == StopKind::Break);
        CHECK_EQ(m->cpu().data[0x201], 2);
        m->remove_data_watch(id);
        CHECK(m->run_until(100'000).kind == StopKind::Limit);
    }
}

TEST(a_snapshot_resumes_exactly) {
    const auto image = counting_program();
    for (const Engine engine : kEngines) {
        const auto m = machine(image, engine, 997);
        m->run_until(54'321);
        const auto snapshot = m->snapshot();
        m->run_until(200'000);
        const auto other = machine(image, engine, 997);
        other->restore(snapshot);
        other->run_until(200'000);
        CHECK(same(*m, *other));
    }
}

TEST(bad_configuration_is_refused) {
    bool threw = false;
    try {
        Machine m(MachineConfig{.sram_size = 0x10000});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        Machine m(MachineConfig{});
        m.load_flash(std::vector<uint8_t>(0x8001));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}
