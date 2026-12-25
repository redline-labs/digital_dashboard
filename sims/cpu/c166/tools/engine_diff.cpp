// c166_engine_diff: random programs on the interpreter and on another engine, compared after every slice: registers, PSW,
// memory, cycles, pc, and the order and time of every device access.
//
// The programs are made of what compiled code is made of (loops, calls, pointer walks, long arithmetic, EXTend
// sequences, bit fields, saved registers) with some plain random words among them, over a device that raises
// interrupts, starts PEC transfers and moves its next event closer, and slices of random length, so that the limit
// falls everywhere.
//
//   c166_engine_diff --engine block|jit|recorded|broken [--cases N] [--seed S] [--slices K] [--threads T]
//
// `recorded` is the block engine telling a recorder. `broken` runs a program in which each ADD of two registers is an ADDC; ctest expects it to be caught.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>

#include <spdlog/spdlog.h>

#include "c166/decode.h"
#include "c166/jit.h"
#include "c166/machine.h"
#include "c166/recorder.h"

using namespace sim::c166;

namespace {

constexpr uint16_t kProbe = 0xE100;   // reads a hash of everything that happened, and remembers when
constexpr uint16_t kRaise = 0xE102;   // bits 0 and 1: request the two nodes
constexpr uint16_t kAlarm = 0xE104;   // n: request node 0 n cycles from now
constexpr uint16_t kPlainIo = 0xE106;
constexpr uint16_t kSfr = 0xFF40;     // storage in the SFR area, whose writes the device hears of
constexpr uint16_t kIc[2] = {0xFF60, 0xFF62};
constexpr unsigned kNode[2] = {20, 21};
constexpr uint16_t kPecPointers = 0xEC40;

class Probe final : public Device {
   public:
    Probe() : Device("probe", sim::common::Timing::Timed) {
    }
    void attach(Machine& machine) override {
        Device::attach(machine);
        machine.claim(kProbe, kProbe, *this, Access::Device, Access::Device);
        machine.claim(kRaise, kRaise, *this, Access::Device, Access::Device);
        machine.claim(kAlarm, kAlarm, *this, Access::Plain, Access::Device);
        machine.claim_storage(kPlainIo, kPlainIo);
        machine.claim(kSfr, kSfr, *this, Access::Plain, Access::Device);
        for (size_t k = 0; k < 2; k++) {
            machine.claim_node(kNode[k], kIc[k]);
        }
    }
    uint64_t next_event() const override {
        return alarm_;
    }
    void sync(uint64_t now) override {
        if (now >= alarm_) {
            alarm_ = sim::kNever;
            m().request(kNode[0]);
        }
    }
    uint16_t read(uint32_t address) override {
        mix(address, 0);
        return uint16_t(address == kProbe ? hash : reg(address));
    }
    void write(uint32_t address, uint16_t value, uint16_t mask) override {
        mix(address, value);
        set_reg(address, merged(address, value, mask));
        if (address == kRaise) {
            for (unsigned k = 0; k < 2; k++) {
                if ((value >> k & 1) != 0) {
                    m().request(kNode[k]);
                }
            }
        } else if (address == kAlarm) {
            alarm_ = m().now() + (value & 0xFF);
        }
    }
    uint64_t hash = 1469598103934665603ull;

   private:
    void mix(uint32_t what, uint32_t value) {
        for (const uint64_t v : {uint64_t(what), uint64_t(value), m().now()}) {
            hash = (hash ^ v) * 1099511628211ull;
        }
    }
    uint64_t alarm_ = sim::kNever;
};

struct Program {
    std::vector<uint16_t> code;
    CpuState state;
    std::vector<uint8_t> ram;  // C800h up
    std::array<uint16_t, 2> ic{};
    std::array<uint16_t, 4> pec{};  // PECC0, PECC1's control, and where the first one copies from and to
};

class Generator {
   public:
    explicit Generator(uint64_t seed) : rng_(seed) {
    }

