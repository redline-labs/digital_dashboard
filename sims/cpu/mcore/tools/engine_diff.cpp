// mcore_engine_diff: random programs on the interpreter and on another engine, compared after every slice: both
// register files and the control registers, the time, the RAM, the cost model's state, what was recorded of faults, and
// the order and time of every device access and exception.
//
// The programs are random words, weighted towards arithmetic, memory and short branches, with literals that are useful
// addresses, loops that poll a device, and handlers that go on behind what failed. Around them a case draws the PSR,
// the MPU's regions, the cache's control word, two timers that raise interrupts, move each other's events and change
// the core's clock, hooks, transfer errors, and between slices a snapshot, a restore, a patched instruction or a reset.
//
// `recorded` is the block engine telling a recorder. `broken` runs a program in which each addu is an ixh. The options:
// common/engine_diff.h.
#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <spdlog/spdlog.h>

#include "common/engine_diff.h"
#include "common/snapshot_io.h"
#include "mcore/assembler.h"
#include "mcore/cache.h"
#include "mcore/decode.h"
#include "mcore/jit.h"
#include "mcore/machine.h"
#include "mcore/mpu.h"
#include "mcore/recorder.h"

using namespace sim::mcore;

namespace {

constexpr uint32_t kFlashSize = 0x8000;
constexpr uint32_t kProgram = 0x1000;
constexpr uint32_t kProgramEnd = 0x2000;
constexpr uint32_t kHandlers = 0x3000;
constexpr uint32_t kHandlerSize = 32;
constexpr uint32_t kRam = 0x40'0000;
constexpr uint32_t kRamSize = 0x4000;
constexpr uint32_t kTimers[2] = {0x80'0000, 0x80'1000};
constexpr uint32_t kStorage = 0x80'2000;
constexpr uint32_t kWindow = 0x100;

// Everything that a device or a hook sees, in order.
class Events {
   public:
    template <class... Values>
    void add(Values... values) {
        ((hash_ = (hash_ ^ uint64_t(values)) * uint64_t{1099511628211}), ...);
    }
    uint64_t hash() const {
        return hash_;
    }

   private:
    uint64_t hash_ = 1469598103934665603u;
};

// A timer, and the interrupt controller for both of them.
class Timer final : public Device, public InterruptController {
   public:
    enum Register : uint32_t {
        kLast = 0x00,
        kPeriod = 0x04,
        kFlags = 0x08,   // a 1 clears
        kEnable = 0x0C,  // bit 8: its interrupt is a fast one
        kScratch = 0x10,
        kScratchEnd = 0x20,
        kAcknowledge = 0x20,  // reading clears the flags, writing sets one
        kCount = 0x24,
        kSoon = 0x28,       // reading moves its next event closer
        kOtherSoon = 0x2C,  // writing moves the other's
        kHold = 0x30,
        kClock = 0x34,
    };

    Timer(uint32_t id, Events& events)
        : Device("timer " + std::to_string(id), sim::common::Timing::Timed), id_(id), events_(events) {
    }
    void pair_with(Timer& other) {
        other_ = &other;
    }

    uint64_t next_event() const override {
        return held_ ? last_ : next_;  // (one whose event does not go away)
    }
    void sync(uint64_t now) override {
        last_ = now;
        while (next_ <= now) {
            flags_ |= 1;
            count_++;
            next_ = period_ != 0 ? next_ + period_ : sim::kNever;
        }
        machine_->irq_changed();
    }
    Request request() const override {
        const Timer& by = (flags_ & enable_) != 0 ? *this : *other_;
        if ((by.flags_ & by.enable_) == 0) {
            return {};
        }
        const bool fast = (by.enable_ & 0x100) != 0;
        return {.vector = (fast ? 40 : 32) + by.id_, .fast = fast};
    }
    int masked_level() const override {
        return int(count_ >> 4 & 7) - 1;
    }
    uint32_t store_behind_line() const override {
        return line_;
    }
    void line_fetched(uint64_t ticks) override {
        events_.add(ticks);
        line_ = kNoLine;
    }
    void set_line(int, bool) override {
    }
    void core_clock_changed(uint64_t now) override {
        events_.add(id_, now);
        if (period_ != 0) {
            next_ = now + period_;
        }
    }
    void reset() override {
        next_ = sim::kNever;
        period_ = flags_ = enable_ = count_ = 0;
    }

