// The CPU's specification: cases that say what some instructions change, as the definition of the instructions has it
// and not as an engine does.
//
// A case starts from a state in which every register, both files, the control registers and a window of memory hold
// something of their own, and lists only what its code changes: everything else has to come out as it was. What is
// compared is all of the state, all of memory, how the run ended and where, and, where a case lists them, the accesses
// and what the environment was told, in order.
#pragma once

#include <array>
#include <cstdint>
#include <format>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "mcore/assembler.h"
#include "mcore/cpu.h"
#include "mcore/decode.h"
#include "mctest/test.h"

namespace sim::mcore::test {

inline constexpr uint32_t kCode = 0x4000;  // where a case's code starts
inline constexpr uint32_t kWindow = 0x8000;
inline constexpr uint32_t kWindowSize = 0x100;
inline constexpr uint32_t kMemory = 0x10000;  // from 0 on
inline constexpr uint32_t kSupervisor = psr::kS;

// What everything holds that a case does not mention
constexpr uint32_t some_register(uint32_t n) { return 0x5A5A0000u | (n * 0x111); }
constexpr uint32_t some_alternate(uint32_t n) { return 0xA5A50000u | (n * 0x111); }
constexpr uint32_t some_control(uint32_t n) { return n == control::kVbr ? 0 : 0xC0DE0000u | n; }
constexpr uint8_t some_byte(uint32_t a) { return uint8_t((a * 7 + 0x3D) ^ (a >> 8)); }

struct Access {
    bool write;
    uint32_t address;
    unsigned size;
    uint32_t value;
    bool operator==(const Access&) const = default;
};

// What the environment was told of
struct Told {
    enum class What : uint8_t { Trap, Rte, Rfi, Special, Mtcr, Psr, Privilege };
    What what;
    uint32_t a = 0;  // a trap's number, a control register, ...
    uint32_t b = 0;
    uint32_t pc = 0;
    bool operator==(const Told&) const = default;
};

// How the environment's own stops differ (Stop::detail)
enum class Why : uint8_t { AtEnd = 1, Refused, Told };

// Flat memory. The run ends where the case does, or at a stop.
struct Env {
    std::vector<uint8_t> memory = std::vector<uint8_t>(kMemory);
    std::vector<Insn> decoded = std::vector<Insn>(kMemory / 2);
    Stop pending{};
    uint32_t end = 0;
    std::vector<Access> accesses;
    std::vector<Told> told;
    bool trap_goes_on = false;  // at the next instruction; or it stops the run
    bool telling_stops = false;
    int64_t refused = -1;       // an access that has this byte in it
    uint32_t handler = 0;       // of a privilege violation; 0: it stops the run
    Insn last{.op = Op::Bkpt};

    void stop(Why why, uint32_t pc, uint32_t value = 0) {
        pending = {.kind = StopKind::Event, .detail = uint8_t(why), .word = word(pc), .pc = pc, .value = value};
    }
    bool pending_completes() const { return false; }
    bool refuse(uint32_t a, unsigned size, uint32_t pc) {
        if (refused < int64_t{a} || refused >= int64_t{a} + size) {
            return false;
        }
        stop(Why::Refused, pc, a);
        return true;
    }

    uint32_t read16(uint32_t a) const { return pick(a, 2); }
    uint32_t pick(uint32_t a, unsigned size) const {
        uint32_t v = 0;
        for (unsigned k = 0; k < size; ++k) {
            v = (v << 8) | memory[(a + k) % kMemory];
        }
        return v;
    }
    const Insn* fetch(uint32_t pc) {
        if (pc == end) {
            return &last;
        }
        if (pc >= kMemory || pc % 2 != 0) {
            return nullptr;
        }
        Insn& in = decoded[pc / 2];
        if (in.op == Op::Undecoded) {
            in = decode(word(pc), pc);
        }
        return &in;
    }
    uint16_t word(uint32_t pc) const { return uint16_t(read16(pc)); }
    uint32_t read(uint32_t a, unsigned size, uint32_t pc) {
        if (refuse(a, size, pc)) {
            return 0xDEADDEAD;
        }
        const uint32_t v = pick(a, size);
        accesses.push_back({false, a, size, v});
        return v;
    }
    uint32_t read_lit(uint32_t a, uint32_t pc) { return read(a, 4, pc); }
    void write(uint32_t a, unsigned size, uint32_t v, uint32_t pc) {
        if (refuse(a, size, pc)) {
            return;
        }
        accesses.push_back({true, a, size, v});
        for (unsigned k = 0; k < size; ++k) {
            memory[(a + k) % kMemory] = uint8_t(v >> (8 * (size - 1 - k)));
        }
    }
    void register_list(bool) {}
    // (a cycle for every instruction: what they take is the cost model's test's)
    uint32_t insn_cost(const CpuState&, const Insn&, uint32_t) const { return 1; }