    Program make() {
        Program p;
        code_.assign(0x100, 0xCC);  // NOPs under the vectors
        for (size_t k = 0; k < 4; k++) {  // subroutines, each calling only the ones before it
            const bool far = pick(2) != 0;
            functions_.push_back({here(), far});
            body(3 + pick(12), k);
            if (pick(6) == 0) {
                word(far ? 0x00CB : 0x00DB);  // the wrong return
            }
            word(far ? 0x00DB : 0x00CB);
        }
        const uint16_t isr = here();
        word(0x00EC | uint32_t(0xF0 + 4) << 8);  // PUSH R4
        two(0xC6, 0x03, 3);                      // SCXT DPP3, #3
        body(pick(6), 0);
        word(0x03FC);
        word(0x00FC | uint32_t(0xF0 + 4) << 8);
        word(0x88FB);
        const uint16_t trap = here();  // a hardware trap raised the CPU's level to 15: start over below it
        two(0xE6, 0x88, psw::kIen);
        const uint16_t main = here();
        two(0xE6, 0x09, 0xFB00 + 2 * pick(0x40));  // the stack from the top again, whatever the last round left
        body(20 + pick(60), functions_.size());
        two(0xEA, 0x00, main);
        for (const unsigned vector : {0u, 4u, 6u, 0xAu, kNode[0], kNode[1]}) {
            code_[2 * vector] = 0xC0FA;  // JMPS
            code_[2 * vector + 1] = vector == 0 || vector == 4 || vector == 6 || vector == 0xA ? trap : isr;
        }

        p.code = code_;
        CpuState& s = p.state;
        for (uint16_t& r : s.r) {
            r = value();
        }
        // pointers mostly into the RAM, through two windows, and mostly even
        for (const size_t r : {size_t(0), size_t(2), size_t(3), size_t(8), size_t(9)}) {
            if (pick(10) != 0) {
                s.r[r] = uint16_t((pick(2) ? 0x8000 : 0xC000) + 0x0900 + pick(0x1400));
                if (pick(10) != 0) {
                    s.r[r] &= 0xFFFE;
                }
            }
        }
        s.dpp = {uint16_t(0x300), uint16_t(pick(4) == 0 ? pick(0x400) : 0x301), 3, 3};
        s.cp = pick(8) == 0 ? uint16_t(0xF600 + 2 * pick(0x300)) : uint16_t(0xFC00);
        s.sp = uint16_t(pick(20) == 0 ? 0xFA00 + 2 * pick(0x100) : 0xFB00 + 2 * pick(0x40));
        s.stkov = 0xFA00;
        s.stkun = 0xFC00;
        s.psw = uint16_t((pick(4) != 0 ? psw::kIen : 0) | pick(32) | (pick(6) == 0 ? 0xC0 : 0));
        s.mdl = value();
        s.mdh = value();
        s.pc = kFlashBase | main;
        p.ram.resize(0x1800);
        for (uint8_t& b : p.ram) {
            b = uint8_t(rng_());
        }
        for (size_t k = 0; k < 2; k++) {
            p.ic[k] = uint16_t((pick(5) != 0 ? 0x40 : 0) | (pick(5) == 0 ? 14u + pick(2) : 1 + pick(12)) << 2 | pick(4));
        }
        p.pec = {uint16_t(pick(0x800)), uint16_t(pick(0x800)), uint16_t(0xD000 + 2 * pick(16)), uint16_t(0xD100 + 2 * pick(16))};
        return p;
    }

   private:
    struct Function {
        uint16_t at;
        bool far;
    };

