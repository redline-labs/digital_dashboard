#include "blackbox/top/target.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <span>
#include <stdexcept>

#include "blackbox/board/signals.h"
#include "c166/cpu.h"
#include "common/time.h"

namespace sim::blackbox {

namespace {

using c166::Op;

constexpr uint32_t kAddressMask = 0xFF'FFFF;

// "r7", as its number
std::optional<size_t> general_register(const std::string& name) {
    if (name.size() < 2 || name.size() > 3 || name[0] != 'r') {
        return std::nullopt;
    }
    size_t n = 0;
    const char* const last = name.data() + name.size();
    const auto [end, error] = std::from_chars(name.data() + 1, last, n);
    return error == std::errc{} && end == last && n < 16 ? std::optional(n) : std::nullopt;
}

struct CoreRegister {
    const char* name;
    uint16_t address;
};
constexpr auto kCoreRegisters = std::to_array<CoreRegister>({
    {"psw", c166::sfr::kPsw},     {"sp", c166::sfr::kSp},           {"cp", c166::sfr::kCp},
    {"dpp0", c166::sfr::kDpp0},   {"dpp1", c166::sfr::kDpp0 + 2},   {"dpp2", c166::sfr::kDpp0 + 4},
    {"dpp3", c166::sfr::kDpp3},   {"mdl", c166::sfr::kMdl},         {"mdh", c166::sfr::kMdh},
    {"mdc", c166::sfr::kMdc},     {"spseg", c166::sfr::kSpseg},     {"stkov", c166::sfr::kStkov},
    {"stkun", c166::sfr::kStkun}, {"vecseg", c166::sfr::kVecseg},   {"tfr", c166::sfr::kTfr},
});

common::TargetStop from(const c166::Stop& stop) {
    switch (stop.kind) {
        case c166::StopKind::Watch: return {common::TargetStopKind::PcWatch, stop.pc};
        case c166::StopKind::Break: return {common::TargetStopKind::DataWatch, stop.pc};
        case c166::StopKind::Exit: return {common::TargetStopKind::Exit, stop.pc};
        case c166::StopKind::Illegal: return {common::TargetStopKind::Fault, stop.pc};
        case c166::StopKind::None:
        case c166::StopKind::Limit:
        case c166::StopKind::Sleep:
            break;
    }
    return {common::TargetStopKind::Time, stop.pc};
}

}  // namespace

BlackboxTarget::BlackboxTarget(Blackbox& box, common::Symbols symbols) : b_(box), symbols_(std::move(symbols)) {
    set_signals(common::Signals(b_, kSignals));
}

double BlackboxTarget::seconds() const {
    return b_.soc.m.seconds();
}
uint64_t BlackboxTarget::now() const {
    return b_.soc.m.now();
}
uint64_t BlackboxTarget::ticks(double s) const {
    return common::to_ticks(s, kClockHz);
}

uint64_t BlackboxTarget::pc() const {
    return b_.soc.m.cpu().pc;
}
uint64_t BlackboxTarget::stack_pointer() const {
    const c166::CpuState& s = b_.soc.m.cpu();
    return (uint32_t{s.spseg} << 16) | s.sp;
}

nlohmann::json BlackboxTarget::registers() const {
    nlohmann::json out = nlohmann::json::object();
    for (size_t r = 0; r < 16; r++) {
        out["r" + std::to_string(r)] = b_.soc.m.cpu().r[r];
    }
    for (const CoreRegister& r : kCoreRegisters) {
        out[r.name] = b_.soc.m.peek16(r.address);
    }
    out["pc"] = pc();
    out["cycles"] = now();
    return out;
}

std::optional<uint64_t> BlackboxTarget::read_register(const std::string& name) const {
    if (const auto r = general_register(name)) {
        return b_.soc.m.cpu().r[*r];
    }
    if (name.starts_with("rl") || name.starts_with("rh")) {  // a half of one
        const auto r = general_register("r" + name.substr(2));
        return r && *r < 8 ? std::optional<uint64_t>(b_.soc.m.cpu().r[*r] >> (name[1] == 'h' ? 8 : 0) & 0xFF) : std::nullopt;
    }
    for (const CoreRegister& r : kCoreRegisters) {
        if (name == r.name) {
            return b_.soc.m.peek16(r.address);
        }
    }
    if (name == "pc") {
        return pc();
    }
    if (name == "cycles") {
        return now();
    }
    return std::nullopt;
}

bool BlackboxTarget::write_register(const std::string& name, uint64_t value) {
    if (const auto r = general_register(name)) {
        b_.soc.m.cpu().r[*r] = uint16_t(value);
        return true;
    }
    for (const CoreRegister& r : kCoreRegisters) {
        if (name == r.name) {
            b_.soc.m.write_core_register(r.address, uint16_t(value));
            return true;
        }
    }
    if (name == "pc") {
        b_.soc.m.cpu().pc = uint32_t(value) & kAddressMask & ~1u;
        return true;
    }
    return false;
}

bool BlackboxTarget::peek(uint64_t address, uint8_t* out, size_t size) {
    for (size_t k = 0; k < size; k++) {
        if (address + k > kAddressMask || !b_.soc.m.peek(uint32_t(address + k), out[k])) {
            return false;
        }
    }
    return true;
}

bool BlackboxTarget::poke(uint64_t address, const uint8_t* in, size_t size) {
    for (size_t k = 0; k < size; k++) {
        if (address + k > kAddressMask || !b_.soc.m.poke(uint32_t(address + k), in[k])) {
            return false;
        }
    }
    return true;
}

std::optional<c166::Insn> BlackboxTarget::insn(uint32_t address) const {
    c166::Insn in;
    if ((address & 1) != 0 || !c166::fetch(b_.soc.m.core(), address, in)) {
        return std::nullopt;
    }
    return in;
}

common::Decoded BlackboxTarget::decode(uint64_t address) {
    common::Decoded d;
    d.length = 2;
    const auto in = address <= kAddressMask ? insn(uint32_t(address)) : std::nullopt;
    if (!in) {
        d.text = "??";
        d.valid = false;
        return d;
    }
    d.text = c166::disassemble(*in, false);
    d.length = in->words * 2u;
    d.call = in->op == Op::Calla || in->op == Op::Calli || in->op == Op::Callr || in->op == Op::Calls || in->op == Op::Pcall;
    d.ret = in->op == Op::Ret || in->op == Op::Rets || in->op == Op::Retp || in->op == Op::Reti;
    return d;
}

void BlackboxTarget::watch_pc(uint64_t pc, bool on) {
    b_.soc.m.watch_pc(uint32_t(pc) & kAddressMask, on);
}
void BlackboxTarget::skip_pc_once(uint64_t pc) {
    b_.soc.m.cpu().skip_watch_pc = int32_t(pc & kAddressMask);
}

int BlackboxTarget::add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) {
    c166::Machine::DataWatch w;
    w.begin = uint32_t(std::min<uint64_t>(begin, kAddressMask + 1u));
    w.end = uint32_t(std::min<uint64_t>(end, kAddressMask + 1u));
    w.on_read = on_read;
    w.on_write = on_write;
    w.fn = [callback = std::move(fn)](uint32_t a, uint8_t value, bool write) { return callback(a, value, write); };
    return b_.soc.m.add_data_watch(std::move(w));
}
void BlackboxTarget::remove_data_watch(int id) {
    b_.soc.m.remove_data_watch(id);
}

