// e200_engine_diff: random programs on the interpreter and on another engine, compared at random points.
//
// Each case assembles a random program (integer, logical, rotate, compare, CR, branch, load/store including the update,
// multiple, byte-reversed and reserved forms, SPE, LR/CTR/XER moves, sc with a handler) into RAM, starts both machines
// from the same random registers, and runs them to the same sequence of random times (1..40 cycles apart, so blocks
// are cut by the limit as often as they run whole; in some cases up to 600, so that long traces run too), comparing
// every register, the cycle count and the memory after each. Half of the programs also touch a device that raises
// interrupts later, run the decrementer, change the MSR and SPEFSCR, remap a page, write to their own code, call and
// return. `broken` is the block engine with one register bit flipped part-way. The options: common/engine_diff.h;
// and --bench, below.
#include <chrono>
#include <ctime>
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <random>
#include <string>

#include "common/engine_diff.h"
#include "e200/assembler.h"
#include "e200/machine.h"

using namespace sim::e200;

namespace {

constexpr uint32_t kCode = 0x40000000;
constexpr uint32_t kData = 0x40010000;  // r31 points here; loads and stores stay within 4 KB of it (and across)
constexpr uint32_t kHandlers = 0x40020000;
constexpr uint32_t kDevice = 0xC3F00000;
constexpr uint32_t kWindow = 0x50000000;  // a 4 KB page programs remap between the data's two

// Reading it tells the time; what is written raises the external input that many cycles later; 4 acknowledges.
class Alarm final : public sim::common::MmioDevice {
   public:
    explicit Alarm(Machine& m) : MmioDevice("alarm", sim::common::Timing::Timed), machine_(m) {
    }
    uint64_t next_event() const override {
        return next_;
    }
    void sync(uint64_t now) override {
        if (now >= next_) {
            next_ = sim::kNever;
            machine_.set_external_input(true);
        }
    }
    uint32_t read(uint32_t offset, unsigned size) override {
        return offset == 0 ? uint32_t(host->now()) : offset * 0x01010101u >> (32 - 8 * size);
    }
    void write(uint32_t offset, unsigned, uint32_t value) override {
        if (offset == 4) {
            machine_.set_external_input(false);
        } else {
            next_ = host->now() + value % 200;
        }
    }

   private:
    Machine& machine_;
    uint64_t next_ = sim::kNever;
};

std::unique_ptr<Machine> make_machine(Engine engine) {
    MachineConfig cfg;
    cfg.engine = engine;
    auto m = std::make_unique<Machine>(cfg);
    m->map_ram(0x40000000, 0x40000);
    m->state.tlb1[1] = TlbEntry{0x80000500, 0x40000000, 0x4000003F};
    m->state.tlb1[2] = TlbEntry{0x80001500, 0x40000000, 0x4000003F};  // the other address space's
    m->state.tlb1[3] = TlbEntry{0x80000100, kDevice, kDevice | 0x3F};
    m->state.tlb1[4] = TlbEntry{0x80000100, kWindow, kData | 0x3F};
    auto alarm = std::make_shared<Alarm>(*m);
    m->add(alarm);
    m->map(kDevice, 0x1000, *alarm);
    m->state.ivpr = kHandlers;
    for (size_t v = 0; v < 16; ++v) {
        m->state.ivor[v] = uint32_t(v * 0x100);
    }
    m->translation_changed();
    return m;
}

struct Generator {
    std::mt19937 rng;
    bool system = false;     // with interrupts and changes of mode
    bool rewriting = false;  // with stores to its own code
    explicit Generator(uint32_t seed) : rng(seed) {
    }
    // A register's value: small, anything, or a number of the SPE's, special ones included
    uint32_t value() {
        static constexpr uint32_t kSpecial[] = {0x00000000, 0x80000000, 0x00000001, 0x807FFFFF, 0x00800000, 0x7F7FFFFF,
                                                0x7F800000, 0xFF800000, 0x7FC00000, 0x3F800000, 0xBF800000, 0x4F000000,
                                                0xCF000000, 0x4F800000, 0xFFFFFFFF, 0x7FFFFFFF};
        switch (u(8)) {
            case 0: return u(64);
            case 1: case 2: return kSpecial[u(uint32_t(std::size(kSpecial)))];
            case 3: case 4: case 5: return (uint32_t(rng()) & 0x807FFFFF) | ((97 + u(64)) << 23);
            default: return uint32_t(rng());
        }
    }
    uint32_t u(uint32_t n) {
        return uint32_t(rng() % n);
    }
    int reg() {
        return int(u(31));  // r0..r30: r31 is the data base
    }
    bool coin() {
        return u(2) == 0;
    }

