#include "bd992/top/target.h"

#include <fstream>
#include <regex>

#include "armv7/isa.h"
#include "common/time.h"

namespace sim::bd992 {

namespace {

using armv7::CpuState;
using armv7::Op;

const std::regex kGpr(R"(^r([0-9]|1[0-5])$)");
const std::regex kPort(R"(^can([01])\.(bit_rate|sent|received)$)");

struct Saved {
    armv7::Machine::Snapshot machine;
    std::vector<uint8_t> flash_bytes;
    std::vector<uint8_t> flash_state;
    std::vector<uint8_t> parts;
    unsigned core = 0;
};

uint32_t named_register(const CpuState& s, const std::string& name, bool* found) {
    *found = true;
    std::smatch m;
    if (std::regex_match(name, m, kGpr)) {
        return s.r[size_t(std::stoi(m[1].str()))];
    }
    if (name == "sp") return s.r[13];
    if (name == "lr") return s.r[14];
    if (name == "pc") return s.pc;
    if (name == "cpsr") return s.cpsr;
    if (name == "fpscr") return s.fpscr;
    if (name == "spsr" && s.has_spsr()) return s.spsr[size_t(armv7::bank_of(s.mode()))];
    *found = false;
    return 0;
}

}  // namespace

CpuState& Bd992Target::state() const {
    return b_.soc.machine.core(core_).state;
}

double Bd992Target::seconds() const {
    return common::to_seconds(b_.soc.machine.time(), kCoreHz);
}
uint64_t Bd992Target::now() const {
    return b_.soc.machine.time();
}
uint64_t Bd992Target::ticks(double s) const {
    return common::to_ticks(s, kCoreHz);
}

uint64_t Bd992Target::pc() const {
    return state().pc;
}
uint64_t Bd992Target::stack_pointer() const {
    return state().r[13];
}

nlohmann::json Bd992Target::registers() const {
    const CpuState& s = state();
    nlohmann::json out = nlohmann::json::object();
    for (int r = 0; r < 13; ++r) {
        out["r" + std::to_string(r)] = s.r[size_t(r)];
    }
    out["sp"] = s.r[13];
    out["lr"] = s.r[14];
    out["pc"] = s.pc;
    out["cpsr"] = s.cpsr;
    if (s.has_spsr()) {
        out["spsr"] = s.spsr[size_t(armv7::bank_of(s.mode()))];
    }
    out["fpscr"] = s.fpscr;
    out["thumb"] = s.thumb();
    out["core"] = core_;
    out["cycles"] = s.cycles;
    return out;
}

std::optional<uint64_t> Bd992Target::read_register(const std::string& name) const {
    bool found = false;
    const uint32_t v = named_register(state(), name, &found);
    return found ? std::optional<uint64_t>(v) : std::nullopt;
}

bool Bd992Target::write_register(const std::string& name, uint64_t value) {
    CpuState& s = state();
    const auto v = static_cast<uint32_t>(value);
    std::smatch m;
    if (std::regex_match(name, m, kGpr)) {
        s.r[size_t(std::stoi(m[1].str()))] = v;
        return true;
    }
    if (name == "sp" || name == "lr") {
        s.r[name == "sp" ? 13 : 14] = v;
        return true;
    }
    if (name == "pc") {
        s.pc = v & (s.thumb() ? ~1u : ~3u);
        return true;
    }
    if (name == "fpscr") {
        s.fpscr = v;
        return true;
    }
    return false;  // the CPSR changes the mode and its banked registers: not a debugger write
}

bool Bd992Target::peek(uint64_t address, uint8_t* out, size_t size) {
    for (size_t k = 0; k < size; ++k) {
        uint32_t v = 0;
        if (address + k > 0xFFFFFFFFull || !b_.soc.machine.peek(core_, uint32_t(address + k), 1, &v)) {
            return false;
        }
        out[k] = static_cast<uint8_t>(v);
    }
    return true;
}

bool Bd992Target::poke(uint64_t address, const uint8_t* in, size_t size) {
    for (size_t k = 0; k < size; ++k) {
        if (address + k > 0xFFFFFFFFull || !b_.soc.machine.poke(core_, uint32_t(address + k), 1, in[k])) {
            return false;
        }
    }
    return true;
}

std::optional<uint32_t> Bd992Target::word(uint32_t va) {
    uint32_t v = 0;
    return b_.soc.machine.peek(core_, va, 4, &v) ? std::optional<uint32_t>(v) : std::nullopt;
}

common::Decoded Bd992Target::decode(uint64_t address) {
    // the selected core's instruction set decides how the bytes read
    common::Decoded d;
    const auto va = static_cast<uint32_t>(address);
    armv7::Insn in;
    if (state().thumb()) {
        uint32_t first = 0, second = 0;
        if (!b_.soc.machine.peek(core_, va, 2, &first)) {
            d.text = "??";
            d.valid = false;
            d.length = 2;
            return d;
        }
        b_.soc.machine.peek(core_, va + 2, 2, &second);
        in = armv7::decode_thumb(static_cast<uint16_t>(first), static_cast<uint16_t>(second));
    } else {
        const auto w = word(va);
        if (!w) {
            d.text = "??";
            d.valid = false;
            d.length = 4;
            return d;
        }
        in = armv7::decode_arm(*w);
    }
    d.length = in.length;
    d.text = armv7::disassemble(in, va);
    d.call = in.op == Op::Bl || in.op == Op::BlxImm || in.op == Op::BlxReg;
    d.ret = (in.op == Op::Bx && in.rm == 14) || (in.op == Op::Ldm && (in.reglist & 0x8000) != 0);
    return d;
}

void Bd992Target::watch_pc(uint64_t pc, bool on) {
    b_.soc.machine.watch_pc(static_cast<uint32_t>(pc), on);
}
void Bd992Target::skip_pc_once(uint64_t pc) {
    for (unsigned c = 0; c < zynq7000::kCores; ++c) {
        b_.soc.machine.core(c).state.skip_watch_pc = int64_t(pc);
    }
}

int Bd992Target::add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) {
    armv7::Machine::DataWatch w;
    w.begin = begin;
    w.end = std::min<uint64_t>(end, 0x100000000ull);
    w.on_read = on_read;
    w.on_write = on_write;
    w.fn = [callback = std::move(fn)](uint32_t a, uint8_t value, bool write) { return callback(a, value, write); };
    return b_.soc.machine.add_data_watch(std::move(w));
}
void Bd992Target::remove_data_watch(int id) {
    b_.soc.machine.remove_data_watch(id);
}