common::TargetStop BlackboxTarget::run_until(uint64_t tick) {
    return from(b_.soc.m.run_until(tick));
}

common::TargetStop BlackboxTarget::step_instruction(uint64_t max_ticks) {
    c166::Machine& m = b_.soc.m;
    const uint64_t end = m.now() + max_ticks;
    stepped_ = false;
    const uint64_t interrupts = m.interrupts_taken();
    while (m.now() < end) {
        // one cycle's worth is one instruction, or an interrupt's entry, whatever it takes
        stepped_ = !m.sleeping();
        const common::TargetStop stop = from(m.run_until(m.now() + 1));
        interrupted_ = m.interrupts_taken() != interrupts;
        if (stepped_ || stop.kind != common::TargetStopKind::Time) {
            return stop.kind == common::TargetStopKind::PcWatch
                       ? common::TargetStop{common::TargetStopKind::Time, stop.pc}
                       : stop;
        }
    }
    return {common::TargetStopKind::Time, pc()};
}

uint64_t BlackboxTarget::data_address(uint64_t near) const {
    const auto page = b_.soc.m.peek16(uint32_t(c166::sfr::kDpp0 + 2 * (near >> 14 & 3)));
    return uint64_t{page & 0x3FFu} << 14 | (near & 0x3FFF);
}
uint64_t BlackboxTarget::pointed_to(uint64_t pointer, size_t size) const {
    return size == 4 ? (pointer >> 16 & 0x3FF) << 14 | (pointer & 0x3FFF) : data_address(pointer);
}