    void instruction(Asm& a, std::vector<Asm::Label>& forward) {
        const int d = reg(), x = reg(), y = reg();
        const int16_t simm = int16_t(int32_t(u(65536)) - 32768);
        const uint16_t uimm = uint16_t(u(65536));
        const bool rc = coin();
        switch (u(system ? 78 : 66)) {
            case 0: a.addi(d, x, simm); break;
            case 1: a.addis(d, x, simm); break;
            case 2: a.addic(d, x, simm); break;
            case 3: a.addic_(d, x, simm); break;
            case 4: a.subfic(d, x, simm); break;
            case 5: a.mulli(d, x, simm); break;
            case 6: a.add(d, x, y, rc, coin()); break;
            case 7: a.addc(d, x, y, rc, coin()); break;
            case 8: a.adde(d, x, y, rc, coin()); break;
            case 9: a.subf(d, x, y, rc, coin()); break;
            case 10: a.subfe(d, x, y, rc, coin()); break;
            case 11: a.neg(d, x, rc, coin()); break;
            case 12: a.mullw(d, x, y, rc, coin()); break;
            case 13: coin() ? a.mulhw(d, x, y) : a.mulhwu(d, x, y); break;
            case 14: coin() ? a.divw(d, x, y, rc, coin()) : a.divwu(d, x, y, rc, coin()); break;
            case 15:
                switch (u(8)) {
                    case 0: a.and_(d, x, y, rc); break;
                    case 1: a.andc(d, x, y, rc); break;
                    case 2: a.or_(d, x, y, rc); break;
                    case 3: a.orc(d, x, y, rc); break;
                    case 4: a.xor_(d, x, y, rc); break;
                    case 5: a.nand(d, x, y, rc); break;
                    case 6: a.nor(d, x, y, rc); break;
                    default: a.eqv(d, x, y, rc); break;
                }
                break;
            case 16:
                switch (u(6)) {
                    case 0: a.ori(d, x, uimm); break;
                    case 1: a.oris(d, x, uimm); break;
                    case 2: a.xori(d, x, uimm); break;
                    case 3: a.andi_(d, x, coin() ? uimm : coin() ? uint16_t(0xFF) : uint16_t(0xFFFF)); break;
                    case 4: a.andis_(d, x, uimm); break;
                    default: a.extsb(d, x, rc); break;
                }
                break;
            case 17: coin() ? a.extsh(d, x, rc) : a.cntlzw(d, x, rc); break;
            case 18: a.rlwinm(d, x, int(u(32)), int(u(32)), int(u(32)), rc); break;
            case 19: a.rlwnm(d, x, y, int(u(32)), int(u(32)), rc); break;
            case 20: a.rlwimi(d, x, int(u(32)), int(u(32)), int(u(32)), rc); break;
            case 21:
                switch (u(4)) {
                    case 0: a.slw(d, x, y, rc); break;
                    case 1: a.srw(d, x, y, rc); break;
                    case 2: a.sraw(d, x, y, rc); break;
                    default: a.srawi(d, x, int(u(32)), rc); break;
                }
                break;
            case 22: coin() ? a.cmpw(int(u(8)), x, y) : a.cmplw(int(u(8)), x, y); break;
            case 23: coin() ? a.cmpwi(int(u(8)), x, simm) : a.cmplwi(int(u(8)), x, uimm); break;
            case 24: a.isel(d, x, y, int(u(32))); break;
            case 25: coin() ? a.mtcrf(int(u(256)), x) : a.mfcr(d); break;
            case 26: coin() ? a.crxor(int(u(32)), int(u(32)), int(u(32))) : a.cror(int(u(32)), int(u(32)), int(u(32)));
                break;
            case 27: {
                const int spr = u(3) == 0 ? 1 : coin() ? 8 : 9;
                coin() ? a.mtspr(spr, x) : a.mfspr(d, spr);
                break;
            }
            // memory, relative to r31 (data) through a scratch base r30 = r31 + small offset
            case 28: case 29: case 30: {
                const int16_t off = int16_t(int32_t(u(4100)) - 4);
                switch (u(10)) {
                    case 0: a.lwz(d, off, 31); break;
                    case 1: a.lbz(d, off, 31); break;
                    case 2: a.lhz(d, off, 31); break;
                    case 3: a.lha(d, off, 31); break;
                    case 4: a.stw(x, off, 31); break;
                    case 5: a.stb(x, off, 31); break;
                    case 6: a.sth(x, off, 31); break;
                    case 7:
                        a.addi(30, 31, int16_t(u(4000)));
                        coin() ? a.lwzu(d == 30 ? 29 : d, int16_t(u(64)), 30) : a.stwu(x, int16_t(u(64)), 30);
                        break;
                    case 8:
                        a.li(30, int16_t(u(4096)));
                        coin() ? a.lwzx(d == 30 ? 29 : d, 31, 30) : a.stwx(x, 31, 30);
                        break;
                    default:
                        a.li(30, int16_t(u(4096)));
                        coin() ? a.lwbrx(d == 30 ? 29 : d, 31, 30) : a.stwbrx(x, 31, 30);
                        break;
                }
                break;
            }
            case 31: {
                const int first = 24 + int(u(7));
                a.addi(30, 31, int16_t(u(1000) * 4));
                coin() ? a.stmw(first, 0, 30) : a.lmw(first == 30 ? 29 : first, 0, 30);
                break;
            }
            case 32:
                a.addi(30, 31, int16_t(u(64) * 4));
                coin() ? a.lwarx(d == 30 ? 29 : d, 0, 30) : a.stwcx_(x, 0, 30);
                break;
            case 33: a.efsadd(d, x, y); break;
            case 34: a.efsmul(d, x, y); break;
            case 35: coin() ? a.efsdiv(d, x, y) : a.efssub(d, x, y); break;
            case 36: coin() ? a.efscfsi(d, x) : a.efsctsiz(d, x); break;
            case 37: a.efscmpgt(int(u(8)), x, y); break;
            // a forward branch over a few instructions (bound later)
            case 38: case 39: {
                forward.push_back(a.label());
                switch (u(4)) {
                    case 0: a.b(forward.back()); break;
                    case 1: a.beq(forward.back(), int(u(8))); break;
                    case 2: a.blt(forward.back(), int(u(8))); break;
                    default: a.bgt(forward.back(), int(u(8))); break;
                }
                break;
            }
            case 40: a.sc(); break;
            case 41: a.mtcrf(0xFF, x); break;
            case 42: a.nop(); break;
            case 43: a.dcbz(31, 30); break;
            case 44:
                switch (u(6)) {
                    case 0: a.addme(d, x, rc); break;
                    case 1: a.addze(d, x, rc); break;
                    case 2: a.subfze(d, x, rc); break;
                    case 3: xform(a, 232, d, x, 0, rc); break;  // subfme
                    default: a.subfc(d, x, y, rc, coin()); break;
                }
                break;
            case 45: case 46: {
                static constexpr uint32_t kCrOps[] = {33, 129, 193, 225, 257, 289, 417, 449};
                a.word((19u << 26) | (u(32) << 21) | (u(32) << 16) | (u(32) << 11) | (kCrOps[u(8)] << 1));
                break;
            }
            case 47:
                if (coin()) {
                    a.word((19u << 26) | (u(8) << 23) | (u(8) << 18));  // mcrf
                } else {
                    a.word((31u << 26) | (u(8) << 23) | (512u << 1));  // mcrxr
                }
                break;
            case 48: case 49: {  // the indexed loads and stores, with and without update
                static constexpr uint32_t kOps[] = {23, 55, 87, 119, 279, 311, 343, 375, 151, 183, 215, 247, 407, 439, 790, 918};
                a.addi(30, 31, int16_t(u(4096)));
                a.li(29, int16_t(u(64)));
                xform(a, kOps[u(16)], int(u(29)), 30, 29, false);
                break;
            }
            case 50: {  // the ones with a displacement and update
                static constexpr uint32_t kOps[] = {33, 35, 37, 39, 41, 43, 45};
                a.addi(30, 31, int16_t(u(4096)));
                a.word((kOps[u(7)] << 26) | (u(29) << 21) | (30u << 16) | u(32));
                break;
            }
            case 51: {  // a structure's fields, through one base
                a.addi(30, 31, int16_t(u(4090)));
                for (int k = 0; k < 4; ++k) {
                    const auto off = int16_t(u(40));
                    coin() ? a.lwz(int(u(29)), off, 30) : a.stw(int(u(29)), off, 30);
                }
                break;
            }
            case 52: a.li32(d, value()); break;
            case 53: {  // max and min, as a compiler does
                const int f = int(u(8));
                a.cmpw(f, x, y);
                a.isel(coin() ? d : x, x, y, 4 * f + int(u(4)));
                break;
            }
            case 54: a.cmpwi(int(u(8)), x, int16_t(u(3))); break;
            case 55: case 56: {
                static constexpr uint32_t kOps[] = {0x2C0, 0x2C1, 0x2C8, 0x2C9};
                a.efs(kOps[u(4)], d, coin() ? x : y, y);
                break;
            }
            case 57: {
                static constexpr uint32_t kOps[] = {0x2C4, 0x2C5, 0x2C6};
                a.efs(kOps[u(3)], d, x, 0);
                break;
            }
            case 58: {
                static constexpr uint32_t kOps[] = {0x2CC, 0x2CD, 0x2CE, 0x2DC, 0x2DD, 0x2DE};
                a.efs(kOps[u(6)], int(u(8)) << 2, x, coin() ? x : y);
                break;
            }
            case 59: {
                static constexpr uint32_t kOps[] = {0x2D0, 0x2D1, 0x2D2, 0x2D3, 0x2D4, 0x2D5, 0x2D6, 0x2D7, 0x2D8, 0x2DA};
                a.efs(kOps[u(10)], d, 0, x);
                break;
            }
            case 60: {  // a call over its function, which returns
                const auto over = a.label();
                const auto function = a.label();
                a.bl(function);
                a.b(over);
                a.bind(function);
                a.add(d, x, y);
                if (coin()) {
                    a.cmpwi(0, d, 0);
                    a.word((19u << 26) | (12u << 21) | (u(4) << 16) | (16u << 1));  // bclr, if
                    a.addi(d, d, 1);
                }
                a.blr();
                a.bind(over);
                break;
            }
            case 61:  // through CTR, or LR, to the next instruction
                a.li32(30, a.here() + 16);
                if (coin()) {
                    a.mtctr(30);
                    coin() ? a.bctr() : a.bctrl();
                } else {
                    a.mtlr(30);
                    coin() ? a.blr() : a.blrl();
                }
                break;
            case 62: {  // a counted loop
                a.li(30, int16_t(1 + u(20)));
                a.mtctr(30);
                const auto loop = a.label();
                a.bind(loop);
                a.addi(d, d, 3);
                a.xor_(x, y, d);
                a.bc(coin() ? 16 : 18, 0, loop);
                break;
            }
            case 63: a.lwz(d, int16_t(u(0x1000)), 31); break;
            case 64: a.andi_(d, x, uint16_t(1u << u(16))); break;
            case 65:
                if (rewriting) {  // one instruction of the program over another
                    a.li32(30, kCode + 4 * u(150));
                    a.lwz(29, 0, 30);
                    a.stw(29, int16_t(4 * u(20)), 30);
                } else {
                    a.nop();
                }
                break;

            // ---- what changes how the program runs
            case 66: a.wrteei(int(u(2))); break;
            case 67: coin() ? a.wrtee(x) : a.mfmsr(d); break;
            case 68: case 69:
                a.li32(30, kDevice);
                switch (u(4)) {
                    case 0: a.lwz(d == 30 ? 29 : d, 0, 30); break;
                    case 1: a.lhz(d == 30 ? 29 : d, int16_t(2 * u(8)), 30); break;
                    case 2: a.stw(x, 0, 30); break;
                    default: a.stw(x, 4, 30); break;
                }
                break;
            case 70:
                a.li32(30, 1 + u(300));
                a.mtspr(spr::kDec, 30);
                break;
            case 71:
                a.li32(30, coin() ? kTcrDie : 0);
                a.mtspr(spr::kTcr, 30);
                break;
            case 72: {
                static constexpr uint32_t kBits[] = {kMsrEe, kMsrCe, kMsrDs, kMsrIs, kMsrPr, kMsrSpe};
                a.li32(30, kMsrMe | kBits[u(6)] | kBits[u(6)]);
                a.mtmsr(30);
                break;
            }
            case 73: {  // the rounding mode, and the sticky flags
                a.li32(30, coin() ? 0 : u(4) | (u(8) << 20));
                a.mtspr(spr::kSpefscr, 30);
                break;
            }
            case 74: {
                static constexpr int kSprs[] = {spr::kSpefscr, spr::kTbl, spr::kDec, spr::kSprg0, spr::kSprg3, spr::kSrr1, spr::kEsr};
                a.mfspr(d, kSprs[u(7)]);
                break;
            }
            case 75: a.mtspr(coin() ? spr::kSprg0 : spr::kSprg3, x); break;
            case 76:  // the window's page is one of the data's two, or not there
                a.li32(30, 0x10040000);
                a.mtspr(spr::kMas0, 30);
                a.li32(30, coin() ? 0x80000100 : 0xC0000100);
                a.mtspr(spr::kMas1, 30);
                a.li32(30, kWindow);
                a.mtspr(spr::kMas2, 30);
                a.li32(30, (coin() ? kData : kData + 0x1000) | 0x3F);
                a.mtspr(spr::kMas3, 30);
                a.tlbwe();
                break;
            default:
                a.li32(30, kWindow);
                coin() ? a.lwz(d == 30 ? 29 : d, int16_t(u(0x1000)), 30) : a.stw(x, int16_t(u(0x1000)), 30);
                break;
        }
    }
    static void xform(Asm& a, uint32_t op, int d, int x, int y, bool rc) {
        a.word((31u << 26) | (uint32_t(d) << 21) | (uint32_t(x) << 16) | (uint32_t(y) << 11) | (op << 1) | (rc ? 1u : 0u));
    }