    bool on_trap(CpuState&, uint32_t n, uint32_t& pc) {
        told.push_back({Told::What::Trap, n, 0, pc});
        if (trap_goes_on) {
            pc += kInstructionSize;
            return true;
        }
        stop(Why::Told, pc);
        return false;
    }
    // As the machine has it: bit 0 of the pc does not count, and the PSR gets the bits it has.
    bool on_rte(CpuState& s, bool fast, uint32_t& pc) {
        told.push_back({fast ? Told::What::Rfi : Told::What::Rte, 0, 0, pc});
        pc = s.cr[fast ? control::kFpc : control::kEpc] & ~1u;
        s.write_psr(s.cr[fast ? control::kFpsr : control::kEpsr] & psr::kWritable);
        return true;
    }
    bool on_special(CpuState&, Op op, uint32_t& pc) {
        if (pc == end) {
            stop(Why::AtEnd, pc);
            return false;
        }
        told.push_back({Told::What::Special, uint32_t(op), 0, pc});
        stop(Why::Told, pc);
        return false;
    }
    void on_privilege(CpuState&, uint32_t& pc) {
        told.push_back({Told::What::Privilege, 0, 0, pc});
        if (handler != 0) {
            pc = handler;
        } else {
            stop(Why::Told, pc);
        }
    }
    void on_mtcr(CpuState&, uint32_t n, uint32_t v, uint32_t pc) { tell({Told::What::Mtcr, n, v, pc}); }
    void on_psr(CpuState&, bool set, uint32_t flags, uint32_t pc) { tell({Told::What::Psr, set ? 1u : 0u, flags, pc}); }
    void on_idly4(uint32_t) {}
    void tell(const Told& what) {
        told.push_back(what);
        if (telling_stops) {
            stop(Why::Told, what.pc);
        }
    }
};

struct Case {
    std::string name;
    std::vector<std::pair<uint32_t, std::vector<uint16_t>>> code;  // the first is at kCode
    uint32_t end = 0;  // 0: after the first
    std::map<unsigned, uint32_t> before, alternate_before, control_before;
    uint32_t psr_before = kSupervisor;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> memory_before;
    // What the code changes. The files as they are named after it.
    std::map<unsigned, uint32_t> after, control_after;
    int c_after = -1;
    int af_after = -1;
    int64_t psr_after = -1;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> memory_after;
    StopKind stop = StopKind::Event;
    Why why = Why::AtEnd;
    int64_t stop_pc = -1;
    int64_t stop_value = -1;
    int64_t stop_word = -1;
    bool has_accesses = false;
    std::vector<Access> accesses;
    bool has_told = false;
    std::vector<Told> told;
    uint64_t limit = 100000;
    bool trap_goes_on = false;
    bool telling_stops = false;
    int64_t refused = -1;
    uint32_t handler = 0;

    static std::vector<uint8_t> bytes_of(uint32_t v) {
        return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    }
    Case& at(uint32_t a, std::vector<uint16_t> words) { code.emplace_back(a, std::move(words)); return *this; }
    Case& to(uint32_t a) { end = a; return *this; }
    Case& r(unsigned n, uint32_t v) { before[n] = v; return *this; }
    Case& c(uint32_t v) { psr_before = (psr_before & ~1u) | (v & 1); return *this; }
    Case& psr(uint32_t v) { psr_before = v; return *this; }
    Case& mem(uint32_t a, std::vector<uint8_t> b) { memory_before.emplace_back(a, std::move(b)); return *this; }
    Case& mem32(uint32_t a, uint32_t v) { return mem(a, bytes_of(v)); }
    Case& xr(unsigned n, uint32_t v) { after[n] = v; return *this; }
    Case& xcr(unsigned n, uint32_t v) { control_after[n] = v; return *this; }
    Case& xc(int v) { c_after = v; return *this; }
    Case& xaf(int v) { af_after = v; return *this; }
    Case& xpsr(uint32_t v) { psr_after = v; return *this; }
    Case& xmem(uint32_t a, std::vector<uint8_t> b) { memory_after.emplace_back(a, std::move(b)); return *this; }
    Case& xmem32(uint32_t a, uint32_t v) { return xmem(a, bytes_of(v)); }
    Case& xstop(StopKind k, uint32_t pc) { stop = k; stop_pc = pc; return *this; }
    Case& xstop(Why w, uint32_t pc) { why = w; stop_pc = pc; return *this; }
    Case& xvalue(uint32_t v) { stop_value = v; return *this; }
    Case& xword(uint16_t v) { stop_word = v; return *this; }
    Case& xlog(std::vector<Access> l) { has_accesses = true; accesses = std::move(l); return *this; }
    Case& xtold(std::vector<Told> t) { has_told = true; told = std::move(t); return *this; }
    Case& lim(uint64_t cycles) { limit = cycles; return *this; }
    Case& refuse(uint32_t a) { refused = a; return *this; }
    Case& goes_on() { trap_goes_on = true; return *this; }
    Case& tell_stop() { telling_stops = true; return *this; }
    Case& handled_at(uint32_t a) { handler = a; return *this; }