    uint32_t pick(uint32_t n) {
        return uint32_t(rng_() % n);
    }
    uint16_t value() {
        static constexpr uint16_t kEdges[] = {0x0000, 0x0001, 0x7FFF, 0x8000, 0xFFFF, 0x00FF, 0x0080, 0x8080, 0x0010, 0xFFFE};
        return pick(3) == 0 ? kEdges[pick(10)] : uint16_t(rng_());
    }
    uint16_t here() const {
        return uint16_t(2 * code_.size());
    }
    void word(uint32_t w) {
        code_.push_back(uint16_t(w));
    }
    void two(uint32_t opcode, uint32_t second, uint32_t w) {
        word(opcode | second << 8);
        word(w);
    }
    // op Rn, Rm
    void rr(uint32_t opcode, uint32_t n, uint32_t m) {
        word(opcode | m << 8 | n << 12);
    }
    uint32_t reg() {
        // few registers, so that values meet
        static constexpr uint8_t kUsual[] = {1, 4, 5, 6, 7};
        return pick(6) == 0 ? pick(16) : kUsual[pick(5)];
    }
    uint32_t pointer() {
        static constexpr uint8_t kPointers[] = {0, 2, 3, 8, 9};
        return kPointers[pick(5)];
    }
    uint16_t address() {
        switch (pick(12)) {
            case 0: return uint16_t(0xFC00 + pick(0x40));  // the register bank, usually
            case 1: return uint16_t(pick(0x100));          // the flash
            case 2: return pick(2) ? kPlainIo : kProbe;
            default: return uint16_t((pick(2) ? 0x8000 : 0xC000) + 0x1000 + 2 * pick(8));
        }
    }
    // a `reg` field: a register, or now and then an SFR
    uint32_t short_reg() {
        static constexpr uint8_t kSfrs[] = {0x06, 0x07, 0x87, 0x88, 0x8E, 0x8F, (kSfr - 0xFE00) / 2, 0x03, 0x09, 0x08};
        return pick(4) == 0 ? kSfrs[pick(10)] : 0xF0 + reg();
    }
    // a bit-addressable word: a register, RAM, or an SFR (PSW, MDC, ZEROS, the device's)
    uint32_t bit_word() {
        static constexpr uint8_t kSfrs[] = {0x88, 0x87, 0x8E, 0xA0, 0xB0};
        switch (pick(4)) {
            case 0: return pick(16);
            case 1: return kSfrs[pick(5)];
            default: return 0xF0 + reg();
        }
    }

    void body(uint32_t pieces, size_t callable) {
        for (uint32_t k = 0; k < pieces; k++) {
            piece(callable);
        }
    }

    // a conditional branch over an instruction or two
    void forward() {
        const uint32_t cc = pick(16);
        if (pick(4) == 0) {
            const uint16_t over = uint16_t(here() + 4 + 4);
            two(0xEA, pick(3) == 0 ? pick(4) << 4 | 1 << 3 : cc << 4, over);
        } else {
            word(0x0D | cc << 4 | 2u << 8);
        }
        two(0x06, 0xF0 + reg(), value());
    }
    void compare() {
        switch (pick(4)) {
            case 0: rr(0x40, reg(), reg()); break;
            case 1: two(0x46, 0xF0 + reg(), value()); break;
            case 2: rr(0x41, reg(), reg()); break;
            default:  // a long one
                rr(0x20, 4, 6);
                rr(0x30, 5, 7);
                break;
        }
    }

