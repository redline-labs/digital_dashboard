// avr_engine_diff: random programs on the interpreter and on another engine, compared after every slice: registers,
// SREG, memory, cycles, pc, and the order and time of every device access.
//
// The programs are made of what compiled code is made of (loops, calls, pointer walks, 16-bit arithmetic, saved SREG,
// CLI sections) with some plain random words among them, over a device that raises interrupts and moves its next event
// closer, and slices of random length, so that the limit falls everywhere.
//
//   avr_engine_diff --engine block|jit|broken [--cases N] [--seed S] [--slices K] [--threads T]
//
// `broken` runs a program in which one ADD is an ADC; ctest expects it to be caught.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <thread>

#include <spdlog/spdlog.h>

#include "avr/assembler.h"
#include "avr/jit.h"
#include "avr/machine.h"

using namespace sim::avr;

namespace {

constexpr uint16_t kProbe = 0x50;     // reads a count, and remembers when
constexpr uint16_t kLine = 0x31;      // bit 0: the interrupt line (in reach of SBI and CBI)
constexpr uint16_t kAlarm = 0x52;     // n: the line goes up n cycles from now
constexpr uint16_t kGated = 0x6E;     // its middle bits are the device's while the line is up
constexpr uint16_t kPin = 0x29;       // a port: PIN, DDR and PORT, some of whose edges the device listens to
constexpr uint16_t kDdr = 0x2A;
constexpr uint16_t kPort = 0x2B;
constexpr uint8_t kRising = 0x35;
constexpr uint8_t kFalling = 0x53;
constexpr uint16_t kPlainIo = 0x3E;
constexpr unsigned kVector = 2;

class Probe final : public Device {
   public:
    Probe() : Device("probe", sim::common::Timing::Timed) {
    }
    void attach(Machine& machine) override {
        Device::attach(machine);
        machine.claim(kProbe, *this, Access::Device, Access::Device);
        machine.claim(kLine, *this, Access::Device, Access::Device);
        machine.claim(kAlarm, *this, Access::Plain, Access::Device);
        machine.claim(kGated, *this, Access::Plain, Access::Gated);
        machine.claim(kPin, *this, Access::Plain, Access::Device);
        machine.claim(kDdr, *this, Access::Plain, Access::Device);
        machine.claim(kPort, *this, Access::Plain, Access::Device);
        machine.claim_storage(kPlainIo);
        machine.claim_vector(kVector, *this);
    }
    uint64_t next_event() const override {
        return alarm_;
    }
    void sync(uint64_t now) override {
        if (now >= alarm_) {
            alarm_ = sim::kNever;
            raise(true);
        }
    }
    uint8_t read(uint16_t address) override {
        mix(address, 0);
        return uint8_t(address == kProbe ? hash : reg(address));
    }
    void write(uint16_t address, uint8_t value) override {
        if (address >= kPin && address <= kPort) {
            write_port(address, value);
            return;
        }
        mix(address, value);
        reg(address) = value;
        if (address == kLine) {
            raise((value & 1) != 0);
        } else if (address == kAlarm) {
            alarm_ = m().now() + value;
        }
    }
    void acknowledge(unsigned) override {
        mix(0xFFFF, 0);
        raise(false);
    }
    uint64_t hash = 1469598103934665603ull;

   private:
    // An input reads 0 whatever PORT says, so that PIN tells a quiet write to one from a right one.
    void write_port(uint16_t address, uint8_t value) {
        if (address != kPin) {
            reg(address) = value;
        }
        const uint8_t before = reg(kPin);
        const auto after = uint8_t(reg(kDdr) & reg(kPort));
        reg(kPin) = after;
        if (address == kDdr) {
            m().core().quiet_bits[0][kPort] = uint8_t(value & ~kFalling);
            m().core().quiet_bits[1][kPort] = uint8_t(value & ~kRising);
        }
        if (((~before & after & kRising) | (before & ~after & kFalling)) != 0) {
            mix(address, after);
        }
    }
    void raise(bool on) {
        m().set_line(kVector, on);
        m().core().write_gate[kGated] = on ? 0x3C : 0;
    }
    void mix(uint32_t what, uint32_t value) {
        for (const uint64_t v : {uint64_t(what), uint64_t(value), m().now()}) {
            hash = (hash ^ v) * 1099511628211ull;
        }
    }
    uint64_t alarm_ = sim::kNever;
};

struct Program {
    std::vector<uint8_t> image;
    std::array<uint8_t, 32> regs{};
    std::vector<uint8_t> sram;
    uint16_t sp = 0;
    uint8_t sreg = 0;
};

class Generator {
   public:
    explicit Generator(uint64_t seed) : rng_(seed) {
    }