    uint32_t ends_at() const { return end != 0 ? end : code.at(0).first + 2 * uint32_t(code.at(0).second.size()); }
};

inline Case T(std::string name, std::vector<uint16_t> words) {
    Case c;
    c.name = std::move(name);
    c.code.emplace_back(kCode, std::move(words));
    return c;
}

inline CpuState state_before(const Case& c) {
    CpuState s;
    s.write_psr(c.psr_before);
    for (unsigned n = 0; n < kRegisters; ++n) {
        s.r[n] = some_register(n);
        s.alternate[n] = some_alternate(n);
    }
    for (unsigned n = 1; n < control::kCount; ++n) {
        s.cr[n] = some_control(n);
    }
    s.cr[control::kPsr] = c.psr_before;
    for (const auto& [n, v] : c.control_before) {
        s.cr[n] = v;
    }
    for (const auto& [n, v] : c.before) {
        s.r[n] = v;
    }
    for (const auto& [n, v] : c.alternate_before) {
        s.alternate[n] = v;
    }
    return s;
}
inline void put(std::vector<uint8_t>& memory, const auto& blocks) {
    for (const auto& [at, bytes] : blocks) {
        for (size_t k = 0; k < bytes.size(); ++k) {
            memory.at(at + k) = bytes[k];
        }
    }
}
inline Env environment_of(const Case& c) {
    Env e;
    for (uint32_t a = kWindow; a < kWindow + kWindowSize; ++a) {
        e.memory[a] = some_byte(a);
    }
    for (const auto& [at, words] : c.code) {
        for (size_t k = 0; k < words.size(); ++k) {
            e.memory.at(at + 2 * k) = uint8_t(words[k] >> 8);
            e.memory.at(at + 2 * k + 1) = uint8_t(words[k]);
        }
    }
    put(e.memory, c.memory_before);
    e.end = c.ends_at();
    e.trap_goes_on = c.trap_goes_on;
    e.telling_stops = c.telling_stops;
    e.refused = c.refused;
    e.handler = c.handler;
    return e;
}

// What is not as the case says; empty if everything is. `run` is an engine: Stop(CpuState&, Env&, uint32_t pc, uint64_t
// limit).
std::string difference(const Case& c, const auto& run) {
    CpuState want = state_before(c);
    CpuState s = want;
    Env env = environment_of(c);
    std::vector<uint8_t> memory = env.memory;
    const Stop stop = run(s, env, kCode, c.limit);

    if (c.psr_after >= 0) {
        want.write_psr(uint32_t(c.psr_after));
    }
    want.select_file(c.af_after >= 0 ? c.af_after != 0 : want.af != 0);
    if (c.c_after >= 0) {
        want.c = uint32_t(c.c_after);
    }
    for (const auto& [n, v] : c.after) {
        want.r[n] = v;
    }
    for (const auto& [n, v] : c.control_after) {
        want.cr[n] = v;
    }
    put(memory, c.memory_after);

    std::string out;
    const auto same = [&out](const std::string& what, uint64_t is, uint64_t should_be) {
        if (is != should_be) {
            out += std::format("{} is {:#x}, not {:#x}; ", what, is, should_be);
        }
    };
    same("the stop", uint64_t(stop.kind), uint64_t(c.stop));
    if (c.stop == StopKind::Event) {
        same("its reason", stop.detail, uint64_t(c.why));
    }
    same("its pc", stop.pc, c.stop_pc >= 0 ? uint64_t(c.stop_pc) : c.ends_at());
    if (c.stop_value >= 0) {
        same("its value", stop.value, uint64_t(c.stop_value));
    }
    if (c.stop_word >= 0) {
        same("its word", stop.word, uint64_t(c.stop_word));
    }
    for (unsigned n = 0; n < kRegisters; ++n) {
        same(std::format("r{}", n), s.r[n], want.r[n]);
        same(std::format("the other r{}", n), s.alternate[n], want.alternate[n]);
    }
    same("the PSR", s.read_psr(), want.read_psr());
    for (unsigned n = 1; n < control::kCount; ++n) {
        same(std::string(control_register_name(n)), s.cr[n], want.cr[n]);
    }
    for (uint32_t a = 0; a < kMemory; ++a) {
        if (env.memory[a] != memory[a]) {
            same(std::format("the byte at {:#x}", a), env.memory[a], memory[a]);
        }
    }
    if (c.has_accesses) {
        same("the accesses", env.accesses == c.accesses ? 1 : 0, 1);
    }
    if (c.has_told) {
        same("what the environment was told", env.told == c.told ? 1 : 0, 1);
    }
    return out;
}

}  // namespace sim::mcore::test