    void piece(size_t callable) {
        const uint32_t alu = pick(8) << 4;
        switch (pick(38)) {
            case 0: case 1: case 2: rr(alu | pick(2), reg(), reg()); break;
            case 3: case 4: two(alu | 6 | pick(2), 0xF0 + reg(), value()); break;
            case 5: rr(alu | 8 | pick(2), reg(), pick(8)); break;
            case 6: rr(alu | 8 | pick(2), reg(), 8 + pick(8)); break;  // [Rw], [Rw+]
            case 7: two(alu | 2 | pick(2), short_reg(), address()); break;
            case 8: two(alu | 4 | pick(2), short_reg(), address()); break;
            case 9: rr(0xF0 | pick(2), reg(), reg()); break;
            case 10: rr(0xE0 | pick(2), pick(16), reg()); break;
            case 11: two(0xE6 | pick(2), short_reg(), value()); break;
            case 12: {  // through a pointer
                static constexpr uint8_t kLoads[] = {0xA8, 0xA9, 0x98, 0x99};
                rr(kLoads[pick(4)], reg(), pointer());
                break;
            }
            case 13: {
                static constexpr uint8_t kStores[] = {0xB8, 0xB9, 0x88, 0x89};
                rr(kStores[pick(4)], reg(), pointer());
                break;
            }
            case 14: {
                static constexpr uint8_t kOffset[] = {0xC4, 0xD4, 0xE4, 0xF4};
                two(kOffset[pick(4)], reg() << 4 | pointer(), pick(4) == 0 ? value() : 2 * pick(20));
                break;
            }
            case 15: {
                static constexpr uint8_t kCopies[] = {0xC8, 0xC9, 0xD8, 0xD9, 0xE8, 0xE9};
                rr(kCopies[pick(6)], pointer(), pointer());
                break;
            }
            case 16: {
                static constexpr uint8_t kMixed[] = {0x84, 0x94, 0xA4, 0xB4};
                two(kMixed[pick(4)], pointer(), address());
                break;
            }
            case 17: {
                static constexpr uint8_t kMoves[] = {0xF2, 0xF3, 0xF6, 0xF7, 0xC2, 0xD2, 0xC5, 0xD5};
                two(kMoves[pick(8)], short_reg(), address());
                break;
            }
            case 18: rr(pick(2) ? 0xC0 : 0xD0, reg(), reg()); break;
            case 19: {
                static constexpr uint8_t kShifts[] = {0x1C, 0x3C, 0x5C, 0x7C, 0xBC, 0x5C, 0x7C, 0x4C, 0xAC};
                rr(kShifts[pick(9)], pick(16), reg());
                break;
            }
            case 20: rr(pick(2) ? 0x0B : 0x1B, reg(), reg()); break;
            case 21: {
                static constexpr uint8_t kDivides[] = {0x4B, 0x5B, 0x6B, 0x7B};
                const uint32_t r = reg();
                if (pick(2)) {
                    two(0xE6, 0x06, pick(16));  // MDH small enough for a quotient that fits
                }
                word(kDivides[pick(4)] | (r << 4 | r) << 8);
                two(0xF2, 0xF0 + reg(), pick(2) ? 0xFE0E : 0xFE0C);
                break;
            }
            case 22: {
                static constexpr uint8_t kOnes[] = {0x81, 0xA1, 0x91, 0xB1};
                word(kOnes[pick(4)] | (reg() << 4) << 8);
                break;
            }
            case 23: {
                static constexpr uint8_t kCompares[] = {0x80, 0x90, 0xA0, 0xB0};
                rr(kCompares[pick(4)], pick(16), reg());
                forward();
                break;
            }
            case 24: case 25: compare(); forward(); break;
            case 26: {  // a counted loop
                rr(0xE0, 1 + pick(12), 10);
                const uint16_t top = here();
                rr(pick(2) ? 0x98 : 0xA8, reg() & 7u, pointer());
                rr(alu, reg() & 7u, reg());
                rr(0x28, 10, 1);
                word(0x3D | uint32_t(uint8_t((top - (here() + 2)) / 2)) << 8);
                break;
            }
            case 27: case 28:
                if (callable != 0) {
                    const Function& f = functions_[pick(uint32_t(callable))];
                    if (f.far) {
                        two(0xDA, 0xC0, f.at);
                    } else if (pick(3) == 0) {
                        compare();
                        two(0xCA, pick(16) << 4, f.at);
                    } else {
                        two(0xCA, 0x00, f.at);
                    }
                }
                break;
            case 29: {
                const uint32_t r = pick(4) == 0 ? short_reg() : 0xF0 + reg();
                word(0xEC | r << 8);
                if (pick(3) == 0) {
                    rr(alu, reg(), reg());
                }
                word(0xFC | (pick(4) == 0 ? 0xF0 + reg() : r) << 8);
                break;
            }
            case 30: {  // bits
                const uint32_t w = bit_word();
                switch (pick(5)) {
                    case 0: word((pick(2) ? 0x0E : 0x0F) | pick(16) << 4 | w << 8); break;
                    case 1: two(0x0A | pick(2) << 4, w, value()); break;
                    case 2: {
                        two(0x8A | pick(4) << 4, w, 2 | pick(16) << 12);
                        two(0x06, 0xF0 + reg(), value());
                        break;
                    }
                    default: two(0x2A | pick(6) << 4, w, bit_word() | (pick(256) << 8)); forward(); break;
                }
                break;
            }
            case 31: {  // EXTP or EXTS, by number or by register, over one to three instructions
                const uint32_t n = 1 + pick(3);
                const bool page = pick(2) != 0;
                static constexpr uint16_t kPages[] = {3, 3, 0x300, 0x000};
                static constexpr uint16_t kSegments[] = {0, 0xC0, 0, 0x20};
                const uint16_t to = page ? kPages[pick(4)] : kSegments[pick(4)];
                const uint32_t code = (page ? 4u : 0u) | (n - 1) | (pick(4) == 0 ? 8u : 0u);
                if (pick(2)) {
                    two(0xE6, 0xF0 + 12, to);
                    word(0xDC | (code << 4 | 12) << 8);
                } else {
                    two(0xD7, code << 4, to);
                }
                for (uint32_t k = 0; k < n; k++) {
                    switch (pick(4)) {
                        case 0: rr(pick(2) ? 0xA8 : 0x98, reg(), pointer()); break;
                        case 1: rr(pick(2) ? 0xB8 : 0xB9, reg(), pointer()); break;
                        case 2: two(0xF2, 0xF0 + reg(), 0xD000 + 2 * pick(8)); break;
                        default: rr(alu, reg(), reg()); break;
                    }
                }
                break;
            }
            case 32: {  // ATOMIC and EXTR
                word(0xD1 | ((pick(4) == 0 ? 8u : 0u) | 1) << 4 << 8);
                two(0xF6, 0xF0 + reg(), address());
                two(0xF2, 0xF0 + reg(), address());
                break;
            }
            case 33: {  // the device
                static constexpr uint16_t kRegisters[] = {kProbe, kRaise, kAlarm, kPlainIo, kSfr, kIc[0], kIc[1]};
                two(pick(2) ? 0xF6 : 0xF2, 0xF0 + reg(), kRegisters[pick(7)]);
                if (pick(3) == 0) {
                    two(0xE6, 0xF0 + 13, kRegisters[pick(7)]);
                    rr(pick(2) ? 0xA8 : 0xB8, reg(), 13);
                }
                break;
            }
            case 34: two(0xC6, pick(4) == 0 ? 0x87 : 0x03, 3); word(0xFC | (pick(4) == 0 ? 0x87u : 0x03u) << 8); break;
            case 35: rr(0x2B, reg(), reg()); break;
            case 36: {  // CMPI and CMPD with a word
                static constexpr uint8_t kCompares[] = {0x82, 0x92, 0xA2, 0xB2, 0x86, 0x96, 0xA6, 0xB6};
                const uint8_t op = kCompares[pick(8)];
                two(op, 0xF0 + reg(), (op & 4) ? value() : address());
                forward();
                break;
            }
            default:
                // any instruction that goes on to the next
                for (;;) {
                    const auto w = uint16_t(rng_());
                    const uint16_t next = value();
                    const Insn in = decode(kFlashBase, w, next);
                    if (transfers_control(in.op) || in.op == Op::Einit || in.op == Op::Diswdt || in.op == Op::Srvwdt ||
                        in.op == Op::Enwdt) {
                        continue;
                    }
                    word(w);
                    if (in.words == 2) {
                        word(next);
                    }
                    break;
                }
                break;
        }
    }