    uint32_t read(uint32_t offset, unsigned size) override {
        events_.add(id_, offset, size, last_);
        const uint32_t at = offset & ~3u;
        switch (at) {
            case kLast: return uint32_t(last_ / 7);
            case kPeriod: return period_;
            case kFlags: return flags_;
            case kEnable: return enable_;
            case kCount: return count_;
            case kAcknowledge: {
                const uint32_t was = flags_;
                flags_ = 0;
                machine_->irq_changed();
                return was;
            }
            case kSoon: next_ = last_ + 5; return 3;
            default: return at >= kScratch && at < kScratchEnd ? scratch_[at / 4 % 4] : at;
        }
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        events_.add(id_, offset, size, value, last_);
        const uint32_t at = offset & ~3u;
        switch (at) {
            case kPeriod:
                period_ = (value & 0x3FF) != 0 ? (value & 0x3FF) + 60 : 0;
                next_ = period_ != 0 ? last_ + period_ : sim::kNever;
                return;
            case kFlags: flags_ &= ~value; break;
            case kEnable:
                enable_ = value & 0x101;
                line_ = machine_->line_fetched_before_a_store();
                break;
            case kAcknowledge: flags_ |= 1; break;
            case kOtherSoon: other_->next_ = last_ + (value & 0xFF); return;
            case kHold: held_ = (value & 0x3F) == 7 ? !held_ : held_; return;
            case kClock:
                if ((value & 3) == 1) {
                    machine_->set_core_clock((value & 4) != 0   ? 40'000'000
                                             : (value & 8) != 0 ? 12'000'000
                                                                : 80'000'000);
                }
                return;
            default:
                if (at >= kScratch && at < kScratchEnd) {
                    scratch_[at / 4 % 4] = value;
                }
                return;
        }
        machine_->irq_changed();
    }
    bool write_reaches_other_devices(uint32_t offset) const override {
        return (offset & ~3u) == kOtherSoon || (offset & ~3u) == kClock;
    }
    uint64_t read_stable_until(uint32_t offset, unsigned) const override {
        const uint32_t at = offset & ~3u;
        return at == kFlags ? (held_ ? 0 : next_) : at >= kScratch && at < kScratchEnd ? sim::kNever : 0;
    }

    void save(std::vector<uint8_t>& out) const override {
        const uint32_t held = held_ ? 1 : 0;
        sim::common::put_value(out, State{next_, last_, period_, flags_, enable_, count_, line_, held, scratch_});
    }
    void load(const uint8_t*& in) override {
        State s;
        sim::common::get_value(in, s);
        next_ = s.next;
        last_ = s.last;
        period_ = s.period;
        flags_ = s.flags;
        enable_ = s.enable;
        count_ = s.count;
        line_ = s.line;
        held_ = s.held != 0;
        scratch_ = s.scratch;
    }

   private:
    struct State {
        uint64_t next, last;
        uint32_t period, flags, enable, count, line, held;
        std::array<uint32_t, 4> scratch;
    };

    uint32_t id_;
    Events& events_;
    Timer* other_ = nullptr;
    uint64_t next_ = sim::kNever;
    uint64_t last_ = 0;
    uint32_t period_ = 0, flags_ = 0, enable_ = 0, count_ = 0, line_ = kNoLine;
    bool held_ = false;
    std::array<uint32_t, 4> scratch_{};
};

// Registers that are partly for supervisors, with a gap between them.
class Storage final : public Device {
   public:
    explicit Storage(Events& events) : Device("storage"), events_(events) {
    }
    uint32_t read(uint32_t offset, unsigned size) override {
        events_.add(offset, size);
        return bytes_.get(offset & 0x3C, size);
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        events_.add(offset, size, value);
        bytes_.put(offset & 0x3C, size, value);
    }
    void save(std::vector<uint8_t>& out) const override {
        bytes_.save(out);
    }
    void load(const uint8_t*& in) override {
        bytes_.load(in);
    }