    Program make() {
        Program p;
        Assembler a;
        const auto start = a.label();
        const auto isr = a.label();
        a.to(Op::Rjmp, start);
        a.org(2 * kVector);
        a.to(Op::Jmp, isr);
        a.org(0x20);
        for (size_t k = 0; k < 4; k++) {  // subroutines, each calling only the ones before it
            functions_.push_back(a.here());
            body(a, 3 + pick(12), k);
            if (pick(8) == 0) {
                a.op(Op::Reti);
            }
            a.op(Op::Ret);
        }
        a.bind(isr);
        a.r(Op::Push, 0);
        a.rk(Op::In, 0, kSreg);
        a.r(Op::Push, 0);
        body(a, pick(6), 0);
        a.r(Op::Pop, 0);
        a.rk(Op::Out, 0, kSreg);
        a.r(Op::Pop, 0);
        a.op(Op::Reti);
        a.bind(start);
        const auto top = a.here();
        body(a, 20 + pick(60), functions_.size());
        a.to(Op::Jmp, top);
        p.image = a.image();
        for (uint8_t& r : p.regs) {
            r = byte();
        }
        // pointers mostly into the SRAM
        for (const size_t h : {size_t(27), size_t(29), size_t(31)}) {
            if (pick(8) != 0) {
                p.regs[h] = uint8_t(1 + pick(8));
            }
        }
        p.sram.resize(0x800);
        for (uint8_t& b : p.sram) {
            b = byte();
        }
        p.sp = uint16_t(pick(40) == 0 ? pick(0x1000) : 0x500 + pick(0x3F0));
        p.sreg = byte();
        return p;
    }

   private:
    uint32_t pick(uint32_t n) {
        return uint32_t(rng_() % n);
    }
    uint8_t byte() {
        static constexpr uint8_t kEdges[] = {0x00, 0x01, 0x7F, 0x80, 0xFF, 0x0F, 0x10, 0xFE};
        return pick(3) == 0 ? kEdges[pick(8)] : uint8_t(rng_());
    }
    uint8_t reg() {
        // few registers, so that values meet; the pointers less often than the rest
        static constexpr uint8_t kUsual[] = {0, 1, 16, 17, 18, 19, 22, 23, 24, 25};
        return pick(6) == 0 ? uint8_t(pick(32)) : kUsual[pick(10)];
    }
    uint8_t upper() {
        return uint8_t(16 + pick(pick(4) == 0 ? 16 : 10));
    }
    uint8_t even() {
        return uint8_t(2 * pick(16));
    }
    uint8_t pointer() {
        static constexpr uint8_t kPointers[] = {kX, kY, kZ};
        return kPointers[pick(3)];
    }
    uint16_t sram() {
        return uint16_t(0x100 + pick(pick(4) == 0 ? 0x800 : 8));
    }

    void body(Assembler& a, uint32_t pieces, size_t callable) {
        for (uint32_t k = 0; k < pieces; k++) {
            piece(a, callable);
        }
    }