    // A program: random instructions, forward branches bound a few instructions on, and a jump back to the start.
    Asm program(size_t length) {
        Asm a(kCode);
        auto start = a.label();
        a.bind(start);
        std::vector<Asm::Label> forward;
        std::vector<std::pair<Asm::Label, size_t>> pending;
        for (size_t i = 0; i < length; ++i) {
            const size_t before = forward.size();
            instruction(a, forward);
            if (forward.size() > before) {
                pending.push_back({forward.back(), i + 1 + u(6)});
            }
            for (auto it = pending.begin(); it != pending.end();) {
                if (it->second <= i) {
                    a.bind(it->first);
                    it = pending.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& p : pending) {
            a.bind(p.first);
        }
        a.b(start);
        return a;
    }
};

void load(Machine& m, const Asm& a) {
    const auto bytes = a.bytes();
    m.load_image(a.origin(), bytes.data(), bytes.size());
}

// The handlers: sc and what came between two instructions return to the next one, every other interrupt over the
// instruction, in supervisor state.
void install_handlers(Machine& m) {
    for (uint32_t v = 0; v < 16; ++v) {
        Asm h(kHandlers + v * 0x100);
        if (v == uint32_t(Vector::ExternalInput)) {
            h.li32(29, kDevice);
            h.stw(29, 4, 29);
        } else if (v == uint32_t(Vector::Decrementer)) {
            h.li32(29, kTsrDis);
            h.mtspr(spr::kTsr, 29);
        } else if (v != uint32_t(Vector::SystemCall)) {
            h.mfspr(29, spr::kSrr1);
            h.rlwinm(29, 29, 0, 18, 16);  // PR
            h.mtspr(spr::kSrr1, 29);
            h.mfspr(29, spr::kSrr0);
            h.addi(29, 29, 4);
            h.mtspr(spr::kSrr0, 29);
        }
        h.addi(28, 28, 1);
        h.rfi();
        load(m, h);
    }
}

bool compare(const Machine& a, const Machine& b, std::string* why) {
    const CpuState& x = a.state;
    const CpuState& y = b.state;
    char buf[160];
    for (size_t r = 0; r < 32; ++r) {
        if (x.gpr[r] != y.gpr[r]) {
            std::snprintf(buf, sizeof buf, "r%zu %08x != %08x", r, x.gpr[r], y.gpr[r]);
            *why = buf;
            return false;
        }
    }
    const struct {
        const char* name;
        uint64_t p, q;
    } fields[] = {
        {"pc", x.pc, y.pc},       {"cr", x.cr, y.cr},         {"xer", x.xer, y.xer},
        {"lr", x.lr, y.lr},       {"ctr", x.ctr, y.ctr},      {"msr", x.msr, y.msr},
        {"srr0", x.srr0, y.srr0}, {"srr1", x.srr1, y.srr1}, {"esr", x.esr, y.esr}, {"dear", x.dear, y.dear},
        {"sprg0", x.sprg[0], y.sprg[0]}, {"sprg3", x.sprg[3], y.sprg[3]}, {"tsr", x.tsr, y.tsr}, {"mcsrr0", x.mcsrr0, y.mcsrr0},
        {"cycles", x.cycles, y.cycles}, {"spefscr", x.spefscr, y.spefscr},
        {"reserved", x.reserved, y.reserved},
    };
    for (const auto& f : fields) {
        if (f.p != f.q) {
            std::snprintf(buf, sizeof buf, "%s %llx != %llx", f.name, static_cast<unsigned long long>(f.p), static_cast<unsigned long long>(f.q));
            *why = buf;
            return false;
        }
    }
    auto& ma = const_cast<Machine&>(a);
    auto& mb = const_cast<Machine&>(b);
    if (std::memcmp(ma.host(kCode), mb.host(kCode), 0x40000) != 0) {
        *why = "memory differs";
        return false;
    }
    return true;
}

}  // namespace

namespace {

// --bench [ENGINE [WORKLOAD [SCALE]]]: workloads like compiled firmware, on each engine (or one), in 100 us quanta:
//   checksum  a load/ALU/store loop with a compare and a counted branch
//   calls     a function call per iteration: stack frame, LR save and restore, a leaf call, return
//   float     SPE single-precision multiply-add and compare
//   copy      a byte copy (lbzu/stbu) and a word clear
Asm bench_checksum() {
    Asm a(kCode);
    auto outer = a.label();
    auto inner = a.label();
    a.bind(outer);
    a.li32(3, kData);
    a.li(4, 256);
    a.mtctr(4);
    a.bind(inner);
    a.lwz(5, 0, 3);
    a.add(6, 6, 5);
    a.rlwinm(7, 6, 3, 0, 31);
    a.xor_(6, 6, 7);
    a.stw(6, 4, 3);
    a.addi(3, 3, 8);
    a.cmplw(0, 3, 4);
    a.bdnz(inner);
    a.b(outer);
    return a;
}

Asm bench_calls() {
    Asm a(kCode);
    auto loop = a.label();
    auto fn = a.label();
    auto leaf = a.label();
    a.li32(1, kData + 0x1F00);  // the stack
    a.li(20, 0);
    a.bind(loop);
    a.mr(3, 20);
    a.bl(fn);
    a.add(21, 21, 3);
    a.addi(20, 20, 1);
    a.cmpwi(0, 20, 1000);
    a.blt(loop);
    a.li(20, 0);
    a.b(loop);
    // fn(x): a frame, LR saved, two callee-saved registers, a leaf call
    a.bind(fn);
    a.stwu(1, -32, 1);
    a.mflr(0);
    a.stw(0, 36, 1);
    a.stw(30, 24, 1);
    a.stw(31, 28, 1);
    a.mr(31, 3);
    a.addi(3, 3, 7);
    a.bl(leaf);
    a.add(3, 3, 31);
    a.lwz(0, 36, 1);
    a.lwz(30, 24, 1);
    a.lwz(31, 28, 1);
    a.mtlr(0);
    a.addi(1, 1, 32);
    a.blr();
    a.bind(leaf);
    a.slwi(4, 3, 2);
    a.cmpwi(0, 4, 100);
    a.isel(3, 4, 3, 1);
    a.blr();
    return a;
}

Asm bench_float() {
    Asm a(kCode);
    auto loop = a.label();
    auto skip = a.label();
    a.li32(3, 0x3F800000);   // 1.0
    a.li32(4, 0x3F7FBE77);   // 0.999
    a.li32(5, 0);
    a.li32(9, kData);
    a.bind(loop);
    a.lwz(6, 0, 9);
    a.efsmul(3, 3, 4);
    a.efsadd(5, 5, 3);
    a.efscmpgt(1, 5, 4);
    a.ble(skip, 1);
    a.efsmul(5, 5, 4);
    a.bind(skip);
    a.stw(5, 4, 9);
    a.b(loop);
    return a;
}

Asm bench_copy() {
    Asm a(kCode);
    auto outer = a.label();
    auto copy = a.label();
    auto clear = a.label();
    a.bind(outer);
    a.li32(3, kData - 1);
    a.li32(4, kData + 0x800 - 1);
    a.li(5, 1024);
    a.mtctr(5);
    a.bind(copy);
    a.lbzu(6, 1, 3);
    a.stbu(6, 1, 4);
    a.bdnz(copy);
    a.li32(3, kData + 0x1000);
    a.li(5, 256);
    a.mtctr(5);
    a.li(6, 0);
    a.bind(clear);
    a.stw(6, 0, 3);
    a.addi(3, 3, 4);
    a.bdnz(clear);
    a.b(outer);
    return a;
}

int bench(const std::string& only, const std::string& workload, uint64_t scale) {
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);  // a performance core where there is one
#endif
    const struct {
        const char* name;
        Asm (*program)();
    } workloads[] = {{"checksum", bench_checksum}, {"calls", bench_calls}, {"float", bench_float}, {"copy", bench_copy}};
    for (const auto& w : workloads) {
        if (!workload.empty() && workload != w.name) {
            continue;
        }
        for (Engine e : {Engine::Interpreter, Engine::Block, Engine::Jit}) {
            const char* name = e == Engine::Interpreter ? "interpreter" : e == Engine::Block ? "block" : "jit";
            if (!only.empty() && only != name) {
                continue;
            }
            const uint64_t cycles = e == Engine::Interpreter ? 20'000'000 : e == Engine::Block ? 30'000'000
                                                                                                : 100'000'000 * scale;
            // the best of five runs of thread CPU time: other work on the machine only ever slows a run down
            double best = 1e30;
            for (int rep = 0; rep < 5; ++rep) {
                auto m = make_machine(e);
                load(*m, w.program());
                m->state.pc = kCode;
                timespec t0{}, t1{};
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
                m->run_until(cycles);
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1);
                best = std::min(best, double(t1.tv_sec - t0.tv_sec) + double(t1.tv_nsec - t0.tv_nsec) * 1e-9);
            }
            const double s = best;
            std::printf("%-9s %-12s %7.1f M instructions/s (%4.1fx real time at 125 MHz)\n", w.name, name,
                        double(cycles) / s / 1e6, double(cycles) / s / 125e6);
        }
    }
    return 0;
}

std::optional<std::string> run_case(const sim::common::EngineDiffCase& c, sim::common::EngineDiffTotals& totals) {
    const bool broken = c.engine == "broken";
    Generator g(uint32_t(c.seed * 7919u));
    g.system = g.coin();
    g.rewriting = g.u(4) == 0;
    const Asm program = g.program(20 + g.u(120));
    const uint32_t longest = g.u(4) == 0 ? 600 : 40;
    auto ref = make_machine(Engine::Interpreter);
    auto test = make_machine(c.engine == "jit" ? Engine::Jit : Engine::Block);
    test->set_jit_threshold(3, 5);  // (short programs: they would hardly be translated, nor a trace reviewed)
    for (Machine* m : {ref.get(), test.get()}) {
        load(*m, program);
        install_handlers(*m);
    }
    // the same random registers and data on both
    Generator init(uint32_t(c.seed * 104729u));
    for (size_t r = 0; r < 31; ++r) {
        const uint32_t v = init.value();
        ref->state.gpr[r] = test->state.gpr[r] = v;
    }
    ref->state.gpr[31] = test->state.gpr[31] = kData;
    ref->state.cr = test->state.cr = uint32_t(init.rng());
    ref->state.xer = test->state.xer = uint32_t(init.rng()) & 0xE0000000;
    ref->state.ctr = test->state.ctr = init.u(50);
    for (uint32_t off = 0; off < 0x2000; off += 4) {
        const uint32_t v = uint32_t(init.rng());
        const uint8_t bytes[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
        ref->load_image(kData + off, bytes, 4);
        test->load_image(kData + off, bytes, 4);
    }
    ref->state.spefscr = test->state.spefscr = init.coin() ? 0 : kSpefscrFxs;
    if (g.system) {
        ref->state.hid0 = test->state.hid0 = kHid0Tben;
    }
    ref->state.pc = test->state.pc = kCode;

    uint64_t t = 0;
    for (uint64_t k = 0; k < c.slices; ++k) {
        t += 1 + g.u(longest);
        const Stop sa = ref->run_until(t);
        const Stop sb = test->run_until(t);
        if (broken && k == 20) {
            test->state.gpr[g.u(31)] ^= 0x10;
        }
        std::string why;
        if (sa.kind != sb.kind) {
            why = "stop kinds differ";
        }
        if (!why.empty() || !compare(*ref, *test, &why)) {
            return "at t=" + std::to_string(t) + ": " + why;
        }
        if (sa.kind == StopKind::Checkstop) {
            break;
        }
    }
    totals.add("cycles", ref->now());
    if (const auto* js = test->jit_stats()) {
        totals.add("blocks run", js->blocks_run);
        totals.add("instructions interpreted", js->interpreted);
    }
    return std::nullopt;
}

constexpr std::string_view kDiffEngines[] = {"block", "jit", "broken"};

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--bench") {
        return bench(argc >= 3 ? argv[2] : "", argc >= 4 ? argv[3] : "", argc >= 5 ? std::strtoull(argv[4], nullptr, 0) : 1);
    }
    return sim::common::run_engine_diff({.name = "e200_engine_diff",
                                         .engines = kDiffEngines,
                                         .host_has_jit = jit::host_supported(),
                                         .slices = 150,
                                         .run = run_case},
                                        argc, argv);
}