   private:
    Events& events_;
    RegisterBytes bytes_{0x40};
};

// ---------------------------------------------------------------------- a case

struct Patch {
    uint32_t pc;
    uint16_t word;
};

// What happens before a slice.
struct Slice {
    uint64_t ticks = 0;
    enum class Before : uint8_t { Nothing, Snapshot, Restore, Interrupt, Patch, Reset } before = Before::Nothing;
    Patch patch{};
};

struct World {
    MachineConfig config{};
    std::vector<uint8_t> flash = std::vector<uint8_t>(kFlashSize);
    std::vector<uint32_t> ram = std::vector<uint32_t>(kRamSize / 4);
    std::vector<std::pair<uint32_t, uint32_t>> setup{};  // written before the run: the devices, the MPU, the cache
    CpuState cpu{};
    std::vector<uint32_t> hooks{};
    std::optional<Machine::BusError> bus_error{};
};

class Generator {
   public:
    explicit Generator(uint64_t seed) : rng_(seed * 0x9E3779B97F4A7C15ull + 3) {
    }

    World make() {
        World w;
        flash_ = &w.flash;
        for (uint32_t pc = kProgram; pc < kProgramEnd; pc += 2) {
            put16(pc, instruction());
        }
        for (uint32_t at = kProgram; at < kProgramEnd; at += 4) {
            if (pick(4) == 0) {
                store_be32(&w.flash[at], literal());
            }
        }
        for (uint32_t at = kProgram; at + 64 <= kProgramEnd; at += 64) {
            if (pick(2) == 0) {
                polling_loop(at + 2 * pick(16));
            }
        }
        for (uint32_t i = 0; i < 24; i++) {
            computed_jump(kProgram + 128 * i + 2 * pick(32));
        }
        for (uint32_t v = 0; v < 128; v++) {
            handler(v);
        }

        w.config.core_hz = pick(3) != 0 ? 80'000'000 : 40'000'000;
        w.config.cycle_scale_percent = pick(5) == 0 ? 100 + pick(90) : 100;
        w.config.code_size = kFlashSize;
        w.config.jit_threshold = uint8_t(pick(3));
        for (uint32_t& word : w.ram) {
            const bool code = pick(3) == 0;
            const uint32_t high = code ? instruction() : uint32_t(rng_()) & 0xFFFF;
            const uint32_t low = code ? instruction() : uint32_t(rng_()) & 0xFFFF;
            word = high << 16 | low;
        }
        cpu(w.cpu);
        for (const uint32_t timer : kTimers) {
            w.setup.emplace_back(timer + Timer::kPeriod, pick(0x400));
            w.setup.emplace_back(timer + Timer::kEnable, pick(4) != 0 ? (pick(2) != 0 ? 0x101 : 1) : 0);
        }
        if (pick(2) != 0) {
            protect(w.setup);
        }
        if (pick(2) != 0) {
            w.setup.emplace_back(CacheController::kBase, 3 | pick(2) << 2 | pick(16) << 8 | pick(16) << 12);
        }
        if (pick(5) == 0) {
            for (int i = 0; i < 6; i++) {
                w.hooks.push_back(code_address());
            }
        }
        if (pick(6) == 0) {
            w.bus_error = Machine::BusError{.begin = kRam + 0x100,
                                            .end = kRam + 0x900,
                                            .kinds = uint8_t(1 + pick(3)),
                                            .from = pick(2000),
                                            .left = int(1 + pick(5))};
        }
        return w;
    }