common::TargetStop Bd992Target::from(const armv7::Stop& stop) {
    switch (stop.kind) {
        case armv7::StopKind::Watch:
            core_ = b_.soc.machine.stopped_core();
            return {common::TargetStopKind::PcWatch, stop.pc};
        case armv7::StopKind::Break:
            core_ = b_.soc.machine.stopped_core();
            return {common::TargetStopKind::DataWatch, stop.pc};
        case armv7::StopKind::Exit:
            return {common::TargetStopKind::Exit, stop.pc};
        case armv7::StopKind::None:
        case armv7::StopKind::Limit:
        case armv7::StopKind::Wait:
        case armv7::StopKind::Yield:
            break;
    }
    return {common::TargetStopKind::Time, stop.pc};
}

common::TargetStop Bd992Target::run_until(uint64_t tick) {
    return from(b_.soc.machine.run_until(tick));
}

common::TargetStop Bd992Target::step_instruction(uint64_t max_ticks) {
    bool executed = false;
    const unsigned c = core_;
    const common::TargetStop stop = from(b_.soc.machine.step_instruction(c, max_ticks, &executed));
    core_ = c;  // a step stays on its core
    stepped_ = executed;
    return stop.kind == common::TargetStopKind::PcWatch ? common::TargetStop{common::TargetStopKind::Time, stop.pc}
                                                        : stop;
}

void Bd992Target::clear_exit() {
    b_.soc.machine.clear_exit();
}

void Bd992Target::reset() {
    b_.power_on();
}