    std::mt19937_64 rng_;
    std::vector<uint16_t> code_;
    std::vector<Function> functions_;
};

struct Side {
    std::unique_ptr<Machine> m;
    std::shared_ptr<Probe> probe;

    Side(Engine engine, const Program& p) {
        m = std::make_unique<Machine>(MachineConfig{.engine = engine, .jit_threshold = 2});
        probe = std::make_shared<Probe>();
        m->add(probe);
        std::vector<uint8_t> image;
        for (const uint16_t w : p.code) {
            image.push_back(uint8_t(w));
            image.push_back(uint8_t(w >> 8));
        }
        m->load_flash(kFlashBase, image);
        m->reset();
        for (size_t k = 0; k < p.ram.size(); k++) {
            m->poke(uint32_t(0xC800 + k), p.ram[k]);
        }
        const auto set = [&](uint32_t address, uint16_t value) { m->write16(address, value); };
        for (size_t k = 0; k < 2; k++) {
            set(kIc[k], p.ic[k]);
            set(uint32_t(sfr::kPecc0 + 2 * k), p.pec[k]);
            set(uint32_t(kPecPointers + 4 * k), p.pec[2]);
            set(uint32_t(kPecPointers + 4 * k + 2), p.pec[3]);
        }
        const CpuState& s = p.state;
        set(sfr::kCp, s.cp);
        for (uint32_t k = 0; k < 4; k++) {
            set(sfr::kDpp0 + 2 * k, s.dpp[k]);
        }
        CpuState& mine = m->cpu();
        mine.r = s.r;
        mine.sp = s.sp;
        mine.stkov = s.stkov;
        mine.stkun = s.stkun;
        mine.mdl = s.mdl;
        mine.mdh = s.mdh;
        mine.pc = s.pc;
        m->write_psw(s.psw);
    }
};

void print_state(const char* name, const CpuState& s) {
    std::fprintf(stderr, "  %-7s pc=%06X psw=%04X sp=%04X cp=%04X md=%04X:%04X mdc=%02X ext=%d/%04X trap=%d cycles=%llu\n   ",
                 name, s.pc, s.psw, s.sp, s.cp, s.mdh, s.mdl, s.mdc, s.ext_left, s.ext_value, s.trap,
                 static_cast<unsigned long long>(s.cycles));
    for (const uint16_t r : s.r) {
        std::fprintf(stderr, " %04X", r);
    }
    std::fprintf(stderr, "\n");
}

struct Totals {
    std::atomic<uint64_t> cycles{0};
    std::atomic<uint64_t> interrupts{0};
    std::atomic<uint64_t> pec{0};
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
        for (uint16_t& w : other.code) {
            if ((w & 0xFF) == 0x00) {
                w |= 0x10;  // ADD -> ADDC
            }
        }
    }
    const Side a(Engine::Interpreter, program);
    const Side b(engine == "jit" ? Engine::Jit : Engine::Block, other);
    std::optional<Recorder> recorder;
    if (engine == "recorded") {
        b.m->record(&recorder.emplace());
    }
    std::mt19937_64 rng(seed ^ 0x9E3779B97F4A7C15ull);
    for (int k = 0; k < slices; k++) {
        const uint64_t until = a.m->now() + 1 + rng() % (k % 4 == 3 ? 4000 : 150);
        const Stop ra = a.m->run_until(until);
        const Stop rb = b.m->run_until(until);
        const Core& x = a.m->core();
        const Core& y = b.m->core();
        if (ra.kind != rb.kind || x.s != y.s || x.io != y.io || x.psram != y.psram || a.probe->hash != b.probe->hash ||
            a.m->interrupts_taken() != b.m->interrupts_taken() || a.m->pec_transfers() != b.m->pec_transfers()) {
            static std::atomic<bool> told{false};
            if (!told.exchange(true)) {
                std::fprintf(stderr, "engine-diff: seed %llu slice %d differs (stop %d vs %d), devices %s\n",
                             static_cast<unsigned long long>(seed), k, int(ra.kind), int(rb.kind),
                             a.probe->hash == b.probe->hash ? "the same" : "differ");
                print_state("interp", x.s);
                print_state(engine.c_str(), y.s);
                for (size_t at = 0; at < x.io.size(); at++) {
                    if (x.io[at] != y.io[at]) {
                        std::fprintf(stderr, "  %05zX: %02X vs %02X\n", at, x.io[at], y.io[at]);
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
    totals.interrupts += a.m->interrupts_taken();
    totals.pec += a.m->pec_transfers();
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
    if (engine != "block" && engine != "jit" && engine != "recorded" && engine != "broken") {
        std::fprintf(stderr, "usage: c166_engine_diff --engine block|jit|recorded|broken [--cases N] [--seed S] [--slices K]\n");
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
    std::printf("engine-diff %s: %d cases, %llu cycles, %llu interrupts, %llu PEC transfers, no difference", engine.c_str(),
                cases, static_cast<unsigned long long>(totals.cycles.load()),
                static_cast<unsigned long long>(totals.interrupts.load()), static_cast<unsigned long long>(totals.pec.load()));
    if (engine == "jit") {
        std::printf(" (%llu traces, %llu entries, %llu bails, %llu instructions interpreted)",
                    static_cast<unsigned long long>(totals.traces.load()), static_cast<unsigned long long>(totals.entries.load()),
                    static_cast<unsigned long long>(totals.bails.load()), static_cast<unsigned long long>(totals.interpreted.load()));
    }
    std::printf("\n");
    return 0;
}