void BlackboxTarget::clear_exit() {
    b_.soc.m.clear_exit();
}

void BlackboxTarget::reset() {
    b_.power_on();
}

std::vector<uint64_t> BlackboxTarget::return_addresses() {
    // There is no frame pointer to follow: every word on the stack that points behind a call. A call into another segment
    // pushed the segment first, so it lies above the offset, and the frames beyond are of that segment.
    std::vector<uint64_t> out;
    c166::Machine& m = b_.soc.m;
    const c166::CpuState& s = m.cpu();
    const uint32_t stack = uint32_t{s.spseg} << 16;
    uint32_t segment = s.pc & 0xFF'0000;
    for (uint32_t a = s.sp; a + 1 < s.stkun && out.size() < 16; a += 2) {
        const uint16_t word = m.peek16(stack | a);
        const uint32_t above = a + 3 < s.stkun ? m.peek16(stack | (a + 2)) : 0;
        if ((word & 1) != 0) {
            continue;
        }
        const uint32_t far = (above & 0xFF) << 16 | word;
        if (above <= 0xFF && c166::call_before(m.core(), far) == Op::Calls) {
            out.push_back(far);
            segment = far & 0xFF'0000;
            a += 2;
        } else if (c166::call_before(m.core(), segment | word) == Op::Calla) {
            out.push_back(segment | word);
        }
    }
    return out;
}

bool BlackboxTarget::set_profiling(bool on) {
    if (on && !recorder_) {
        recorder_ = std::make_unique<c166::Recorder>();
    }
    b_.soc.m.record(on ? recorder_.get() : nullptr);
    return true;
}
void BlackboxTarget::clear_profile() {
    if (recorder_) {
        recorder_->clear();
    }
}
nlohmann::json BlackboxTarget::profile_status() const {
    const c166::Recorder* const r = recorder_.get();
    return {{"recording", b_.soc.m.recorder() != nullptr},
            {"instructions", r != nullptr ? r->instructions() : 0},
            {"branches", r != nullptr ? r->branches() : 0},
            {"accesses", r != nullptr ? r->accesses() : 0}};
}
bool BlackboxTarget::write_profile(const std::string& path, std::string& error) const {
    if (!recorder_) {
        error = "nothing was recorded";
        return false;
    }
    try {
        save_profile(path, *recorder_, firmware_);
    } catch (const std::runtime_error& e) {
        error = e.what();
        return false;
    }
    return true;
}

void save_profile(const std::string& path, const c166::Recorder& recorder, const std::string& firmware) {
    common::Profile profile = recorder.profile();
    profile.board = kBoard;
    profile.firmware = firmware;
    std::ofstream out(path, std::ios::binary);
    out << common::to_text(profile);
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + path);
    }
}

std::any BlackboxTarget::snapshot() {
    return b_.soc.m.snapshot();
}

void BlackboxTarget::restore(const std::any& snapshot) {
    b_.soc.m.restore(std::any_cast<const c166::Machine::Snapshot&>(snapshot));
}

}  // namespace sim::blackbox