bool Bd992Target::after_call(uint32_t ret) {
    // A32: a BL or BLX at ret - 4; Thumb (bit 0 set): a 32-bit BL/BLX at ret - 4 or a 16-bit BLX at ret - 2
    if (ret & 1u) {
        const uint32_t at = ret & ~1u;
        uint32_t hi = 0, lo = 0, h16 = 0;
        if (b_.soc.machine.peek(core_, at - 4, 2, &hi) && b_.soc.machine.peek(core_, at - 2, 2, &lo) &&
            armv7::thumb_is_32bit(static_cast<uint16_t>(hi))) {
            const Op op = armv7::decode_thumb(static_cast<uint16_t>(hi), static_cast<uint16_t>(lo)).op;
            if (op == Op::Bl || op == Op::BlxImm) return true;
        }
        if (b_.soc.machine.peek(core_, at - 2, 2, &h16)) {
            return armv7::decode_thumb(static_cast<uint16_t>(h16), 0).op == Op::BlxReg;
        }
        return false;
    }
    const auto w = word(ret - 4);
    if (!w) {
        return false;
    }
    const Op op = armv7::decode_arm(*w).op;
    return op == Op::Bl || op == Op::BlxImm || op == Op::BlxReg;
}

std::vector<uint64_t> Bd992Target::return_addresses() {
    std::vector<uint64_t> out;
    const CpuState& s = state();
    if (s.r[14] != 0 && after_call(s.r[14])) {
        out.push_back(s.r[14] & ~1u);
    }
    uint32_t fp = s.r[11];
    for (int depth = 0; depth < 32 && out.size() < 16 && fp != 0; ++depth) {
        const auto ret = word(fp);
        const auto prev = word(fp - 4);
        if (!ret || !prev) {
            break;
        }
        if (after_call(*ret) && (out.empty() || out.back() != (*ret & ~1u))) {
            out.push_back(*ret & ~1u);
        }
        if (*prev <= fp) {
            break;  // the chain only goes up the stack
        }
        fp = *prev;
    }
    return out;
}

std::any Bd992Target::snapshot() {
    Saved saved{b_.soc.machine.snapshot(), b_.flash_bytes, {}, {}, core_};
    b_.flash.save(saved.flash_state);
    b_.save_parts(saved.parts);
    return saved;
}

void Bd992Target::restore(const std::any& snapshot) {
    const Saved& saved = std::any_cast<const Saved&>(snapshot);
    b_.soc.machine.restore(saved.machine);
    b_.flash_bytes = saved.flash_bytes;
    const uint8_t* in = saved.flash_state.data();
    b_.flash.load(in);
    b_.flash_replaced();
    const uint8_t* parts = saved.parts.data();
    b_.load_parts(parts);
    core_ = saved.core;
}

bool Bd992Target::set_profiling(bool on) {
    if (on && !profile_) {
        profile_ = std::make_unique<armv7::Profile>();
    }
    b_.soc.machine.set_profile(on ? profile_.get() : nullptr);
    return true;
}

void Bd992Target::clear_profile() {
    if (profile_) {
        profile_->clear();
    }
}

nlohmann::json Bd992Target::profile_status() const {
    const armv7::Profile* p = profile_.get();
    return nlohmann::json{{"recording", b_.soc.machine.profile() != nullptr},
                          {"bytes", p ? p->bytes() : 0},
                          {"edges", p ? p->edge_count() : 0},
                          {"returns", p ? p->returns() : 0}};
}

bool Bd992Target::write_profile(const std::string& path, std::string& error) const {
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    if (profile_) {
        profile_->write(out);
    }
    out.close();
    if (!out) {
        error = "writing " + path + " failed";
        return false;
    }
    return true;
}

std::optional<double> Bd992Target::read_device_name(const std::string& name, std::string& error) {
    (void)error;
    std::smatch m;
    if (std::regex_match(name, m, kPort)) {
        const auto& can = *b_.soc.can[size_t(std::stoi(m[1].str()))];
        const std::string field = m[2];
        if (field == "bit_rate") {
            return can.bit_rate();
        }
        return double(field == "sent" ? can.frames_sent() : can.frames_received());
    }
    if (name == "core") {
        return core_;
    }
    if (name == "pl_configured") {
        return b_.soc.devcfg->pl_configured() ? 1.0 : 0.0;
    }
    if (name == "waiting") {
        return b_.soc.machine.core(core_).waiting ? 1.0 : 0.0;
    }
    return std::nullopt;
}

std::optional<std::string> Bd992Target::write_device_name(const std::string& name, const nlohmann::json& value) {
    if (name != "core") {
        return std::nullopt;
    }
    if (!value.is_number_unsigned() || value.get<uint64_t>() >= zynq7000::kCores) {
        return std::string("core: 0 or 1");
    }
    core_ = value.get<unsigned>();
    return std::string();
}

}  // namespace sim::bd992