    Slice slice() {
        Slice s;
        s.ticks = pick(6) == 0 ? pick(8) : pick(4) != 0 ? pick(3000) : pick(30'000);
        switch (pick(24)) {
            case 0: case 1: case 2: s.before = Slice::Before::Snapshot; break;
            case 3: case 4: case 5: s.before = Slice::Before::Restore; break;
            case 6: case 7: s.before = Slice::Before::Interrupt; break;
            case 8:
                s.before = Slice::Before::Patch;
                s.patch = {code_address(), uint16_t(instruction())};
                break;
            case 9: case 10: s.before = Slice::Before::Reset; break;
            default: break;
        }
        return s;
    }

   private:
    uint32_t pick(uint32_t n) {
        return uint32_t(rng_() % n);
    }
    uint32_t code_address() {
        return kProgram + 2 * pick((kProgramEnd - kProgram) / 2);
    }
    void put16(uint32_t at, uint32_t word) {
        store_be16(&(*flash_)[at], uint16_t(word));
    }
    static constexpr uint32_t signed_field(int value) {
        return uint32_t(value) & 0x7FF;
    }

    uint32_t literal() {
        switch (pick(12)) {
            case 0: return kTimers[0];
            case 1: return kTimers[0] + 4 * pick(12);
            case 2: return kTimers[1];
            case 3: return kStorage + 4 * pick(20);
            case 4: return CacheController::kBase + (pick(2) != 0 ? 0 : pick(0x9000) & ~3u);
            case 5: return code_address();
            case 6: return Mpu::kBase + (pick(0x300) & ~3u);
            case 7: return pick(4) != 0 ? kRam + kRamSize - 16 + pick(32) : uint32_t(rng_());
            default: return kRam + 4 * pick(kRamSize / 8);
        }
    }

    // r4 to r9 are worked on; r2, r3 and r10 to r12 are pointers.
    uint32_t instruction() {
        static constexpr uint8_t kTwoRegisters[] = {0x10, 0x11, 0x12, 0x14, 0x16, 0x17, 0x18, 0x19,
                                                    0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x02, 0x03,
                                                    0x05, 0x06, 0x0C, 0x0D, 0x0E, 0x0F, 0x15};
        static constexpr uint8_t kPointers[] = {2, 3, 10, 11, 12};
        const uint32_t x = 4 + pick(6);
        const uint32_t kind = pick(100);
        if (kind < 22) {
            return uint32_t{kTwoRegisters[pick(std::size(kTwoRegisters))]} << 8 | pick(16) << 4 | x;
        }
        if (kind < 34) {
            return 0x2000 | pick(0x200) << 4 | x;  // with an immediate, and the shifts through C
        }
        if (kind < 38) {
            return encode::movi(x, pick(128));
        }
        if (kind < 64) {
            return 0x8000 | pick(6) << 12 | x << 8 | pick(16) << 4 | kPointers[pick(5)];
        }
        if (kind < 72) {
            int words = int(pick(pick(4) != 0 ? 8 : 40)) - (pick(4) != 0 ? 5 : 0);
            words = words == -1 && pick(8) != 0 ? 2 : words;  // (fewer that branch to themselves)
            return 0xE000 | pick(2) << 11 | signed_field(words);
        }
        if (kind < 76) {
            return (kind < 75 ? 0xF000 : 0xF800) | pick(12);
        }
        if (kind < 84) {
            return 0x7000 | (pick(3) != 0 ? kPointers[pick(3)] : x) << 8 | (1 + pick(12));
        }
        if (kind < 86) {
            return pick(2) != 0 ? encode::ldm(8 + pick(7)) : encode::stm(8 + pick(7));
        }
        if (kind < 88) {
            const uint32_t pointer = pick(2) != 0 ? 2 : 12;
            return pick(2) != 0 ? encode::ldq(pointer) : encode::stq(pointer);
        }
        if (kind < 92) {
            return 0x0080 | pick(0x40);
        }
        switch (kind) {
            case 92: case 93: return 0x1000 | pick(0x1000);  // control registers among them
            case 94: return encode::idly4();
            case 95: return encode::trap(pick(4));
            case 96: return pick(4) != 0 ? 0x0100 | pick(0x100) : encode::wait();
            case 97: return pick(2) != 0 ? encode::mult(x, pick(16)) : encode::mulsh(x, pick(16));
            case 98: return pick(2) != 0 ? encode::psrclr(pick(8)) : encode::psrset(pick(8));
            default: return pick(0x10000);
        }
    }

    void polling_loop(uint32_t pc) {
        static constexpr uint32_t kPolled[] = {Timer::kFlags, Timer::kScratch, Timer::kCount};
        put16(pc, encode::ld(5, 12, kPolled[pick(3)]));
        put16(pc + 2, encode::btsti(5, pick(4)));
        put16(pc + 4, (pick(2) != 0 ? 0xE000 : 0xE800) | signed_field(-3));
    }

    // By a register, or by the literal itself.
    void computed_jump(uint32_t pc) {
        const uint32_t word = (pc + 40) & ~3u;
        store_be32(&(*flash_)[word], code_address());
        switch (pick(4)) {
            case 0: put16(pc, encode::jmpi(pc, word)); return;
            case 1: put16(pc, encode::jsri(pc, word)); return;
            default:
                put16(pc, encode::lrw(9, pc, word));
                put16(pc + 2, pick(2) != 0 ? encode::jmp(9) : encode::jsr(9));
                return;
        }
    }

    // An interrupt's acknowledges it. Another exception's goes on behind the instruction. r13 and r14 are theirs.
    void handler(uint32_t vector) {
        const uint32_t start = kHandlers + kHandlerSize * vector;
        store_be32(&(*flash_)[4 * vector], start | (pick(5) == 0 ? 1 : 0));
        uint32_t at = start;
        const auto put = [&](uint32_t word) {
            put16(at, word);
            at += 2;
        };
        if (vector >= vector::kFirstExternal) {
            const uint32_t word = start + 24;
            put(encode::lrw(13, start, word));
            put(encode::ld(14, 13, Timer::kAcknowledge));
            put(pick(2) != 0 ? encode::addi(6, 1) : encode::mult(6, 7));
            if (pick(3) == 0) {
                put(encode::idly4());
            }
            put(vector >= 40 ? encode::rfi() : encode::rte());
            store_be32(&(*flash_)[word], kTimers[vector & 1]);
            return;
        }
        put(encode::mfcr(13, control::kEpc));
        put(encode::addi(13, 2));
        put(encode::mtcr(13, control::kEpc));
        if (pick(5) == 0) {
            put(encode::psrclr(pick(8)));
        }
        put(encode::rte());
    }

    void cpu(CpuState& s) {
        for (size_t n = 0; n < s.r.size(); n++) {
            s.r[n] = uint32_t(rng_());
            s.alternate[n] = kRam + 4 * pick(kRamSize / 8);
        }
        s.r[0] = kRam + 0x2000;
        s.r[2] = kRam + 4 * pick(0x800);
        s.r[3] = kRam + pick(0x1000);
        s.r[10] = kTimers[1];
        s.r[11] = kStorage;
        s.r[12] = kTimers[0];
        s.r[14] = kRam + 0x2100;
        s.r[15] = code_address();
        s.write_psr((pick(4) != 0 ? psr::kS : 0) | (pick(10) != 0 ? psr::kEe : 0) | (pick(3) != 0 ? psr::kIe : 0) |
                    (pick(3) != 0 ? psr::kFe : 0) | (pick(3) == 0 ? psr::kMm : 0) |
                    (pick(6) == 0 ? (pick(2) != 0 ? 1u : 3u) << psr::kTraceShift : 0));
        s.pc = code_address();
    }

    // The flash, the RAM and the devices, and then maybe a region in the RAM, or eight of them in place of it.
    void protect(std::vector<std::pair<uint32_t, uint32_t>>& setup) {
        const auto region = [&setup](uint32_t n, uint32_t address, uint32_t rights) {
            setup.emplace_back(Mpu::kBase + 0x200 + 8 * n, address);
            setup.emplace_back(Mpu::kBase + 0x204 + 8 * n, rights);
        };
        region(0, 1, 0x14);
        region(2, 0x80'0001, pick(2) != 0 ? 0x58 : 0x18);
        const uint32_t kind = pick(4);
        if (kind != 2) {
            region(1, kRam | 1, 0x1C);
        }
        if (kind == 1) {
            region(3, (kRam + 0x1000) | 0x301, 0x10);
        }
        if (kind == 2) {
            for (uint32_t i = 0; i < 8; i++) {
                region(3 + i, (kRam + 0x800 * i) | 0x301 | (pick(4) == 0 ? 4 : 0), pick(32) | pick(2) << 6);
            }
        }
        setup.emplace_back(Mpu::kBase, 1 | (pick(3) == 0 ? 0x100 : 0));
    }

    std::mt19937_64 rng_;
    std::vector<uint8_t>* flash_ = nullptr;
};

// ---------------------------------------------------------------------- one engine's run

struct Side {
    Events events;
    Machine m;
    std::shared_ptr<Timer> timers[2];
    std::optional<Machine::Snapshot> snapshot;

    Side(const World& w, Engine engine) : m(with_engine(w.config, engine)) {
        m.mem.add_rom(0, w.flash, "flash");
        m.mem.add_ram(kRam, kRamSize, "ram");
        for (uint32_t i = 0; i < 2; i++) {
            timers[i] = std::make_shared<Timer>(i, events);
            m.add(timers[i], {kTimers[i], kWindow});
        }
        timers[0]->pair_with(*timers[1]);
        timers[1]->pair_with(*timers[0]);
        m.set_interrupt_controller(timers[0].get());
        m.add(std::make_shared<Storage>(events),
              {kStorage, kWindow, {{0, 0x20}, {0x40, 0x60}}, {{0x10, 0x18}}});
        m.add(std::make_shared<Mpu>(), {Mpu::kBase, Mpu::kSize});
        m.add(std::make_shared<CacheController>(), {CacheController::kBase, CacheController::kSize});
        m.add(std::make_shared<CoreSpaceTail>(), {CoreSpaceTail::kBase, CoreSpaceTail::kSize});
        m.on_exception = [this](uint32_t vector, bool fast, uint32_t pc) { events.add(1, vector, fast, pc, m.now()); };
        m.on_return = [this](bool fast, uint32_t pc) { events.add(2, fast, pc); };
        m.on_psr_change = [this](const Machine::PsrChange& c) { events.add(3, c.psr, c.pc, uint32_t(c.cause)); };
        m.set_code(w.flash);
        for (uint32_t i = 0; i < w.ram.size(); i++) {
            m.mem.write(kRam + 4 * i, 4, w.ram[i]);
        }
        for (const auto& [address, value] : w.setup) {
            m.mem.write(address, 4, value);
        }
        const uint64_t cycles = m.cpu.cycles;
        m.cpu = w.cpu;
        m.cpu.cycles = cycles;
        for (const uint32_t pc : w.hooks) {
            m.on_pc(pc, [this](Machine&, uint32_t at) {
                events.add(4, at);
                if (at % 16 == 4) {
                    m.mem.write(kTimers[0] + Timer::kAcknowledge, 4, 1);
                }
            });
        }
        if (w.bus_error) {
            m.add_bus_error(*w.bus_error);
        }
    }

    static MachineConfig with_engine(MachineConfig config, Engine engine) {
        config.engine = engine;
        return config;
    }

    void before(const Slice& s) {
        switch (s.before) {
            case Slice::Before::Nothing: return;
            case Slice::Before::Snapshot: snapshot = m.snapshot(); return;
            case Slice::Before::Restore:
                if (snapshot) {
                    m.restore(*snapshot);
                }
                return;
            case Slice::Before::Interrupt: m.mem.write(kTimers[1] + Timer::kAcknowledge, 4, 1); return;
            case Slice::Before::Patch: m.patch_code(s.patch.pc, s.patch.word); return;
            case Slice::Before::Reset:
                if (m.spinning() || m.bus_hung()) {
                    m.reset(0);
                }
                return;
        }
    }
};

// What differs, or null. The words that a device read or wrote are in its events.
const char* difference(Side& a, Side& b) {
    Machine& x = a.m;
    Machine& y = b.m;
    const uint8_t* const ram_x = x.mem.direct_read_byte(kRam);
    const uint8_t* const ram_y = y.mem.direct_read_byte(kRam);
    const Machine::Records& p = x.records();
    const Machine::Records& q = y.records();
    return x.cpu.r != y.cpu.r || x.cpu.alternate != y.cpu.alternate            ? "registers"
           : x.cpu.read_psr() != y.cpu.read_psr() || x.cpu.cr != y.cpu.cr      ? "control registers"
           : x.cpu.pc != y.cpu.pc                                              ? "the pc"
           : x.cpu.cycles != y.cpu.cycles || x.now() != y.now()                ? "the time"
           : a.events.hash() != b.events.hash()                                ? "the events"
           : !std::equal(ram_x, ram_x + kRamSize, ram_y)                       ? "the RAM"
           : x.cost.state != y.cost.state                                      ? "the cost model's state"
           : x.sleeping() != y.sleeping() || x.spinning() != y.spinning()      ? "whether it runs"
           : x.bus_hung() != y.bus_hung() || x.idle_cycles() != y.idle_cycles() ? "whether it runs"
           : p.exceptions != q.exceptions || p.trace_count != q.trace_count    ? "the exceptions counted"
           : p.device_accesses != q.device_accesses                            ? "the device accesses counted"
           : p.access_fault_count != q.access_fault_count                      ? "the access faults counted"
           : p.illegal_count != q.illegal_count                                ? "the illegal instructions counted"
           : p.bus_error_count != q.bus_error_count                            ? "the transfer errors counted"
                                                                               : nullptr;
}

std::string state_text(std::string_view name, const Machine& m) {
    std::string out = std::format("  {:<11} pc={:06X} psr={:08X} cycles={} now={}\n   ", name, m.cpu.pc,
                                  m.cpu.read_psr(), m.cpu.cycles, m.now());
    for (const uint32_t r : m.cpu.r) {
        out += std::format(" {:08X}", r);
    }
    return out + "\n";
}

std::optional<std::string> run_case(const sim::common::EngineDiffCase& c, sim::common::EngineDiffTotals& totals) {
    Generator generator(c.seed);
    const World world = generator.make();
    World other = world;
    if (c.engine == "broken") {
        for (uint32_t pc = kProgram; pc < kProgramEnd; pc += 2) {
            const uint16_t word = load_be16(&other.flash[pc]);
            if (word >> 8 == 0x1C) {
                store_be16(&other.flash[pc], uint16_t(word ^ 0x0100));
            }
        }
    }
    Side a(world, Engine::Interpreter);
    Side b(other, c.engine == "jit" ? Engine::Jit : Engine::Block);
    std::optional<Recorder> recorder;
    if (c.engine == "recorded") {
        b.m.record(&recorder.emplace(kFlashSize));
    }
    for (uint64_t k = 0; k < c.slices; k++) {
        const Slice slice = generator.slice();
        a.before(slice);
        b.before(slice);
        const uint64_t until = a.m.now() + slice.ticks;
        const auto stop_a = a.m.run_until(until);
        const auto stop_b = b.m.run_until(until);
        const char* const what = stop_a.kind != stop_b.kind ? "the stop" : difference(a, b);
        if (what != nullptr) {
            return std::format("slice {}: {}\n", k, what) + state_text("interpreter", a.m) + state_text(c.engine, b.m);
        }
    }
    totals.add("cycles", a.m.cpu.cycles);
    totals.add("device accesses", a.m.records().device_accesses);
    for (const uint64_t count : a.m.records().exceptions) {
        totals.add("exceptions", count);
    }
    if (const jit::JitEngine* const j = b.m.jit()) {
        const jit::Stats s = j->stats();
        totals.add("blocks translated", s.blocks);
        totals.add("instructions native", s.native_instructions);
        totals.add("by helpers", s.helper_instructions);
        totals.add("entries", s.entries);
    }
    return std::nullopt;
}

constexpr std::string_view kDiffEngines[] = {"block", "jit", "recorded", "broken"};

}  // namespace

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::off);  // (bad accesses and the like, by the thousand)
    return sim::common::run_engine_diff(
        {.name = "mcore_engine_diff",
         .engines = kDiffEngines,
         .host_has_jit = jit::kHostHasJit,
         .slices = 30,
         .run = run_case},
        argc, argv);
}