    void piece(Assembler& a, size_t callable) {
        static constexpr Op kRr[] = {Op::Add, Op::Adc, Op::Sub, Op::Sbc, Op::Cp, Op::Cpc, Op::And, Op::Or, Op::Eor, Op::Mov, Op::Mul};
        static constexpr Op kRk[] = {Op::Cpi, Op::Sbci, Op::Subi, Op::Ori, Op::Andi, Op::Ldi};
        static constexpr Op kOne[] = {Op::Com, Op::Neg, Op::Swap, Op::Inc, Op::Asr, Op::Lsr, Op::Ror, Op::Dec};
        static constexpr Op kLoads[] = {Op::LdInc, Op::LdDec, Op::StInc, Op::StDec};
        static constexpr Op kMuls[] = {Op::Mulsu, Op::Fmul, Op::Fmuls, Op::Fmulsu};
        switch (pick(36)) {
            case 0: case 1: case 2: case 3: a.rr(kRr[pick(11)], reg(), reg()); break;
            case 4: case 5: a.rk(kRk[pick(6)], upper(), byte()); break;
            case 6: case 7: a.r(kOne[pick(8)], reg()); break;
            case 8: a.rk(pick(2) ? Op::Adiw : Op::Sbiw, uint8_t(24 + 2 * pick(4)), uint16_t(pick(64))); break;
            case 9: a.rr(Op::Movw, even(), even()); break;
            case 10: a.mem(kLoads[pick(4)], reg(), pointer()); break;
            case 11: a.mem(pick(2) ? Op::Ldd : Op::Std, reg(), pick(2) ? kY : kZ, uint16_t(pick(64))); break;
            case 12: a.rk(pick(2) ? Op::Lds : Op::Sts, reg(), sram()); break;
            case 13: a.r(Op::Push, reg()); a.r(Op::Pop, reg()); break;
            case 14: a.rb(pick(2) ? Op::Bst : Op::Bld, reg(), uint8_t(pick(8))); break;
            case 15: a.flag(pick(2) ? Op::Bset : Op::Bclr, uint8_t(pick(8))); break;
            case 16: a.mem(pick(2) ? Op::Lpm : Op::LpmInc, reg(), kZ); break;
            case 17: a.rr(kMuls[pick(4)], uint8_t(16 + pick(8)), uint8_t(16 + pick(8))); break;
            case 18: a.rr(Op::Muls, upper(), upper()); break;
            case 19: {  // 16- and 24-bit arithmetic, the way compiled code writes it
                const auto d = uint8_t(16 + 2 * pick(5));
                const auto r = uint8_t(16 + 2 * pick(5));
                switch (pick(6)) {
                    case 0: a.rr(Op::Add, d, r); a.rr(Op::Adc, uint8_t(d + 1), uint8_t(r + 1)); break;
                    case 1: a.rr(Op::Sub, d, r); a.rr(Op::Sbc, uint8_t(d + 1), uint8_t(r + 1)); break;
                    case 2: a.rk(Op::Subi, d, byte()); a.rk(Op::Sbci, uint8_t(d + 1), byte()); break;
                    case 3: a.rr(Op::Cp, d, r); a.rr(Op::Cpc, uint8_t(d + 1), uint8_t(r + 1)); break;
                    case 4: a.rk(Op::Cpi, d, byte()); a.rr(Op::Cpc, uint8_t(d + 1), reg()); a.rr(Op::Cpc, reg(), reg()); break;
                    default: a.r(Op::Lsr, uint8_t(d + 1)); a.r(Op::Ror, d); break;
                }
                forward(a);
                break;
            }
            case 20: case 21: forward(a); break;
            case 22: {  // a counted loop
                const uint8_t counter = uint8_t(20 + pick(2));
                a.rk(Op::Ldi, counter, uint16_t(1 + pick(12)));
                const auto top = a.here();
                a.mem(kLoads[pick(4)], reg(), pointer());
                a.rr(kRr[pick(9)], uint8_t(pick(2)), reg());
                a.r(Op::Dec, counter);
                a.brne(top);
                break;
            }
            case 23: case 24:
                if (callable != 0) {
                    a.to(pick(2) ? Op::Rcall : Op::Call, functions_[pick(uint32_t(callable))]);
                }
                break;
            case 25: {  // a skip, over one word or two
                static constexpr Op kSkips[] = {Op::Sbrc, Op::Sbrs, Op::Cpse, Op::Sbic, Op::Sbis};
                const Op op = kSkips[pick(5)];
                if (op == Op::Cpse) {
                    a.rr(op, reg(), reg());
                } else if (op == Op::Sbic || op == Op::Sbis) {
                    a.io(op, pick(4) == 0 ? kLine : kPlainIo, uint8_t(pick(8)));
                } else {
                    a.rb(op, reg(), uint8_t(pick(8)));
                }
                if (pick(3) == 0) {
                    a.rk(Op::Lds, reg(), sram());
                } else {
                    a.r(Op::Inc, reg());
                }
                break;
            }
            case 26: {  // an atomic section
                const uint8_t saved = uint8_t(18 + pick(2));
                a.rk(Op::In, saved, kSreg);
                a.cli();
                a.rk(Op::Lds, reg(), sram());
                a.rk(Op::Sts, reg(), sram());
                a.rk(Op::Out, saved, kSreg);
                break;
            }
            case 27:
                a.rk(pick(2) ? Op::Lds : Op::Sts, reg(), pick(3) == 0 ? kProbe : pick(2) ? kAlarm : kGated);
                break;
            case 28:
                switch (pick(4)) {
                    case 0: a.io(pick(2) ? Op::Sbi : Op::Cbi, kLine, uint8_t(pick(8))); break;
                    case 1: a.io(pick(2) ? Op::Sbi : Op::Cbi, kPlainIo, uint8_t(pick(8))); break;
                    case 2: a.rk(pick(2) ? Op::Out : Op::In, reg(), uint16_t(kPin + pick(3))); break;
                    default: a.io(pick(2) ? Op::Sbi : Op::Cbi, kPort, uint8_t(pick(8))); break;
                }
                break;
            case 29: a.rk(pick(3) == 0 ? Op::Out : Op::In, reg(), pick(3) == 0 ? kSreg : pick(2) ? kSpl : kPlainIo); break;
            case 30: a.op(Op::Wdr); break;
            case 31: a.sei(); break;
            case 32: {  // a pointer at a fixed place
                const uint8_t p = pointer();
                a.rk(Op::Ldi, p, byte());
                a.rk(Op::Ldi, uint8_t(p + 1), uint16_t(pick(10)));
                a.mem(Op::LdInc, reg(), p);
                break;
            }
            case 33: {  // arithmetic on register pairs the translator already holds as one 16-bit value
                const auto d = uint8_t(24 + 2 * pick(4));
                const auto r = uint8_t(24 + 2 * pick(4));
                a.rk(Op::Adiw, d, uint16_t(pick(64)));
                a.rk(Op::Sbiw, r, uint16_t(pick(64)));
                switch (pick(5)) {
                    case 0: a.rr(Op::Add, d, r); a.rr(Op::Adc, uint8_t(d + 1), uint8_t(r + 1)); break;
                    case 1: a.rr(Op::Sub, d, r); a.rr(Op::Sbc, uint8_t(d + 1), uint8_t(r + 1)); break;
                    case 2: a.rk(Op::Subi, d, byte()); a.rk(Op::Sbci, uint8_t(d + 1), byte()); break;
                    case 3: a.rr(Op::Cp, d, r); a.rr(Op::Cpc, uint8_t(d + 1), uint8_t(r + 1)); break;
                    default:
                        a.rk(Op::Ldi, 17, byte());
                        a.rk(Op::Cpi, d, byte());
                        a.rr(Op::Cpc, uint8_t(d + 1), 17);
                        break;
                }
                if (pick(2)) {
                    a.rk(Op::In, reg(), kSreg);
                }
                forward(a);
                break;
            }
            default: {
                // any legal one-word instruction that is not a jump
                for (;;) {
                    const auto w = uint16_t(rng_());
                    const Insn in = decode(w, 0);
                    if (in.op != Op::Illegal && in.op != Op::Sleep && in.words == 1 &&
                        (!transfers_control(in.op) || in.op == Op::Cpse || in.op == Op::Sbrc)) {
                        a.word(w);
                        break;
                    }
                }
                break;
            }
        }
    }

    // a branch over an instruction or two
    void forward(Assembler& a) {
        const auto over = a.label();
        a.to(pick(2) ? Op::Brbs : Op::Brbc, over, uint8_t(pick(8)));
        a.rr(Op::Eor, reg(), reg());
        if (pick(2)) {
            a.rk(Op::Subi, upper(), byte());
        }
        a.bind(over);
    }

    std::mt19937_64 rng_;
    std::vector<Assembler::Label> functions_;
};

struct Side {
    std::unique_ptr<Machine> m;
    std::shared_ptr<Probe> probe;

    Side(Engine engine, const Program& p) {
        m = std::make_unique<Machine>(MachineConfig{.engine = engine, .jit_threshold = 2});
        probe = std::make_shared<Probe>();
        m->add(probe);
        m->load_flash(p.image);
        m->reset();
        CpuState& s = m->cpu();
        std::ranges::copy(p.regs, s.data.begin());
        std::ranges::copy(p.sram, s.data.begin() + kSramBase);
        s.set_word(kSpl, p.sp);
        s.data[kSreg] = p.sreg;
    }
};

void print_state(const char* name, const CpuState& s) {
    std::fprintf(stderr, "  %-7s pc=%04X sreg=%02X sp=%04X inhibit=%d cycles=%llu\n   ", name, 2 * s.pc, s.data[kSreg],
                 s.sp(), int(s.irq_inhibit), static_cast<unsigned long long>(s.cycles));
    for (size_t r = 0; r < 32; r++) {
        std::fprintf(stderr, " %02X", s.data[r]);
    }
    std::fprintf(stderr, "\n");
}

struct Totals {
    std::atomic<uint64_t> cycles{0};
    std::atomic<uint64_t> traces{0};
    std::atomic<uint64_t> entries{0};
    std::atomic<uint64_t> bails{0};
    std::atomic<uint64_t> interpreted{0};
};

// false: the engines differ
bool run_case(uint64_t seed, const std::string& engine, int slices, Totals& totals) {
    const Program program = Generator(seed).make();
    Program other = program;
    if (engine == "broken") {
        for (size_t k = 0; k + 1 < other.image.size(); k += 2) {
            if ((other.image[k + 1] & 0xFC) == 0x0C) {
                other.image[k + 1] = uint8_t(other.image[k + 1] | 0x10);  // ADD -> ADC
            }
        }
    }
    const Side a(Engine::Interpreter, program);
    const Side b(engine == "jit" ? Engine::Jit : Engine::Block, other);
    std::mt19937_64 rng(seed ^ 0x9E3779B97F4A7C15ull);
    for (int k = 0; k < slices; k++) {
        const uint64_t until = a.m->now() + 1 + rng() % (k % 4 == 3 ? 3000 : 120);
        const Stop ra = a.m->run_until(until);
        const Stop rb = b.m->run_until(until);
        const CpuState& x = a.m->cpu();
        const CpuState& y = b.m->cpu();
        if (ra.kind != rb.kind || x.pc != y.pc || x.cycles != y.cycles || x.data != y.data || x.wdr_at != y.wdr_at ||
            x.irq_inhibit != y.irq_inhibit || a.probe->hash != b.probe->hash) {
            static std::atomic<bool> told{false};
            if (!told.exchange(true)) {
                std::fprintf(stderr, "engine-diff: seed %llu slice %d differs (stop %d vs %d), devices %s\n",
                             static_cast<unsigned long long>(seed), k, int(ra.kind), int(rb.kind),
                             a.probe->hash == b.probe->hash ? "the same" : "differ");
                print_state("interp", x);
                print_state(engine.c_str(), y);
                for (size_t at = 0x20; at < 0x900; at++) {
                    if (x.data[at] != y.data[at]) {
                        std::fprintf(stderr, "  data 0x%03zX: %02X vs %02X\n", at, x.data[at], y.data[at]);
                    }
                }
            }
            return false;
        }
        if (ra.kind != StopKind::Limit) {
            break;
        }
    }
    totals.cycles += a.m->now();
    if (const jit::JitEngine* const j = b.m->jit()) {
        totals.traces += j->stats.traces;
        totals.entries += j->stats.entries;
        totals.bails += j->stats.bails;
        totals.interpreted += j->stats.interpreted;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string engine;
    int cases = 1000;
    int slices = 60;
    unsigned threads = std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
    uint64_t seed = 1;
    for (int k = 1; k + 1 < argc; k += 2) {
        const std::string option = argv[k];
        const std::string value = argv[k + 1];
        if (option == "--engine") {
            engine = value;
        } else if (option == "--cases") {
            cases = std::stoi(value);
        } else if (option == "--slices") {
            slices = std::stoi(value);
        } else if (option == "--seed") {
            seed = std::stoull(value);
        } else if (option == "--threads") {
            threads = unsigned(std::stoul(value));
        } else {
            engine.clear();
            break;
        }
    }
    if (engine != "block" && engine != "jit" && engine != "broken") {
        std::fprintf(stderr, "usage: avr_engine_diff --engine block|jit|broken [--cases N] [--seed S] [--slices K]\n");
        return 2;
    }
    if (engine == "jit" && !kHostHasJit) {
        std::printf("engine-diff jit: no backend for this host, skipped\n");
        return PROJECT_TEST_SKIP_CODE;
    }

    Totals totals;
    std::atomic<int> next{0};
    std::atomic<int> different{0};
    std::vector<std::jthread> workers;
    for (unsigned t = 0; t < threads; t++) {
        workers.emplace_back([&] {
            for (int c = next++; c < cases; c = next++) {
                if (!run_case(seed + uint64_t(c), engine, slices, totals)) {
                    different++;
                }
            }
        });
    }
    workers.clear();
    if (different != 0) {
        std::fprintf(stderr, "engine-diff %s: %d of %d cases differ\n", engine.c_str(), different.load(), cases);
        return 1;
    }
    std::printf("engine-diff %s: %d cases, %llu cycles, no difference", engine.c_str(), cases,
                static_cast<unsigned long long>(totals.cycles.load()));
    if (engine == "jit") {
        std::printf(" (%llu traces, %llu entries, %llu bails, %llu instructions interpreted)",
                    static_cast<unsigned long long>(totals.traces.load()), static_cast<unsigned long long>(totals.entries.load()),
                    static_cast<unsigned long long>(totals.bails.load()), static_cast<unsigned long long>(totals.interpreted.load()));
    }
    std::printf("\n");
    return 0;
}
